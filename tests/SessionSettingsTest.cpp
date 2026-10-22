#include "logi/flow/cli/SessionSettings.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace cli = logi::flow::cli;
namespace flow = logi::flow::lib;

constexpr auto unset = std::numeric_limits<std::uint32_t>::max();
const std::string localHost = "linux-test";
const std::string peerHost = "windows-script";

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct Fixture {
    std::string name;
    std::uint32_t peerChannel;
    std::vector<flow::SettingsRow> rows;
    std::uint32_t localChannel = 0;
};

std::vector<Fixture> fixtures() {
    const flow::SettingsRow channelZero{false, 0, unset, localHost, 1};
    const flow::SettingsRow peer{false, 1, unset, peerHost, 1};
    const flow::SettingsRow blank{false, 2, unset, "", 1};
    return {
        {"vacant channel two", 1, {channelZero, peer, blank}},
        {"empty/unparsed", 1, {}},
        {"local only", 1, {channelZero}},
        {"missing peer", 1, {channelZero, {false, 1, unset, "", 1}, blank}},
        {"partial removal", 1, {channelZero, {false, 1, unset, "--remove", 1}, blank}},
        {"removal", 1, {{true, 0, 0, "--remove-from-flow", 1},
                        {false, 1, unset, "--remove-from-flow", 1}, blank}},
        {"full rows", 1, {{false, 0, 7, localHost, 1}, {false, 1, 8, peerHost, 1}}},
        {"native vacant channel zero", 2,
            {{false, 0, unset, "", 1}, {false, 1, 1, localHost, 1}, {false, 2, 2, peerHost, 1}}, 1},
        {"duplicate full local rows", 1,
            {{false, 0, 7, localHost, 1}, {false, 1, 8, peerHost, 1}, {false, 0, 3, localHost, 1}}},
        {"channel two placeholder", 2,
            {channelZero, {false, 1, unset, "", 1}, {false, 2, unset, peerHost, 1}}},
        {"one-based/extra channel rows", 3,
            {{true, 0, 0, "another-host", 1}, {false, 1, unset, "", 1},
             {false, 2, 2, localHost, 1}, {false, 3, unset, peerHost, 1}}, 2},
        {"wrong peer channel", 1, {channelZero, {false, 2, unset, peerHost, 1}}},
    };
}

void checkInbound(const Fixture& fixture, const cli::SettingsPeerContext& peer, std::uint32_t counter,
                  bool replyAlreadySent, bool keyboardConfigured) {
    const auto topology = flow::analyzeSettingsReplyPlan(
        fixture.rows, peer.localHostName, peer.localChannel, peer.peerHostName, peer.peerChannel);
    const auto plan = cli::planInboundSettings(fixture.rows, peer, counter, replyAlreadySent, keyboardConfigured);
    const bool removal = topology.action == flow::SettingsReplyPlan::Action::RemoveFromFlow;
    const bool confirmed = topology.action == flow::SettingsReplyPlan::Action::Reply &&
                           topology.peerRowConfirmed && !topology.duplicateLocalRows;
    require(plan.removeFromFlow == removal && plan.peerRowsConfirmed == confirmed,
            fixture.name + ": inbound topology decision changed");
    require(plan.sendReply == (!removal && !replyAlreadySent), fixture.name + ": inbound reply count changed");
    require(plan.reply.counter.value() == std::uint32_t(counter + 1), fixture.name + ": inbound counter changed");
    require(plan.reply.localChannel.value() == peer.localChannel, fixture.name + ": inbound local channel changed");

    // Preserve inbound's row-scan asymmetry and last-row-wins behavior. The
    // former compact/channel-zero row must not override local configuration.
    auto localKeyboard = peer.localKeyboardChannel;
    auto peerChannel = peer.peerChannel;
    auto peerKeyboard = peer.peerChannel;
    for (const auto& row : fixture.rows) {
        if (!row.isCompact && row.hostName == peer.peerHostName && row.channel == peer.peerChannel) {
            peerChannel = row.channel;
            peerKeyboard = row.keyboardChannel == unset ? row.channel : row.keyboardChannel;
        }
    }
    require(plan.reply.localKeyboardChannel.value() == localKeyboard &&
                plan.reply.peerChannel.value() == peerChannel && plan.reply.peerKeyboardChannel.value() == peerKeyboard,
            fixture.name + ": inbound row channel selection changed");
}

