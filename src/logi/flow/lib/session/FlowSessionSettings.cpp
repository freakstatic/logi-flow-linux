// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/lib/session/FlowSessionInternal.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <ranges>
#include <utility>

namespace logi::flow::session {

std::optional<wire::DecodedSettings> FlowSession::Impl::decodedSettingsBody(const Bytes& body) const {
    if (body.size() > 4096)
        return std::nullopt;
    const auto packet = wire::parseFarsPacketResult(body);
    if (!packet || packet.value().klass != "SettingsPacket" ||
        wire::makeFarsPacket("SettingsPacket", 1, packet.value().payload) != body)
        return std::nullopt;
    const auto value = codec->settings(packet.value().payload);
    return value ? std::optional(value.value()) : std::nullopt;
}

void FlowSession::Impl::rememberSettings(const Bytes& body, bool removal) {
    const auto value = decodedSettingsBody(body);
    if (!value)
        return;
    auto retained = body;
    if (removal) {
        // Native removal clears the peer topology, then restores its own
        // hostname before saving the per-device Settings (SetSettings's
        // final local-host insertion). Keep revision/preferences, not peers.
        auto preferences = value->preferences;
        preferences.keyboardLink = false;
        wire::SettingsPacket local{
            .localHostName = config.localHostName,
            .localChannel = config.localChannel,
            .peerHostName = {},
            .counter = value->counter,
            .templateRows = {},
            .preferences = std::move(preferences),
        };
        const auto normalized = codec->settingsBody(local);
        if (!normalized) {
            log("could not retain removed device Settings", true);
            return;
        }
        retained = normalized.value();
    }
    localSettingsBody = retained;
    emit(LocalSettingsUpdated{std::move(retained)});
}

void FlowSession::Impl::rememberAppliedSettings(const wire::DecodedSettings& value) {
    // A confirmed table can be adopted without another wire reply. Retain
    // that complete table in our sender role, rather than losing its newer
    // revision/preferences or caching the remote sender's channel as ours.
    const auto own = std::ranges::find_if(value.rows, [&](const auto& row) {
        return row.channel == config.localChannel && row.hostName == config.localHostName;
    });
    if (own == value.rows.end())
        return;
    auto identity = codec->identity();
    identity.keyboard = value.keyboardIdentity.value_or(Bytes{});
    const auto writer = wire::ProtocolContext::create(std::move(identity));
    if (!writer)
        return;
    const wire::SettingsPacket local{
        .localHostName = config.localHostName,
        .localChannel = config.localChannel,
        .localKeyboardChannel = own->keyboardChannel,
        .peerHostName = {},
        .counter = value.counter,
        .localEnabled = own->enabled != 0,
        .templateRows = value.rows,
        .preferences = value.preferences,
    };
    if (const auto body = writer.value().settingsBody(local))
        rememberSettings(body.value());
}

Result<Bytes> FlowSession::Impl::initialSettingsBody() {
    wire::SettingsPacket settings{
        .localHostName = config.localHostName,
        .localChannel = config.localChannel,
        .localKeyboardChannel = config.localKeyboardChannel,
        .peerHostName = {},
        .counter = std::max(state.lastSettingsCounter, state.peer.settingsCounter),
        .templateRows = {},
    };
    const auto retained = decodedSettingsBody(localSettingsBody);
    if (!retained)
        return codec->settingsBody(settings);
    // A retained snapshot is Settings history, never a saved peer. Do not
    // silently transplant a topology between different local host/slot roles.
    if (retained->senderChannel != config.localChannel || retained->rows.size() != 3)
        return Error(ErrorCode::Protocol, "retained device Settings require explicit channel migration");
    auto rows = retained->rows;
    const auto own = std::ranges::find(rows, config.localChannel, &wire::SettingsRow::channel);
    if (own == rows.end() || (!own->hostName.empty() && own->hostName != config.localHostName))
        return Error(ErrorCode::Protocol, "retained device Settings local hostname/slot mismatch");
    bool changed = own->hostName.empty();
    own->hostName = config.localHostName;
    auto identity = codec->identity();
    if (identity.keyboard.size() == 8 && config.localKeyboardChannel != wire::unsetSettingsKeyboardChannel()) {
        changed = changed || !retained->keyboardIdentity || *retained->keyboardIdentity != identity.keyboard ||
                  own->keyboardChannel != config.localKeyboardChannel;
        own->keyboardChannel = config.localKeyboardChannel;
    } else {
        // Lack of current HID knowledge does not erase a previously valid
        // Settings identity or authorize switching that keyboard.
        identity.keyboard = retained->keyboardIdentity.value_or(Bytes{});
    }
    settings.localKeyboardChannel = own->keyboardChannel;
    settings.localEnabled = own->enabled != 0;
    settings.counter = retained->counter + static_cast<std::uint32_t>(changed);
    settings.templateRows = std::move(rows);
    settings.preferences = retained->preferences;
    const auto writer = wire::ProtocolContext::create(std::move(identity));
    if (!writer)
        return writer.error();
    return writer.value().settingsBody(settings);
}

Result<Bytes> FlowSession::Impl::settingsFrame(const std::vector<wire::SettingsRow>& rows,
                                               const SettingsReplyParameters& reply, const Bytes& receivedTail,
                                               std::optional<wire::SettingsPreferences> preferences) {
    wire::SettingsPacket settings{
        .localHostName = config.localHostName,
        .localChannel = reply.localChannel.value(),
        .localKeyboardChannel = reply.localKeyboardChannel.value(),
        .peerHostName = state.peerHostName,
        .peerChannel = reply.peerChannel.value(),
        .peerKeyboardChannel = reply.peerKeyboardChannel.value(),
        .counter = reply.counter.value(),
        .peerEnabled = state.peer.enabled,
        .localEnabled = true,
        .templateRows = rows,
        .preferences = std::move(preferences),
    };
    auto body = codec->settingsBody(settings);
    if (!body)
        return body.error();
    return device(body.value(), wire::DevicePacketProfile::Settings,
                  config.keyboardLinkTail.empty() ? receivedTail : config.keyboardLinkTail);
}

bool FlowSession::Impl::completeUpdateTopology(const wire::DecodedSettings& settings) const {
    if (settings.rows.size() != 3 || config.localChannel == state.peerChannel || state.peerHostName.empty())
        return false;
    bool local = false, peer = false;
    for (std::size_t i = 0; i < settings.rows.size(); ++i) {
        const auto& row = settings.rows[i];
        if (row.isCompact || row.channel == wire::unsetSettingsKeyboardChannel() ||
            row.hostName.find("--remove") != std::string::npos)
            return false;
        for (std::size_t j = 0; j < i; ++j) {
            const auto& previous = settings.rows[j];
            if (row.channel == previous.channel || (!row.hostName.empty() && row.hostName == previous.hostName))
                return false;
        }
        local = local || (row.hostName == config.localHostName && row.channel == config.localChannel);
        peer = peer || (row.hostName == state.peerHostName && row.channel == state.peerChannel);
    }
    return local && peer;
}

std::optional<wire::DecodedSettings> FlowSession::Impl::horizontalSettings() const {
    auto settings = receivedSettingsSnapshot ? receivedSettingsSnapshot : decodedSettingsBody(localSettingsBody);
    if (!settings || settings->preferences.layout != "horizontal" || !completeUpdateTopology(*settings))
        return {};
    return settings;
}

std::pair<std::ptrdiff_t, std::ptrdiff_t> FlowSession::Impl::horizontalHosts(
    const wire::DecodedSettings& settings) const {
    const auto local = std::ranges::find(settings.rows, config.localChannel, &wire::SettingsRow::channel);
    const auto peer = std::ranges::find(settings.rows, state.peerChannel, &wire::SettingsRow::channel);
    return {local - settings.rows.begin(), peer - settings.rows.begin()};
}

Result<Bytes> FlowSession::Impl::explicitSettingsFrame(std::optional<bool> enabled,
                                                       std::optional<std::uint32_t> counter) {
    // Ordinary replies have their own wire policy. For explicit edits, keep
    // the latest complete peer table even when no further reply was due.
    auto snapshot = receivedSettingsSnapshot ? receivedSettingsSnapshot : decodedSettingsBody(localSettingsBody);
    if (!snapshot || !completeUpdateTopology(*snapshot))
        return Error(ErrorCode::Protocol, "complete peer Settings snapshot unavailable");
    const auto& rows = snapshot->rows;
    const auto local = std::ranges::find(rows, config.localHostName, &wire::SettingsRow::hostName);
    const auto peer = std::ranges::find(rows, state.peerHostName, &wire::SettingsRow::hostName);
    auto preferences = snapshot->preferences;
    if (!enabled && (config.localKeyboardChannel != local->keyboardChannel ||
                     codec->identity().keyboard != snapshot->keyboardIdentity.value_or(Bytes{})))
        preferences.keyboardLink =
            config.localKeyboardChannel != wire::unsetSettingsKeyboardChannel() && !codec->identity().keyboard.empty();
    const auto nextCounter = std::max({state.lastSettingsCounter, state.peer.settingsCounter, snapshot->counter});
    if (!counter && nextCounter == std::numeric_limits<std::uint32_t>::max())
        return Error(ErrorCode::Protocol, "Settings revision exhausted");
    const wire::SettingsPacket settings{
        .localHostName = config.localHostName,
        .localChannel = config.localChannel,
        .localKeyboardChannel = enabled ? local->keyboardChannel : config.localKeyboardChannel,
        .peerHostName = state.peerHostName,
        .peerChannel = state.peerChannel,
        .peerKeyboardChannel = peer->keyboardChannel,
        .counter = counter.value_or(nextCounter + 1),
        .peerEnabled = enabled.value_or(peer->enabled != 0),
        .localEnabled = local->enabled != 0,
        .templateRows = rows,
        .preferences = std::move(preferences),
    };
    auto identity = codec->identity();
    if (enabled)
        identity.keyboard = snapshot->keyboardIdentity.value_or(Bytes{});
    const auto writer = wire::ProtocolContext::create(std::move(identity));
    if (!writer)
        return writer.error();
    const auto body = writer.value().settingsBody(settings);
    if (!body)
        return body.error();
    return device(body.value(), wire::DevicePacketProfile::Settings, config.keyboardLinkTail);
}

void FlowSession::Impl::keyboard(const wire::DecodedSettings& settings) {
    if (settings.keyboardIdentity && config.keyboardSerialIdentity.size() == 8 &&
        settings.keyboardIdentity->substr(4) == config.keyboardSerialIdentity.substr(4) &&
        codec->identity().keyboard != *settings.keyboardIdentity) {
        static_cast<void>(codec->setKeyboardIdentity(*settings.keyboardIdentity));
        emit(KeyboardIdentityLearned{*settings.keyboardIdentity});
    }
    const bool matches = settings.keyboardIdentity && *settings.keyboardIdentity == codec->identity().keyboard;
    for (const auto& row : settings.rows) {
        if (row.hostName == state.peerHostName && row.channel == state.peerChannel) {
            state.peerKeyboardChannel = row.keyboardChannel;
            emit(KeyboardMapping{matches ? row.keyboardChannel : wire::unsetSettingsKeyboardChannel()});
        }
    }
}

void FlowSession::Impl::removed() {
    const auto removedPeer = negotiation.pendingPeer.value_or(state.peer);
    negotiation.pendingPeer.reset();
    state.removed = true;
    state.readiness.remove();
    state.peer = {};
    state.peer.localHostName = config.localHostName;
    state.peer.localChannel = config.localChannel;
    emit(ForgetPeer{removedPeer});
    stop();
}

bool FlowSession::Impl::receivedRemoval(const wire::DecodedSettings& incoming) {
    const auto marker = [](const auto& row) { return row.hostName == "--remove-from-flow"; };
    if (!std::ranges::any_of(incoming.rows, marker))
        return false;
    // Full authenticated tables only; do not let a malformed marker fall
    // through to a vacant-local-row reply which could resurrect old peers.
    if (!state.peerChannelKnown || (config.coordinatedPeers && (!state.peer.valid || !state.peer.confirmed)) ||
        incoming.senderChannel != state.peerChannel || !codec->settingsTableBody(incoming)) {
        log("invalid selective removal table ignored", true);
        return true;
    }
    const auto own = std::ranges::find(incoming.rows, config.localChannel, &wire::SettingsRow::channel);
    if (own == incoming.rows.end())
        return true;
    const bool ownRemoval = marker(*own);
    if (!ownRemoval && own->hostName != config.localHostName)
        return true;
    for (std::size_t i = 0; i < incoming.rows.size(); ++i) {
        const auto& row = incoming.rows[i];
        if (row.hostName.empty() || marker(row))
            continue;
        if (row.hostName.find("--remove") != std::string::npos ||
            (row.channel == state.peerChannel && row.hostName != state.peerHostName))
            return true;
        for (std::size_t j = 0; j < i; ++j)
            if (incoming.rows[j].hostName == row.hostName)
                return true;
    }
    auto current = decodedSettingsBody(localSettingsBody);
    if (receivedSettingsSnapshot && (!current || receivedSettingsSnapshot->counter > current->counter))
        current = receivedSettingsSnapshot;
    const auto revision =
        std::max({state.lastSettingsCounter, state.peer.settingsCounter, current ? current->counter : 0u});
    // Native classifies own-removal BEFORE its unsigned revision gate.
    // Stale remote markers do not replace the current named remote rows.
    if (incoming.counter < revision && !ownRemoval)
        return true;
    if (incoming.counter < revision && !current) {
        log("stale own removal lacks retained current Settings; refusing invented history", true);
        return true;
    }
    auto applied = incoming.counter < revision ? *current : incoming;
    SettingsRemovalApplied notification{.localGroup = ownRemoval, .removedRows = {}, .localBody = {}};
    bool removesSender = false;
    for (auto& row : applied.rows) {
        if (!ownRemoval && !marker(row))
            continue;
        if (row.channel == state.peerChannel)
            removesSender = true;
        if (row.channel != config.localChannel) {
            auto identity = row;
            identity.hostName.clear();
            if (current) {
                const auto previous = std::ranges::find_if(
                    current->rows, [&](const auto& prior) { return prior.channel == row.channel && !marker(prior); });
                if (previous != current->rows.end())
                    identity.hostName = previous->hostName;
            }
            if (row.channel == state.peerChannel)
                identity.hostName = state.peerHostName;
            notification.removedRows.push_back(std::move(identity));
        }
        row.hostName = row.channel == config.localChannel ? config.localHostName : "";
    }
    applied.senderChannel = config.localChannel;
    const auto body = codec->settingsTableBody(applied);
    if (!body)
        return true;
    state.lastSettingsCounter = applied.counter;
    receivedSettingsSnapshot.reset();
    localSettingsBody = body.value();
    notification.localBody = body.value();
    log("Accepted Settings removal senderChannel=" + std::to_string(incoming.senderChannel) +
        " incomingCounter=" + std::to_string(incoming.counter) + " appliedCounter=" + std::to_string(applied.counter) +
        " localGroup=" + std::to_string(ownRemoval) + " removesSender=" + std::to_string(removesSender) +
        " removedRows=" + std::to_string(notification.removedRows.size()));
    // Scope accompanies the normalized table. Never translate a third-row
    // removal into ForgetPeer(sender). No canonical marker echo/counter.
    emit(notification);
    emit(LocalSettingsUpdated{body.value()});
    if (ownRemoval || removesSender) {
        cancelSwitch();
        emit(CancelDeviceSwitches{});
        if (config.coordinatedPeers) {
            state.removed = true;
            state.readiness.remove();
        } else {
            removed();
        }
    }
    return true;
}

void FlowSession::Impl::receivedSettings(const Bytes& payload, const Bytes& devicePayload) {
    const auto localCounter = std::max(state.lastSettingsCounter, state.peer.settingsCounter);
    const auto decoded = codec->settings(payload);
    if (decoded && receivedRemoval(decoded.value()))
        return;
    if (settingsHeld ||
        (config.coordinatedPeers && decoded && !sink(SessionAction(CheckSettingsTopology{decoded.value()}))))
        return;
    state.settingsReceived = true;
    if (decoded && decoded.value().senderChannel == state.peerChannel && completeUpdateTopology(decoded.value())) {
        const auto retained = decodedSettingsBody(localSettingsBody);
        if ((!retained || decoded.value().counter >= retained->counter) &&
            (!receivedSettingsSnapshot || decoded.value().counter >= receivedSettingsSnapshot->counter))
            receivedSettingsSnapshot = decoded.value();
    }
    if (decoded)
        keyboard(decoded.value());
    else
        log("Settings payload rejected: " + decoded.error().message(), true);
    if (!inbound() && payload == negotiation.lastPayload) {
        log("received duplicate outbound SettingsPacket; ignoring retransmit");
        return;
    }
    if (!inbound())
        negotiation.lastPayload = payload;
    state.lastSettingsCounter = codec->settingsCounter(payload).valueOr(state.lastSettingsCounter);
    const auto rows = decoded ? decoded.value().rows : std::vector<wire::SettingsRow>{};
    auto layout = decoded ? decoded.value().preferences.layout : std::string{};
    std::ranges::replace_if(layout, [](char ch) { return ch < ' ' || ch > '~'; }, '?');
    log("Settings topology counter=" + std::to_string(state.lastSettingsCounter) +
        " rows=" + std::to_string(rows.size()) + (decoded ? " layout=" + layout : ""));
    for (const auto& row : rows) {
        const char* role = row.hostName == config.localHostName ? "local"
                           : row.hostName == state.peerHostName ? "peer"
                           : row.hostName.empty()               ? "empty"
                                                                : "other";
        log(std::string("Settings row role=") + role + " channel=" + std::to_string(row.channel) +
            " keyboardChannel=" + std::to_string(row.keyboardChannel) + " enabled=" + std::to_string(row.enabled));
    }
    const SettingsPeerContext peer{
        .localHostName = config.localHostName,
        .localChannel = config.localChannel,
        .localKeyboardChannel = config.localKeyboardChannel,
        .peerHostName = state.peerHostName,
        .peerChannel = state.peerChannel,
    };
    const auto tail = wire::extractDeviceDataSettingsTail(devicePayload, config.bootstrapId);
    if (inbound()) {
        const auto plan = planInboundSettings(rows, peer, state.lastSettingsCounter, state.settingsReplies > 0,
                                              !config.keyboardLinkTail.empty());
        if (plan.removeFromFlow) {
            if (decoded)
                rememberSettings(wire::makeFarsPacket("SettingsPacket", 1, payload), true);
            removed();
            return;
        }
        state.peer.settingsCounter = state.lastSettingsCounter;
        if (state.peer.valid)
            static_cast<void>(persist(state.peer));
        if (plan.sendReply) {
            if (!send(settingsFrame(rows, plan.reply, tail), SendFrame::Kind::Settings))
                return;
            ++state.settingsReplies;
            log("sent DeviceData(SettingsPacket) x1 counter=" + std::to_string(plan.reply.counter.value()));
        }
        if (plan.peerRowsConfirmed && confirmPending(state.lastSettingsCounter)) {
            state.readiness.finalizeSettings();
            event(SessionEvent::Kind::SettingsFinalized);
        }
        refresh();
        return;
    }
    if (state.peer.valid && state.lastSettingsCounter > state.peer.settingsCounter) {
        state.peer.settingsCounter = state.lastSettingsCounter;
        static_cast<void>(persist(state.peer));
    }
    const auto plan =
        planOutboundSettings(rows, peer, state.lastSettingsCounter, settingsMode(config.mode), state.peer.confirmed,
                             static_cast<int>(state.settingsReplies),
                             {.senderChannel = decoded ? std::optional(decoded.value().senderChannel) : std::nullopt,
                              .localCounter = localCounter,
                              .localRowReplied = negotiation.localRowReplied,
                              .peerFlowEnabled = decoded && decoded.value().preferences.on});
    switch (plan.action) {
        case OutboundSettingsPlan::Action::DeferProvisional:
        case OutboundSettingsPlan::Action::Defer:
            if (negotiation.localRowReplied)
                state.lastSettingsCounter = std::max(state.lastSettingsCounter, localCounter);
            log("outbound Settings deferred: peer rows not confirmed");
            return;
        case OutboundSettingsPlan::Action::RemoveFromFlow:
            if (decoded)
                rememberSettings(wire::makeFarsPacket("SettingsPacket", 1, payload), true);
            removed();
            return;
        case OutboundSettingsPlan::Action::ReconcileLocalRow:
            state.readiness.requireConfirmedHandoff();
            if (!send(settingsFrame(rows, plan.reply, tail, decoded.value().preferences), SendFrame::Kind::Settings,
                      SendFailurePolicy::KeepSession))
                return;
            ++state.settingsReplies;
            negotiation.localRowReplied = true;
            state.lastSettingsCounter = plan.reply.counter.value();
            if (state.peer.valid) {
                auto provisional = state.peer;
                provisional.settingsCounter = state.lastSettingsCounter;
                static_cast<void>(persist(provisional));
            }
            log("sent vacant-local-row Settings reconciliation counter=" + std::to_string(state.lastSettingsCounter) +
                "; waiting for peer confirmation");
            // Sending our own row is not remote confirmation, pairing completion,
            // ownership, or permission to switch a device.
            return;
        case OutboundSettingsPlan::Action::SavedReconnect:
            if (plan.sendReply && send(settingsFrame(rows, plan.reply, tail), SendFrame::Kind::Settings,
                                       SendFailurePolicy::KeepSession)) {
                ++state.settingsReplies;
                state.lastSettingsCounter = plan.reply.counter.value();
                if (state.peer.valid) {
                    auto updated = state.peer;
                    updated.settingsCounter = state.lastSettingsCounter;
                    if (plan.peerRowsConfirmed)
                        updated.confirmed = true;
                    static_cast<void>(persist(updated));
                }
                log("saved-peer reconnect: sent DeviceData(SettingsPacket) counter=" +
                    std::to_string(state.lastSettingsCounter));
                if (!timers.savedSettingsRepliedAt)
                    timers.savedSettingsRepliedAt = time.monotonic;
            } else if (!plan.sendReply && plan.peerRowsConfirmed && !state.peer.confirmed) {
                auto confirmed = state.peer;
                confirmed.confirmed = true;
                static_cast<void>(persist(confirmed));
            }
            // Preserve the existing readiness transition: the next owner or
            // heartbeat refreshes it, not this saved Settings reply itself.
            return;
        case OutboundSettingsPlan::Action::FinalizeWithoutReply:
            if (!confirmPending(state.lastSettingsCounter))
                return;
            if (decoded)
                rememberAppliedSettings(decoded.value());
            negotiation.pairingComplete = true;
            state.readiness.finalizeSettings();
            refresh();
            event(SessionEvent::Kind::SettingsFinalized);
            if (state.peer.valid) {
                state.peer.settingsCounter = state.lastSettingsCounter;
                static_cast<void>(persist(state.peer));
            }
            completePhase();
            return;
        case OutboundSettingsPlan::Action::Reply:
            if (!send(settingsFrame(rows, plan.reply, tail), SendFrame::Kind::Settings, SendFailurePolicy::KeepSession))
                return;
            ++state.settingsReplies;
            state.lastSettingsCounter = plan.reply.counter.value();
            if (state.peer.valid) {
                state.peer.settingsCounter = state.lastSettingsCounter;
                static_cast<void>(persist(state.peer));
            }
            state.readiness.awaitOwnerHandshake();
            negotiation.pairingComplete = true;
            if (plan.peerRowsConfirmed && confirmPending(state.lastSettingsCounter))
                state.readiness.finalizeSettings();
            refresh();
            event(SessionEvent::Kind::PairingReplied);
            completePhase();
            return;
        case OutboundSettingsPlan::Action::ReplyLimitReached:
            return;
    }
}

Result<bool> FlowSession::Impl::sendSettingsSnapshotImpl(const Bytes& body) {
    const auto decoded = decodedSettingsBody(body);
    if (!decoded || decoded->senderChannel != config.localChannel || !state.peerChannelKnown || keyId.empty() ||
        decoded->counter < state.lastSettingsCounter)
        return Error(ErrorCode::Protocol, "invalid/stale coordinated Settings broadcast");
    const auto own = std::ranges::find_if(decoded->rows, [&](const auto& row) {
        return row.channel == config.localChannel && row.hostName == config.localHostName;
    });
    if (own == decoded->rows.end() || !codec->settingsTableBody(*decoded))
        return Error(ErrorCode::Protocol, "coordinated Settings lacks the local host");
    preparedSettingsBody.clear();
    const auto frame = codec->deviceFrame(body, slot(), wire::DevicePacketProfile::Settings, config.bootstrapId,
                                          config.bootstrapKey, keyId, key.asBytes(), config.keyboardLinkTail);
    if (!send(frame, SendFrame::Kind::Settings, SendFailurePolicy::KeepSession))
        return Error(ErrorCode::Io, "failed to queue coordinated Settings");
    state.lastSettingsCounter = decoded->counter;
    receivedSettingsSnapshot.reset();
    return true;
}

}  // namespace logi::flow::session
