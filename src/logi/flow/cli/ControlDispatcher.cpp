
#include "logi/flow/cli/ControlDispatcher.hpp"

#include "logi/flow/cli/CliCommon.hpp"   // elapsedMs, tokenValue, parseInt, parseDouble, fmtFloat
#include "logi/flow/cli/CliPeers.hpp"    // peersControlReply
#include "logi/flow/cli/SocketUtil.hpp"  // validIpOrAny
#include "logi/flow/cli/SessionReadiness.hpp"
#include "logi/flow/control/FlowStatus.hpp"

#include <algorithm>
#include <sstream>

namespace logi::flow::cli {

using logi::flow::lib::flowSlotFromLocalChannel;

namespace {
// Daemon-local timeouts (ms) used only by the control dispatcher.
// Kept here so the struct doesn't need them passed in.
constexpr std::int64_t kMaxManualAdvertiseMs = 30000;
constexpr std::int64_t kPairAdvertiseDiscoveryPreferMs = 3000;
constexpr std::int64_t kDefaultControlScanMs = 3000;

void clearRemoteClipboardFiles(ClipboardSyncState& state) {
    state.remoteFilePending = false;
    state.remoteFileDescriptors.clear();
    state.remoteFiles.clear();
    state.remoteFileClipboardId.clear();
    state.remoteFileRequestId.clear();
}
}  // namespace

ControlDispatchResult ControlDispatcher::handleServerControl(const logi::flow::cli::Args& tokens, bool isConnected,
                                             bool sessionReadyForUnpair, const std::string& peerHostName,
                                             bool peerChannelKnown, std::uint32_t peerChannel, int sessionFrames,
                                             const Bytes& sessionKeyId,
                                              const std::function<Bytes(const ControlSwitchRequest&)>& sendSwitch,
                                             const std::function<bool(std::string*)>& sendUnpair) {
    if (tokens.empty() || tokens[0] == "status") {
        const bool paired = SessionReadiness::paired(peerState);
        const std::string statusPeerHostName =
            isConnected ? (!peerHostName.empty() ? peerHostName : peerState.peerHostName) : peerState.peerHostName;
        const bool statusPeerChannelKnown = peerChannelKnown || peerState.valid;
        const std::uint32_t statusPeerChannel = peerChannelKnown ? peerChannel : peerState.peerChannel;
        const bool fileClipboardActive = !clipboardState.remoteFileClipboardId.empty();
        std::ostringstream r;
        r << "ok connected=" << (isConnected ? 1 : 0) << " ready="
          << (isConnected && sessionReadyForUnpair ? 1 : 0) << " paired=" << (paired ? 1 : 0)
          << " advertising=" << (adState.advertisingActive(daemonStart) ? 1 : 0)
          << " pairing=" << (adState.pairingAdvertiseActive(daemonStart) ? 1 : 0)
          << " advertiseRemainingMs=" << adState.advertiseRemainingMs(daemonStart) << " peer=" << statusPeerHostName
          << " peerAddress=" << (peerState.valid ? peerState.peerAddress : "")
          << " peerChannel=" << (statusPeerChannelKnown ? std::to_string(statusPeerChannel) : "unknown")
          << " enabled=" << (peerState.enabled ? "true" : "false")
          << " peerEnabled=" << (peerState.enabled ? "true" : "false")
          << " flowEnabled=" << (flowServiceEnabled ? 1 : 0) << " flowChannel=" << localChannel
          << " flowSlot=" << flowSlotFromLocalChannel(static_cast<std::uint32_t>(localChannel))
          << " sessionFrames=" << sessionFrames
          << " sessionKeyId=" << bytesToHex(logi::flow::cli::left(sessionKeyId, 8))
          << " clipboardPending=" << (clipboardState.remotePending || fileClipboardActive ? 1 : 0)
          << " clipboardId=" << (fileClipboardActive ? clipboardState.remoteFileClipboardId
                                                       : clipboardState.remoteClipboardId)
          << " clipboardFormat=" << (fileClipboardActive ? "file"
                                                          : (clipboardState.remotePending ? clipboardState.remoteFormat
                                                                                          : ""));
        control::FlowStatus flowStatus;
        if (peerFlow.seen)
            flowStatus.move = control::FlowMove{peerFlow.seq, peerFlow.direction, peerFlow.position};
        if (peerFlow.ackSeen)
            flowStatus.acknowledgement = control::SwitchAcknowledgement{peerFlow.ackSeq, peerFlow.ackTarget};
        r << control::formatFlowStatus(flowStatus);
        r << " flowOwnerKnown=" << (peerFlow.ownership.known() ? 1 : 0)
          << " flowOwnerHostHex=" << bytesToHex(peerFlow.ownership.host())
          << " flowOwnerOs=" << peerFlow.ownership.os()
          << " flowMouseLocal=" << (peerFlow.ownership.localMouse().has_value()
                                       ? (*peerFlow.ownership.localMouse() ? "1" : "0") : "unknown");
        r << "\n";
        return r.str();
    }
    if (tokens[0] == "advertise") {
        std::string secondsValue = logi::flow::cli::tokenValue(tokens, "seconds"),
                    msValue = logi::flow::cli::tokenValue(tokens, "ms"),
                    peerValue = logi::flow::cli::tokenValue(tokens, "peer");
        const bool forcePair = std::find(tokens.begin(), tokens.end(), "pair") != tokens.end();
        const bool forcePostRemove = std::find(tokens.begin(), tokens.end(), "after-remove") != tokens.end() ||
                                     std::find(tokens.begin(), tokens.end(), "post-remove") != tokens.end();
        if (std::find(tokens.begin(), tokens.end(), "stop") != tokens.end()) {
            adState.untilMs = 0;
            adState.pairAdvertise = false;
            adState.pairOutboundAttempted = false;
            adState.pairAdvertiseAfterRemove = false;
            adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
            savedPeerPresenceEnabled = reconnectEnabled;
            savedPeerReconnectEnabled = reconnectEnabled;
            advertisePeerAddress.clear();
            pendingOutboundPeer.clear();
            queuedSavedPeerOutbound = false;
            adState.pingedBeaconSources.clear();
            return "ok advertising=0 pairing=0 advertiseRemainingMs=0\n";
        }
        int durationMs = static_cast<int>(kMaxManualAdvertiseMs);
        bool valueOk = true;
        if (!msValue.empty()) {
            auto v = logi::flow::cli::parseInt(msValue);
            valueOk = v.has_value();
            if (v)
                durationMs = *v;
        } else if (!secondsValue.empty()) {
            auto v = logi::flow::cli::parseDouble(secondsValue);
            valueOk = v && *v > 0.0 && *v <= 600.0;
            if (valueOk)
                durationMs = static_cast<int>(*v * 1000.0);
        }
        if (!peerValue.empty() && !logi::flow::cli::validIpOrAny(peerValue))
            return "error invalid advertise peer address\n";
        if (!valueOk || durationMs <= 0 || durationMs > 600000)
            return "error invalid advertise duration; use seconds/ms up to 600s\n";
        adState.untilMs = logi::flow::cli::elapsedMs(daemonStart) + durationMs;
        adState.pairOutboundAttempted = false;
        adState.pingedBeaconSources.clear();
        adState.clearRemovePendingGuard("explicit advertise", daemonStart, removeGuardFile, out);
        const bool pairInsteadOfSavedReconnect = forcePair || forcePostRemove || (peerState.valid && noReconnect);
        if (pairInsteadOfSavedReconnect) {
            if (peerState.valid) {
                out << (forcePair ? "forcing" : "starting") << " pairing advertise; clearing saved peer "
                    << peerState.peerHostName << "@" << peerState.peerAddress << "\n";
            }
            if (!logi::flow::cli::removePeerStateFile(stateFile))
                out << "warning: failed to remove peer state " << stateFile << "\n";
            if (!logi::flow::cli::removePeerStateFile(lastPeerFile))
                out << "warning: failed to remove last-peer state " << lastPeerFile << "\n";
            PersistedPeerState resetState;
            resetState.localHostName = peerState.localHostName;
            resetState.localChannel = static_cast<std::uint32_t>(localChannel);
            peerState = resetState;
            savedPeerPresenceEnabled = false;
            savedPeerReconnectEnabled = false;
            reconnectEnabled = false;
            queuedSavedPeerOutbound = false;
            adState.pairAdvertise = true;
            adState.pairAdvertiseAfterRemove = forcePostRemove;
            advertisePeerAddress = peerValue;
            pendingOutboundPeer = advertisePeerAddress;
            if (adState.pairAdvertiseAfterRemove && advertisePeerAddress.empty()) {
                adState.pairAdvertiseDiscoveryOnlyUntilMs = std::min<std::int64_t>(
                    adState.untilMs, logi::flow::cli::elapsedMs(daemonStart) + kPairAdvertiseDiscoveryPreferMs);
                out << "pairing advertise is using post-remove handshake mode from control flag\n";
                out << "pairing advertise after remove will briefly prefer InitiateDiscovery before beacon "
                       "fallback\n";
            } else {
                adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
            }
            if (adState.advertisingActive(daemonStart)) {
                if (!peerAddress.empty())
                    udp.sendBroadcastPresenceTo(peerAddress);
                if (!advertisePeerAddress.empty())
                    udp.sendBroadcastPresenceTo(advertisePeerAddress);
                udp.sendBroadcastPresenceTo(broadcastAddress);
            }
            return "ok advertising=1 pairing=1 forcePair=" + std::string(forcePair ? "1" : "0") +
                   " postRemove=" + std::string(adState.pairAdvertiseAfterRemove ? "1" : "0") +
                   " advertiseRemainingMs=" + std::to_string(adState.advertiseRemainingMs(daemonStart)) +
                   (advertisePeerAddress.empty() ? std::string{} : " peer=" + advertisePeerAddress) + "\n";
        }
        if (peerState.valid) {
            adState.pairAdvertise = false;
            adState.pairAdvertiseAfterRemove = false;
            adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
            savedPeerPresenceEnabled = true;
            savedPeerReconnectEnabled = !noReconnect;
            advertisePeerAddress.clear();
            if (savedPeerReconnectEnabled && !peerState.peerAddress.empty() && pendingOutboundPeer.empty()) {
                pendingOutboundPeer = peerState.peerAddress;
                queuedSavedPeerOutbound = true;
                out << "queued saved-peer reconnect to " << peerState.peerAddress << " after advertise\n";
            }
            if (adState.advertisingActive(daemonStart)) {
                if (!peerAddress.empty())
                    udp.sendBroadcastPresenceTo(peerAddress);
                if (!advertisePeerAddress.empty())
                    udp.sendBroadcastPresenceTo(advertisePeerAddress);
                udp.sendBroadcastPresenceTo(broadcastAddress);
            }
            return "ok advertising=1 pairing=0 presence=1 reconnect=" +
                   std::string(savedPeerReconnectEnabled ? "1" : "0") +
                   " advertiseRemainingMs=" + std::to_string(adState.advertiseRemainingMs(daemonStart)) +
                   " peer=" + peerState.peerAddress + "\n";
        }
        adState.pairAdvertise = true;
        savedPeerPresenceEnabled = false;
        savedPeerReconnectEnabled = false;
        reconnectEnabled = false;
        queuedSavedPeerOutbound = false;
        advertisePeerAddress = peerValue;
        pendingOutboundPeer = advertisePeerAddress;
        adState.pairAdvertiseAfterRemove = forcePostRemove;
        if (adState.pairAdvertiseAfterRemove)
            out << "pairing advertise is using post-remove handshake mode from control flag\n";
        if (adState.pairAdvertiseAfterRemove && advertisePeerAddress.empty()) {
            adState.pairAdvertiseDiscoveryOnlyUntilMs = std::min<std::int64_t>(
                adState.untilMs, logi::flow::cli::elapsedMs(daemonStart) + kPairAdvertiseDiscoveryPreferMs);
            out << "pairing advertise after remove will briefly prefer InitiateDiscovery before beacon fallback\n";
        } else {
            adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
        }
        if (adState.advertisingActive(daemonStart)) {
            if (!peerAddress.empty())
                udp.sendBroadcastPresenceTo(peerAddress);
            if (!advertisePeerAddress.empty())
                udp.sendBroadcastPresenceTo(advertisePeerAddress);
            udp.sendBroadcastPresenceTo(broadcastAddress);
        }
        return "ok advertising=1 pairing=1 postRemove=" + std::string(adState.pairAdvertiseAfterRemove ? "1" : "0") +
               " advertiseRemainingMs=" + std::to_string(adState.advertiseRemainingMs(daemonStart)) +
               (advertisePeerAddress.empty() ? std::string{} : " peer=" + advertisePeerAddress) + "\n";
    }
    if (tokens[0] == "scan") {
        std::string secondsValue = logi::flow::cli::tokenValue(tokens, "seconds");
        std::string timeoutValue = logi::flow::cli::tokenValue(tokens, "timeout-ms");
        int scanMs = static_cast<int>(kDefaultControlScanMs);
        bool ok = true;
        if (!timeoutValue.empty()) {
            auto v = logi::flow::cli::parseInt(timeoutValue);
            ok = v.has_value();
            if (v)
                scanMs = *v;
        } else if (!secondsValue.empty()) {
            auto v = logi::flow::cli::parseDouble(secondsValue);
            ok = v && *v > 0.0 && *v <= 30.0;
            if (ok)
                scanMs = static_cast<int>(*v * 1000.0);
        }
        if (!ok || scanMs <= 0 || scanMs > kMaxManualAdvertiseMs)
            return "error invalid scan duration; use seconds/timeout-ms up to 30s\n";
        if (!scanFromDaemon)
            return Bytes("error daemon scanning is unavailable\n");
        return scanFromDaemon(scanMs, std::find(tokens.begin(), tokens.end(), "passive") == tokens.end(),
                              std::find(tokens.begin(), tokens.end(), "debug") != tokens.end());
    }
    if (tokens[0] == "unpair") {
        if (isConnected && (!sessionReadyForUnpair || !peerChannelKnown))
            return "error active Flow session is not fully paired; unpair was not sent and local state was retained\n";
        if (isConnected) {
            std::string message;
            if (!sendUnpair || !sendUnpair(&message))
                return "error failed to send Flow removal command" +
                       (message.empty() ? std::string("\n") : ": " + message + "\n");
            out << "control unpair: " << message << "\n";
        }
        PersistedPeerState resetState;
        resetState.localHostName = peerState.localHostName;
        resetState.localChannel = static_cast<std::uint32_t>(localChannel);
        peerState = resetState;
        savedPeerPresenceEnabled = false;
        savedPeerReconnectEnabled = false;
        reconnectEnabled = false;
        adState.untilMs = 0;
        adState.pairAdvertise = false;
        adState.pairOutboundAttempted = false;
        adState.pairAdvertiseAfterRemove = false;
        adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
        adState.pingedBeaconSources.clear();
        advertisePeerAddress.clear();
        pendingOutboundPeer.clear();
        queuedSavedPeerOutbound = false;
        adState.startRemovePendingGuard(logi::flow::cli::elapsedMs(daemonStart) + kPairAfterRemoveTimeoutMs,
                                        removeGuardFile, out);
        if (!logi::flow::cli::removePeerStateFile(stateFile))
            out << "warning: failed to remove peer state " << stateFile << "\n";
        if (!logi::flow::cli::removePeerStateFile(lastPeerFile))
            out << "warning: failed to remove last-peer state " << lastPeerFile << "\n";
        out << "control unpair: stopped advertising, canceled queued reconnects, and deleted peer state " << stateFile
            << "\n";
        return ControlAction::Unpair;
    }
    if (tokens[0] == "service-disable" || tokens[0] == "service-enable" || tokens[0] == "disable" ||
        tokens[0] == "enable" || tokens[0] == "flow-disable" || tokens[0] == "flow-enable") {
        flowServiceEnabled = tokens[0] == "service-enable" || tokens[0] == "enable" || tokens[0] == "flow-enable";
        if (setFlowServiceEnabled)
            setFlowServiceEnabled(flowServiceEnabled);
        return flowServiceEnabled ? "ok flowEnabled=1\n" : "ok flowEnabled=0\n";
    }
    if (tokens[0] == "peer-disable")
        return ControlAction::DisablePeer;
    if (tokens[0] == "peer-enable")
        return ControlAction::EnablePeer;
    if (tokens[0] == "device") {
        if (!handleDeviceSettings)
            return Bytes("error device settings updates are unavailable\n");
        DeviceCommandResult result = handleDeviceSettings(tokens);
        if (!logi::flow::cli::startsWith(result.reply, "ok"))
            return result.reply;
        if (result.refreshSessions && isConnected && peerChannelKnown)
            return ControlAction::RefreshDevices;
        return result.reply;
    }
    if (tokens[0] == "reload-devices" || tokens[0] == "refresh-devices") {
        if (!reloadDeviceSettings)
            return Bytes("error device settings reload is unavailable\n");
        Bytes reloadReply = reloadDeviceSettings();
        if (!logi::flow::cli::startsWith(reloadReply, "ok"))
            return reloadReply;
        if (isConnected && peerChannelKnown)
            return ControlAction::RefreshDevices;
        return reloadReply;
    }
    if (tokens[0] == "clipboard" || tokens[0] == "clip") {
        if (std::find(tokens.begin() + 1, tokens.end(), "pull") != tokens.end()) {
            std::ostringstream r;
            const std::string fileIndexValue = logi::flow::cli::tokenValue(tokens, "file-index");
            const std::string textOffsetValue = logi::flow::cli::tokenValue(tokens, "text-offset");
            const std::string lengthValue = logi::flow::cli::tokenValue(tokens, "length");
            const bool fileClipboardActive = !clipboardState.remoteFileClipboardId.empty();

            if (!fileIndexValue.empty() || !textOffsetValue.empty()) {
                const auto offset = logi::flow::cli::parseInt(fileIndexValue.empty() ? textOffsetValue
                                                                                     : logi::flow::cli::tokenValue(
                                                                                           tokens, "offset"));
                const auto length = logi::flow::cli::parseInt(lengthValue);
                if (!offset || *offset < 0 || !length || *length <= 0 ||
                    *length > static_cast<int>(logi::flow::kClipboardChunkBytes))
                    return Bytes("error invalid clipboard chunk range\n");

                if (!fileIndexValue.empty()) {
                    const auto fileIndex = logi::flow::cli::parseInt(fileIndexValue);
                    if (!fileIndex || *fileIndex < 0 || !fileClipboardActive || !clipboardState.remoteFilePending ||
                        static_cast<std::size_t>(*fileIndex) >= clipboardState.remoteFiles.size())
                        return Bytes("error clipboard file is not ready\n");
                    const auto& file = clipboardState.remoteFiles[static_cast<std::size_t>(*fileIndex)];
                    const auto fileSize = static_cast<std::uint64_t>(file.data.size());
                    if (static_cast<std::uint64_t>(*offset) > fileSize ||
                        static_cast<std::uint64_t>(*length) > fileSize - static_cast<std::uint64_t>(*offset))
                        return Bytes("error clipboard file chunk is out of range\n");
                    const Bytes chunk = file.data.substr(static_cast<std::size_t>(*offset),
                                                         static_cast<std::size_t>(*length));
                    out << "clipboard stage=ui-file-chunk fileIndex=" << *fileIndex << " offset=" << *offset
                        << " bytes=" << chunk.size() << '\n';
                    r << "ok clipboard pending=1 type=file-chunk clipboardId=" << clipboardState.remoteFileClipboardId
                      << " fileIndex=" << *fileIndex << " offset=" << *offset << " totalSize=" << fileSize
                      << " hex=" << bytesToHex(chunk) << "\n";
                    return r.str();
                }

                if (!clipboardState.remotePending)
                    return Bytes("error clipboard text is not ready\n");
                const auto totalSize = static_cast<std::uint64_t>(clipboardState.remoteData.size());
                if (static_cast<std::uint64_t>(*offset) > totalSize ||
                    static_cast<std::uint64_t>(*length) > totalSize - static_cast<std::uint64_t>(*offset))
                    return Bytes("error clipboard text chunk is out of range\n");
                const Bytes chunk = clipboardState.remoteData.substr(static_cast<std::size_t>(*offset),
                                                                      static_cast<std::size_t>(*length));
                r << "ok clipboard pending=1 type=text-chunk clipboardId=" << clipboardState.remoteClipboardId
                  << " format=" << clipboardState.remoteFormat << " offset=" << *offset << " totalSize=" << totalSize
                  << " hex=" << bytesToHex(chunk) << "\n";
                return r.str();
            }

            if (fileClipboardActive) {
                r << "ok clipboard pending=1 type=file clipboardId=" << clipboardState.remoteFileClipboardId
                  << " ready=" << (clipboardState.remoteFilePending ? 1 : 0);
                if (clipboardState.remoteFilePending) {
                    out << "clipboard stage=ui-file-metadata count=" << clipboardState.remoteFiles.size() << '\n';
                    r << " clipboardFileCount=" << clipboardState.remoteFiles.size();
                    for (std::size_t i = 0; i < clipboardState.remoteFiles.size(); ++i) {
                        const auto& file = clipboardState.remoteFiles[i];
                        r << " clipboardFile" << i << "NameHex=" << bytesToHex(file.descriptor.fileName)
                          << " clipboardFile" << i << "Size=" << file.data.size();
                    }
                }
                r << "\n";
                return r.str();
            }

            r << "ok clipboard pending=" << (clipboardState.remotePending ? 1 : 0);
            if (clipboardState.remotePending) {
                r << " type=text clipboardId=" << clipboardState.remoteClipboardId << " format="
                  << clipboardState.remoteFormat << " totalSize=" << clipboardState.remoteData.size();
            }
            r << "\n";
            return r.str();
        }
        if (std::find(tokens.begin() + 1, tokens.end(), "ack") != tokens.end()) {
            const std::string clipboardId = logi::flow::cli::tokenValue(tokens, "clipboardId");
            if (clipboardId.empty())
                return Bytes("error clipboard ack requires clipboardId\n");
            if (clipboardState.remotePending && clipboardState.remoteClipboardId == clipboardId) {
                clipboardState.clearRemotePending();
                return Bytes("ok clipboard acknowledged\n");
            }
            if (!clipboardState.remoteFileClipboardId.empty() &&
                clipboardState.remoteFileClipboardId == clipboardId && clipboardState.remoteFilePending) {
                out << "clipboard stage=ui-ack type=file count=" << clipboardState.remoteFiles.size() << '\n';
                clearRemoteClipboardFiles(clipboardState);
                return Bytes("ok clipboard acknowledged\n");
            }
            return Bytes("error clipboard id is not ready to acknowledge\n");
        }
        // Check for file clipboard (format=file file=<path>)
        const std::string formatVal = logi::flow::cli::tokenValue(tokens, "format");
        if (formatVal == "file")
            return ControlAction::AdvertiseClipboardFiles;
        return ControlAction::AdvertiseClipboardText;
    }
    if (tokens[0] == "switch" && (!flowServiceEnabled || !peerState.enabled))
        return "error Flow switching is paused\n";
    if (tokens[0] == "switch") {
        std::string error;
        const auto request = parseControlSwitchRequest(tokens, &error);
        if (!request)
            return Bytes("error " + error + "\n");
        if (!sendSwitch)
            return Bytes("error no active Flow session\n");
        return sendSwitch(*request);
    }
    return "error unknown command; use status, advertise, scan, switch, clipboard, unpair, "
           "service-enable, service-disable, peer-enable, peer-disable, or reload-devices\n";
}

}  // namespace logi::flow::cli