void checkOutbound(const Fixture& fixture, const cli::SettingsPeerContext& peer, std::uint32_t counter,
                   cli::OutboundSettingsMode mode, bool alreadyConfirmed, int repliesSent) {
    using Action = cli::OutboundSettingsPlan::Action;
    const auto topology = flow::analyzeSettingsReplyPlan(
        fixture.rows, peer.localHostName, peer.localChannel, peer.peerHostName, peer.peerChannel);
    const auto plan = cli::planOutboundSettings(fixture.rows, peer, counter, mode, alreadyConfirmed, repliesSent);
    const bool confirmed = topology.action == flow::SettingsReplyPlan::Action::Reply &&
                           topology.peerRowConfirmed && !topology.duplicateLocalRows;
    // Independent transcription of the old branch order, including permissive
    // confirmed-saved behavior and the post-removal finalization shortcut.
    Action expected;
    bool sendReply = false;
    if (topology.action == flow::SettingsReplyPlan::Action::RemoveFromFlow) {
        expected = Action::RemoveFromFlow;
    } else if (mode == cli::OutboundSettingsMode::SavedReconnect && !alreadyConfirmed && !confirmed) {
        expected = Action::DeferProvisional;
    } else if (mode == cli::OutboundSettingsMode::SavedReconnect) {
        expected = Action::SavedReconnect;
        sendReply = repliesSent < 1;
    } else if (topology.action == flow::SettingsReplyPlan::Action::Defer) {
        expected = Action::Defer;
    } else if (mode == cli::OutboundSettingsMode::PostRemovePairing && confirmed) {
        expected = Action::FinalizeWithoutReply;
    } else if (repliesSent < (mode == cli::OutboundSettingsMode::PostRemovePairing ? 2 : 1)) {
        expected = Action::Reply;
        sendReply = true;
    } else {
        expected = Action::ReplyLimitReached;
    }
    require(plan.action == expected && plan.sendReply == sendReply && plan.peerRowsConfirmed == confirmed,
            fixture.name + ": outbound branch/reply eligibility changed");
    require(plan.reply.counter.value() == counter, fixture.name + ": outbound echoed counter changed");
    require(plan.reply.localChannel == topology.localChannel &&
                plan.reply.localKeyboardChannel.value() == peer.localKeyboardChannel &&
                plan.reply.peerChannel == topology.peerChannel &&
                plan.reply.peerKeyboardChannel == topology.peerKeyboardChannel,
            fixture.name + ": outbound channel conversion/keyboard override changed");
}

void testDirectionSpecificSettingsPlans() {
    for (const auto& fixture : fixtures()) {
        for (const auto localKeyboard : {unset, 0u, 1u, 6u}) {
            const cli::SettingsPeerContext peer{localHost, fixture.localChannel, localKeyboard, peerHost, fixture.peerChannel};
            for (const auto counter : {0u, 100u, unset}) {
                for (const bool sent : {false, true}) {
                    for (const bool keyboard : {false, true})
                        checkInbound(fixture, peer, counter, sent, keyboard);
                }
                for (const auto mode : {cli::OutboundSettingsMode::SavedReconnect,
                                        cli::OutboundSettingsMode::FreshPairing,
                                        cli::OutboundSettingsMode::PostRemovePairing}) {
                    for (const bool confirmed : {false, true}) {
                        for (int count = 0; count <= 3; ++count)
                            checkOutbound(fixture, peer, counter, mode, confirmed, count);
                    }
                }
            }
        }
    }
}

void testKnownAsymmetriesStayExplicit() {
    const cli::SettingsPeerContext peer{localHost, 0, unset, peerHost, 1};
    const auto inbound = cli::planInboundSettings({}, peer, 100, false, false);
    const auto provisional = cli::planOutboundSettings({}, peer, 100, cli::OutboundSettingsMode::SavedReconnect, false, 0);
    const auto saved = cli::planOutboundSettings({}, peer, 100, cli::OutboundSettingsMode::SavedReconnect, true, 0);
    require(inbound.sendReply && !inbound.peerRowsConfirmed && inbound.reply.counter.value() == 101,
            "unparsed inbound Settings no longer has its existing one-reply policy");
    require(provisional.action == cli::OutboundSettingsPlan::Action::DeferProvisional && !provisional.sendReply,
            "unparsed provisional saved Settings became replyable");
    require(saved.action == cli::OutboundSettingsPlan::Action::SavedReconnect && saved.sendReply &&
                !saved.peerRowsConfirmed && saved.reply.counter.value() == 100,
            "confirmed saved Settings permissive policy changed during extraction");
}
}  // namespace

int main() {
    try {
        testDirectionSpecificSettingsPlans();
        testKnownAsymmetriesStayExplicit();
        std::cout << "session Settings policy tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << "session Settings policy test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
