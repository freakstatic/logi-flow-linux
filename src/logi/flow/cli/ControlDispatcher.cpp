
#include "logi/flow/cli/ControlDispatcher.hpp"

#include "logi/flow/cli/CliCommon.hpp"   // elapsedMs, tokenValue, parseInt, parseDouble, fmtFloat
#include "logi/flow/cli/CliPeers.hpp"    // peersControlReply
#include "logi/flow/cli/SocketUtil.hpp"  // validIpOrAny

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
}  // namespace

Bytes ControlDispatcher::handleServerControl(const logi::flow::cli::Args& tokens, bool isConnected,
                                             const std::string& peerHostName, bool peerChannelKnown,
                                             std::uint32_t peerChannel, int sessionFrames, const Bytes& sessionKeyId,
                                             const std::function<Bytes()>& sendSwitch) {
    if (tokens.empty() || tokens[0] == "status") {
        const bool paired = peerState.valid;
        const std::string statusPeerHostName =
            isConnected ? (!peerHostName.empty() ? peerHostName : peerState.peerHostName) : peerState.peerHostName;
        const bool statusPeerChannelKnown = peerChannelKnown || peerState.valid;
        const std::uint32_t statusPeerChannel = peerChannelKnown ? peerChannel : peerState.peerChannel;
        std::ostringstream r;
        r << "ok connected=" << (isConnected ? 1 : 0) << " paired=" << (paired ? 1 : 0)
          << " advertising=" << (adState.advertisingActive(daemonStart) ? 1 : 0)
          << " pairing=" << (adState.pairingAdvertiseActive(daemonStart) ? 1 : 0)
          << " advertiseRemainingMs=" << adState.advertiseRemainingMs(daemonStart) << " peer=" << statusPeerHostName
          << " peerAddress=" << (peerState.valid ? peerState.peerAddress : "")
          << " peerChannel=" << (statusPeerChannelKnown ? std::to_string(statusPeerChannel) : "unknown")
          << " enabled=" << (peerState.enabled ? "true" : "false") << " flowChannel=" << localChannel
          << " flowSlot=" << flowSlotFromLocalChannel(std::uint32_t(localChannel)) << " sessionFrames=" << sessionFrames
          << " sessionKeyId=" << bytesToHex(logi::flow::cli::left(sessionKeyId, 8))
          << " clipboardPending=" << (clipboardState.remotePending ? 1 : 0)
          << " clipboardId=" << clipboardState.remoteClipboardId
          << " clipboardFormat=" << (clipboardState.remotePending ? clipboardState.remoteFormat : "");
        if (peerFlow.seen)
            r << " peerFlow.seq=" << peerFlow.seq << " peerFlow.direction=" << peerFlow.direction
              << " peerFlow.position=" << logi::flow::cli::fmtFloat(peerFlow.position, 6);
        if (peerFlow.ackSeen)
            r << " peerFlow.ackSeq=" << peerFlow.ackSeq << " peerFlow.ackTarget=" << peerFlow.ackTarget;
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
            adState.pingedBeaconSources.clear();
            return "ok advertising=0 pairing=0 advertiseRemainingMs=0\n";
        }
        int durationMs = int(kMaxManualAdvertiseMs);
        bool valueOk = true;
        if (!msValue.empty()) {
            auto v = logi::flow::cli::parseInt(msValue);
            valueOk = bool(v);
            if (v)
                durationMs = *v;
        } else if (!secondsValue.empty()) {
            auto v = logi::flow::cli::parseDouble(secondsValue);
            valueOk = bool(v);
            if (v)
                durationMs = int(*v * 1000.0);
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
                if (!logi::flow::cli::removePeerStateFile(stateFile))
                    out << "warning: failed to remove peer state " << stateFile << "\n";
            }
            peerState.valid = false;
            peerState.enabled = true;
            savedPeerPresenceEnabled = false;
            savedPeerReconnectEnabled = false;
            reconnectEnabled = false;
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
        int scanMs = int(kDefaultControlScanMs);
        bool ok = true;
        if (!timeoutValue.empty()) {
            auto v = logi::flow::cli::parseInt(timeoutValue);
            ok = bool(v);
            if (v)
                scanMs = *v;
        } else if (!secondsValue.empty()) {
            auto v = logi::flow::cli::parseDouble(secondsValue);
            ok = bool(v);
            if (v)
                scanMs = int(*v * 1000.0);
        }
        if (!ok || scanMs <= 0 || scanMs > kMaxManualAdvertiseMs)
            return "error invalid scan duration; use seconds/timeout-ms up to 30s\n";
        return logi::flow::cli::peersControlReply(
            scanFromDaemon(scanMs, std::find(tokens.begin(), tokens.end(), "passive") == tokens.end()),
            std::find(tokens.begin(), tokens.end(), "debug") != tokens.end());
    }
    if (tokens[0] == "unpair") {
        peerState.valid = false;
        peerState.enabled = true;
        savedPeerPresenceEnabled = false;
        savedPeerReconnectEnabled = false;
        reconnectEnabled = false;
        adState.pairAdvertiseAfterRemove = false;
        adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
        adState.clearRemovePendingGuard("control unpair", daemonStart, removeGuardFile, out);
        if (!logi::flow::cli::removePeerStateFile(stateFile))
            out << "warning: failed to remove peer state " << stateFile << "\n";
        if (!logi::flow::cli::removePeerStateFile(lastPeerFile))
            out << "warning: failed to remove last-peer state " << lastPeerFile << "\n";
        out << "control unpair: deleted peer state " << stateFile << "\n";
        return Bytes("defer:unpair\n");
    }
    if (tokens[0] == "disable")
        return Bytes("defer:disable\n");
    if (tokens[0] == "enable")
        return Bytes("defer:enable\n");
    if (tokens[0] == "device") {
        if (!handleDeviceSettings)
            return Bytes("error device settings updates are unavailable\n");
        DeviceCommandResult result = handleDeviceSettings(tokens);
        if (!logi::flow::cli::startsWith(result.reply, "ok"))
            return result.reply;
        if (result.refreshSessions && isConnected && peerChannelKnown)
            return Bytes("defer:refresh-devices\n");
        return result.reply;
    }
    if (tokens[0] == "reload-devices" || tokens[0] == "refresh-devices") {
        if (!reloadDeviceSettings)
            return Bytes("error device settings reload is unavailable\n");
        Bytes reloadReply = reloadDeviceSettings();
        if (!logi::flow::cli::startsWith(reloadReply, "ok"))
            return reloadReply;
        if (isConnected && peerChannelKnown)
            return Bytes("defer:refresh-devices\n");
        return reloadReply;
    }
    if (tokens[0] == "clipboard" || tokens[0] == "clip") {
        if (std::find(tokens.begin() + 1, tokens.end(), "pull") != tokens.end()) {
            std::ostringstream r;
            r << "ok clipboard pending=" << (clipboardState.remotePending ? 1 : 0);
            if (clipboardState.remotePending) {
                r << " clipboardId=" << clipboardState.remoteClipboardId << " format=" << clipboardState.remoteFormat
                  << " hex=" << bytesToHex(clipboardState.remoteData);
                // remoteData is already decompressed by rememberRemote() for
                // text/* formats; expose it directly so the UI can paste it
                // verbatim.  Echo the decoded text when printable.
                if (!clipboardState.remoteData.empty()) {
                    bool printable = true;
                    for (char c : clipboardState.remoteData) {
                        const auto u = static_cast<unsigned char>(c);
                        if (u < 0x09 || (u > 0x0d && u < 0x20 && u != 0x1b)) {
                            printable = false;
                            break;
                        }
                    }
                    if (printable)
                        r << " text=\""
                          << std::string(clipboardState.remoteData.begin(), clipboardState.remoteData.end()) << "\"";
                }
                clipboardState.clearRemotePending();
            }
            r << "\n";
            return r.str();
        }
        return Bytes("defer:clipboard\n");
    }
    if (tokens[0] == "switch")
        return sendSwitch();
    return "error unknown command; use status, advertise, scan, switch, clipboard, unpair, disable, enable, or "
           "reload-devices\n";
}

}  // namespace logi::flow::cli
