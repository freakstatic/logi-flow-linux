#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommandOptions.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliControlProtocol.hpp"
#include "logi/flow/cli/CliOptionParser.hpp"
#include "logi/flow/cli/CliSetup.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/DeviceIdentity.hpp"
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/PreSessionControlHandler.hpp"
#include "logi/flow/cli/ScanRunner.hpp"
#include "logi/flow/cli/SessionControlHandler.hpp"
#include "logi/flow/cli/SessionReadiness.hpp"
#include "logi/flow/cli/SetupDeviceSelection.hpp"
#include "logi/flow/cli/UdpSender.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"

#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace logi::flow::cli {

// The test runner injects device enumeration and channel inference. These
// stubs satisfy the command wrapper's production references without touching
// host hardware.
std::vector<HidRawDeviceInfo> enumerateHidrawDevices() {
    return {};
}

std::optional<int> inferFlowChannelFromHidDevice(const std::string&, int, std::ostream*, std::string*,
                                                 HidppDiscoveryCache*) {
    return std::nullopt;
}

}  // namespace logi::flow::cli

namespace {

namespace cli = logi::flow::cli;

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

void testFiniteNumericInput() {
    for (const auto& invalid :
         {std::string("nan"), std::string("inf"), std::string("-infinity"), std::string("0.5\0junk", 8),
          std::string(" "), std::string("1e9999"), std::string("1e-9999"), std::string("0.5 ")}) {
        require(!cli::parseDouble(invalid), "invalid numeric input accepted: " + invalid);
    }
    require(cli::parseDouble("0.5") == 0.5 && cli::parseDouble("-1") == -1.0, "valid numeric input changed");
    require(cli::parseDouble("\t+0.5") == 0.5 && cli::parseDouble(" +0x1.8p+1") == 3.0,
            "established leading-whitespace/sign/hex float grammar changed");
    in_addr address{};
    require(!cli::parseIp(std::string("127.0.0.1\0junk", 14), &address), "embedded-NUL IPv4 accepted");
    cli::PeerFlowState state;
    std::ostringstream output;
    for (const auto* payload : {"000000007fc00000", "000000007f800000", "00000000ff800000"}) {
        cli::notePeerInitiateFlow(cli::hexToBytes(payload), "test", &state, output);
        require(!state.seen && state.seq == 0, "non-finite peer position changed flow state");
    }
    cli::notePeerInitiateFlow(cli::hexToBytes("000000003f800000"), "test", &state, output);
    require(state.seen && state.seq == 1 && state.position == 1.0F, "valid peer position rejected");
}

void testJsonEscaping() {
    require(cli::jsonEscape(std::string("\0\x01\x1f", 3)) == "\\u0000\\u0001\\u001f",
            "JSON control bytes lost zero padding or lowercase hex");
    require(cli::jsonEscape("\"\\\b\f\n\r\t") == "\\\"\\\\\\b\\f\\n\\r\\t", "JSON short escape spelling changed");
    const std::string nonAscii("\x7f\x80\xff", 3);
    require(cli::jsonEscape(nonAscii) == nonAscii, "JSON escaping changed non-control bytes");
    require(cli::jq("value") == "\"value\"", "JSON quoting changed");
}

std::array<cli::UniqueFd, 2> socketPair() {
    int fds[2];
    require(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0, "socketpair failed");
    return {cli::UniqueFd(fds[0]), cli::UniqueFd(fds[1])};
}

std::string readAvailable(int fd) {
    std::string result;
    std::array<char, 4096> buffer{};
    for (;;) {
        const ssize_t n = recv(fd, buffer.data(), buffer.size(), MSG_DONTWAIT);
        if (n > 0)
            result.append(buffer.data(), static_cast<std::size_t>(n));
        else if (n < 0 && errno == EINTR)
            continue;
        else
            return result;
    }
}

cli::Bytes clipboardPayload(const cli::Bytes& wire, const cli::Bytes& key, const std::string& expectedClass) {
    namespace flow = logi::flow::lib;
    flow::Frame frame;
    std::string error;
    require(flow::parseMarconiFrame(wire, &frame, &error), "clipboard frame parse failed: " + error);
    cli::Bytes plaintext;
    require(flow::decryptAesGcm(frame, key, &plaintext, &error), "clipboard frame decrypt failed: " + error);
    const auto packet = flow::parsePlaintextFarsPacket(plaintext);
    require(packet.klass() == "GlobalDataPacket", "clipboard frame outer class mismatch");
    std::string innerClass;
    cli::Bytes payload;
    require(flow::parseGlobalDataPayload(packet.payload(), &innerClass, &payload), "clipboard envelope parse failed");
    require(innerClass == expectedClass, "clipboard frame inner class mismatch");
    return payload;
}

void testDeferredControlAndScans() {
    using namespace std::chrono_literals;
    const auto now = cli::Clock::now();
    cli::ControlInput input;
    int dispatches = 0;
    auto delayed = socketPair();
    auto status = socketPair();
    require(input.addClient(std::move(delayed[0]), now) && input.addClient(std::move(status[0]), now),
            "could not add deferred clients");
    require(cli::writeAll(delayed[1].get(), "scan\n") && cli::writeAll(status[1].get(), "status\n"),
            "could not write deferred commands");
    auto dispatch = [&](const std::string& request) -> cli::ControlReply {
        ++dispatches;
        if (request == "status")
            return cli::Bytes("ok status\n");
        return cli::PendingControlReply{now + 32s, [now](cli::Clock::time_point time) -> std::optional<cli::Bytes> {
                                            return time < now + 30s ? std::nullopt
                                                                    : std::optional<cli::Bytes>("ok scan\n");
                                        }};
    };
    input.process(-1, dispatch, now);
    require(input.hasPendingReplies() && readAvailable(delayed[1].get()).empty() &&
                readAvailable(status[1].get()) == "ok status\n",
            "pending scan blocked status");
    input.process(-1, dispatch, now + 29s);
    require(readAvailable(delayed[1].get()).empty(), "scan completed early");
    input.process(-1, dispatch, now + 30s);
    require(!input.hasPendingReplies() && readAvailable(delayed[1].get()) == "ok scan\n" && dispatches == 2,
            "long scan timed out or dispatched more than once");
    auto expired = socketPair();
    require(input.addClient(std::move(expired[0]), now), "could not add expiry client");
    require(cli::writeAll(expired[1].get(), "scan\n"), "could not write expiry command");
    input.process(-1, dispatch, now);
    input.process(-1, dispatch, now + 32s);
    require(!input.hasPendingReplies() && readAvailable(expired[1].get()).starts_with("error control operation"),
            "deferred operation did not expire");

    const cli::Bytes keyId, key;
    std::string error;
    const std::set<std::string> localIps{"127.0.0.1"};
    cli::AdvertisingState advertising;
    int channel = 0;
    const std::string broadcast, peer;
    cli::ScanRunner scanner{keyId, key, error, localIps, advertising, now, channel, broadcast, peer};
    auto scan = scanner.begin(1000, false, true, now);
    auto shorter = scanner.begin(100, false, false, now);
    const logi::flow::lib::DiscoveryObservation observation{
        .keyId = "synthetic", .packetClass = "BeaconPacket", .hostName = "fixture", .flowChannel = 1};
    cli::UdpDatagram datagram{.data = "fixture", .senderAddress = "192.0.2.1", .senderPort = 59870};
    scanner.observe(datagram, 59871, observation, now);  // Directed discovery is not a scan result.
    require(shorter.poll(now + 100ms) == cli::peersControlReply({}, false), "directed discovery leaked into scan");
    scanner.observe(datagram, 59870, observation, now + 101ms);
    scanner.observe(datagram, 59870, observation, now + 101ms);
    require(!scan.poll(now + 999ms), "scan deadline was ignored");
    const auto result = scan.poll(now + 1000ms);
    require(result && result->find("fixture") != std::string::npos && result->starts_with("ok peers=1\n"),
            "scan lost or duplicated observations");
    require(shorter.poll(now + 1000ms) == cli::peersControlReply({}, false), "expired scan kept collecting");
    scan.poll = {};
    shorter.poll = {};
    scanner.begin(100, false, false, now);  // Dropped reply must not keep its results alive.
    require(scanner.scans.size() == 1 && scanner.scans.front().expired(), "runner owns abandoned scan results");
}

void testNonblockingControlInput() {
    cli::ControlInput input;
    const auto now = cli::ControlInput::Clock::now();
    std::vector<std::string> commands;
    const auto dispatch = [&](const std::string& command) {
        commands.push_back(command);
        return cli::Bytes("ok test\n");
    };
    auto fragmented = socketPair();
    require(input.addClient(std::move(fragmented[0]), now), "failed to add fragmented client");
    require(cli::writeAll(fragmented[1].get(), "clipboard hex=68"), "failed to write first fragment");
    input.process(-1, dispatch, now);
    require(commands.empty() && readAvailable(fragmented[1].get()).empty(), "partial control command was dispatched");

    // A stalled client must not hold up a different client's complete request.
    auto complete = socketPair();
    require(input.addClient(std::move(complete[0]), now), "failed to add complete client");
    require(cli::writeAll(complete[1].get(), "status\n"), "failed to write complete request");
    input.process(-1, dispatch, now);
    require(commands == std::vector<std::string>{"status"}, "stalled client blocked a complete request");
    require(readAvailable(complete[1].get()) == "ok test\n", "complete request reply mismatch");

    require(cli::writeAll(fragmented[1].get(), "69\n"), "failed to write final fragment");
    input.process(-1, dispatch, now);
    require(commands.back() == "clipboard hex=6869" && commands.size() == 2,
            "fragmented request was truncated or dispatched more than once");
    require(readAvailable(fragmented[1].get()) == "ok test\n", "fragmented request reply mismatch");

    auto incomplete = socketPair();
    require(input.addClient(std::move(incomplete[0]), now), "failed to add incomplete client");
    require(cli::writeAll(incomplete[1].get(), "clipboard hex=68"), "failed to write incomplete request");
    require(shutdown(incomplete[1].get(), SHUT_WR) == 0, "failed to terminate incomplete request");
    input.process(-1, dispatch, now);
    require(commands.size() == 2 && readAvailable(incomplete[1].get()) == "error incomplete control request\n",
            "EOF without newline executed a partial command");

    auto stalled = socketPair();
    require(input.addClient(std::move(stalled[0]), now), "failed to add stalled client");
    input.process(-1, dispatch, now + std::chrono::seconds(2));
    require(commands.size() == 2 && readAvailable(stalled[1].get()) == "error incomplete control request\n",
            "stalled control request was not rejected");

    auto oversized = socketPair();
    require(input.addClient(std::move(oversized[0]), now), "failed to add oversized client");
    const std::string block(4096, 'x');
    for (std::size_t offset = 0; offset < cli::ControlInput::kMaxRequestBytes; offset += block.size()) {
        require(cli::writeAll(oversized[1].get(), block), "failed to write oversized request fragment");
        input.process(-1, dispatch, now);
    }
    require(commands.size() == 2 && readAvailable(oversized[1].get()) == "error control request too large\n",
            "oversized command was silently truncated or dispatched");

    // Exactly the cap, including the newline, remains a complete valid line.
    auto maximum = socketPair();
    require(input.addClient(std::move(maximum[0]), now), "failed to add maximum-sized client");
    for (std::size_t offset = 0; offset < cli::ControlInput::kMaxRequestBytes; offset += block.size()) {
        std::string fragment = block;
        if (offset + fragment.size() == cli::ControlInput::kMaxRequestBytes)
            fragment.back() = '\n';
        require(cli::writeAll(maximum[1].get(), fragment), "failed to write maximum request fragment");
        input.process(-1, dispatch, now);
    }
    require(commands.size() == 3 && commands.back().size() == cli::ControlInput::kMaxRequestBytes - 1,
            "maximum-sized complete command was truncated or rejected");
    require(readAvailable(maximum[1].get()) == "ok test\n", "maximum request reply mismatch");

    auto multiple = socketPair();
    require(input.addClient(std::move(multiple[0]), now), "failed to add multi-command client");
    require(cli::writeAll(multiple[1].get(), "status\nclipboard hex=68\n"), "failed to write multiple commands");
    input.process(-1, dispatch, now);
    require(commands.size() == 3 && readAvailable(multiple[1].get()) == "error expected one control command\n",
            "multiple commands were silently truncated");
}

void testClipboardAdvertisementCommitAndRequests() {
    const cli::Bytes keyId(32, 'i');
    const cli::Bytes key(32, 'k');
    cli::ClipboardSyncState state;
    state.rememberLocal("old-text", "text/plain", "old private text");
    state.localFileClipboardId = "old-files";
    state.localFileDescriptors.emplace_back();
    std::string message;
    const cli::Args command{"clipboard", "hex=736563726574"};
    const auto unchanged = [&] {
        require(state.localClipboardId == "old-text" && state.localData == "old private text" &&
                    state.localFileClipboardId == "old-files" && state.localFileDescriptors.size() == 1,
                "failed clipboard advertisement replaced previous state");
    };
    require(cli::sendClipboardControlFrames(-1, keyId, key, "test-host", state, command, &message).starts_with("error"),
            "clipboard accepted an inactive session");
    unchanged();
    auto sockets = socketPair();
    require(cli::sendClipboardControlFrames(sockets[0].get(), keyId, cli::Bytes(1, 'x'), "test-host", state, command,
                                            &message)
                .starts_with("error"),
            "clipboard advertisement accepted an invalid encryption key");
    unchanged();
    auto failed = socketPair();
    failed[1].reset();
    require(cli::sendClipboardControlFrames(failed[0].get(), keyId, key, "test-host", state, command, &message)
                .starts_with("error"),
            "clipboard advertisement accepted a failed write");
    unchanged();

    const auto reply =
        cli::sendClipboardControlFrames(sockets[0].get(), keyId, key, "test-host", state, command, &message);
    require(reply.starts_with("ok") && state.localData == "secret" && state.localClipboardId.starts_with("test-host"),
            "successful advertisement did not commit local text: " + reply);
    require(state.localFileClipboardId.empty() && state.localFileDescriptors.empty(),
            "successful text advertisement retained previous files");
    require(reply.find("dataHex=") == std::string::npos && reply.find("736563726574") == std::string::npos &&
                message.find("secret") == std::string::npos,
            "clipboard success exposed raw text");
    logi::flow::lib::ClipboardUpdatePayload advertisement;
    require(logi::flow::lib::parseClipboardUpdatePayload(
                clipboardPayload(readAvailable(sockets[1].get()), key, "ClipboardUpdatePacket"), &advertisement) &&
                advertisement.clipboardId == state.localClipboardId &&
                advertisement.formats == std::vector<std::string>{"text/plain"},
            "text advertisement frame did not match committed state");
    for (const auto& [id, format] : std::vector<std::pair<std::string, std::string>>{
             {"wrong-id", "text/plain"}, {state.localClipboardId, "text/html"}, {state.localClipboardId, ""}}) {
        require(cli::sendClipboardFormatDataReply(sockets[0].get(), keyId, key, "test-host", state, id, "request",
                                                  format, &message)
                    .starts_with("error"),
                "unadvertised clipboard ID or format received local text");
        require(readAvailable(sockets[1].get()).empty(), "unadvertised request wrote a response frame");
    }
    const auto dataReply = cli::sendClipboardFormatDataReply(sockets[0].get(), keyId, key, "test-host", state,
                                                             state.localClipboardId, "request", "text/plain", &message);
    require(dataReply.starts_with("ok") && dataReply.find("dataHex=") == std::string::npos &&
                dataReply.find("736563726574") == std::string::npos,
            "valid format response failed or exposed raw text");
    logi::flow::lib::FormatDataPayload formatData;
    require(logi::flow::lib::parseFormatDataPayload(
                clipboardPayload(readAvailable(sockets[1].get()), key, "FormatDataPacket"), &formatData) &&
                formatData.data == "secret" && formatData.clipboardId == state.localClipboardId,
            "valid format response frame had incorrect text or clipboard ID");

    std::string requestId = "stale";
    require(
        cli::sendClipboardGetFormatDataFrame(-1, keyId, key, "test-host", "remote", "text/plain", &message, &requestId)
                .starts_with("error") &&
            requestId.empty(),
        "failed text request left an output request ID");
    require(cli::sendClipboardGetFormatDataFrame(sockets[0].get(), keyId, key, "test-host", "remote", "text/plain",
                                                 &message, &requestId)
                    .starts_with("ok") &&
                requestId.size() == 32,
            "successful text request did not return its request ID");
    logi::flow::lib::GetFormatDataPayload request;
    require(logi::flow::lib::parseGetFormatDataPayload(
                clipboardPayload(readAvailable(sockets[1].get()), key, "GetFormatDataPacket"), &request) &&
                request.requestId == requestId,
            "output text request ID did not match the wire request ID");
    require(cli::sendGetFileDescriptorsFrame(-1, keyId, key, "test-host", "remote", &message, &requestId)
                    .starts_with("error") &&
                requestId.empty(),
            "failed descriptor request left an output request ID");
    require(cli::sendGetFileDescriptorsFrame(sockets[0].get(), keyId, key, "test-host", "remote", &message, &requestId)
                    .starts_with("ok") &&
                requestId.size() == 32,
            "successful descriptor request did not return its request ID");
}

void testSessionReadinessTransitions() {
    using Readiness = cli::SessionReadiness;
    for (const auto mode :
         {Readiness::Mode::Inbound, Readiness::Mode::OutboundSaved, Readiness::Mode::OutboundPairing}) {
        // Compare every prerequisite combination with the pre-refactor rules.
        for (unsigned mask = 0; mask < 128; ++mask) {
            const bool connected = mask & 1;
            cli::PersistedPeerState peer;
            peer.valid = mask & 2;
            peer.confirmed = mask & 4;
            const bool channelKnown = mask & 8;
            const bool settingsFinalized = mask & 16;
            const bool ownerHandshake = mask & 32;
            const bool removed = mask & 64;
            Readiness readiness(mode);
            readiness.finalizeSettings(settingsFinalized);
            if (ownerHandshake)
                readiness.noteOwnerHandshake();
            if (removed)
                readiness.remove();
            readiness.refresh(connected, peer, channelKnown);
            const bool expected = connected && peer.valid && peer.confirmed && ownerHandshake && !removed &&
                                  (mode == Readiness::Mode::OutboundSaved || settingsFinalized) &&
                                  (mode != Readiness::Mode::Inbound || channelKnown);
            require(readiness.ready() == expected, "readiness prerequisite rule changed");
            const std::string fields = std::string("ready=") + (expected ? "1" : "0") +
                                       " paired=" + (peer.valid && peer.confirmed ? "1" : "0");
            require(readiness.describe(connected, peer) == fields, "readiness log disagrees with control flags");
            const bool handoff = mode != Readiness::Mode::Inbound && ownerHandshake && peer.valid &&
                                 (mode != Readiness::Mode::OutboundSaved || peer.confirmed) && !removed;
            require(readiness.outboundHandoffCompleted(peer, false) == handoff, "outbound handoff result changed");
            require(!readiness.outboundHandoffCompleted(peer, true), "unpair retained outbound handoff result");
        }
    }

    cli::PersistedPeerState peer;
    peer.valid = true;
    peer.confirmed = false;
    Readiness saved(Readiness::Mode::OutboundSaved);
    saved.noteHeartbeatEchoed();
    saved.refresh(true, peer, true);
    require(saved.ownerHandshakeObserved() && !saved.ready() && saved.describe(true, peer) == "ready=0 paired=0",
            "provisional heartbeat was described as ready");
    peer.confirmed = true;
    require(!saved.ready(), "confirmation bypassed the existing explicit readiness refresh point");
    saved.refresh(true, peer, true);
    require(saved.ready(), "confirmed saved session did not become ready");
    require(saved.describe(false, peer) == "ready=0 paired=1", "disconnected session was described as ready");
    saved.remove();
    saved.noteOwnerHandshake();
    saved.finalizeSettings();
    saved.refresh(true, peer, true);
    require(!saved.ready() && !saved.ownerHandshakeObserved() && !saved.settingsFinalized(),
            "late owner/Settings revived removed readiness");
    saved.reset();
    require(!saved.ready() && !saved.ownerHandshakeObserved() && !saved.settingsFinalized(),
            "new connection retained readiness facts");

    Readiness inbound(Readiness::Mode::Inbound);
    inbound.finalizeSettings();
    inbound.noteHeartbeatEchoed();
    inbound.refresh(true, peer, true);
    require(!inbound.ready(), "inbound heartbeat substituted for a sent owner frame");
    inbound.noteOwnerHandshake();
    inbound.refresh(true, peer, true);
    require(inbound.ready(), "inbound owner/Settings did not finalize readiness");
    inbound.awaitOwnerHandshake();
    inbound.refresh(true, peer, true);
    require(!inbound.ready(), "awaiting owner retained refreshed readiness");
}

cli::HidRawDeviceInfo hidDevice(std::string path, std::string name, bool logitech = true) {
    cli::HidRawDeviceInfo device;
    device.path = std::move(path);
    device.hidName = std::move(name);
    device.isLogitech = logitech;
    device.vendorId = logitech ? 0x046d : 0x1234;
    return device;
}

void testOptionParsing() {
    std::string switchError;
    const auto automatic = cli::parseControlSwitchRequest({"switch", "direction=forward"}, &switchError);
    require(automatic && automatic->direction == 1 && automatic->position == 0.55 && automatic->count == 1 &&
                automatic->adaptiveRetry && automatic->hid.enabled,
            "switch defaults changed");
    const auto explicitSwitch = cli::parseControlSwitchRequest(
        {"switch", "direction=reverse", "pos=1", "count=10", "no-hid", "hid-index=0", "hid-timeout-ms=60000"},
        &switchError);
    require(explicitSwitch && !explicitSwitch->adaptiveRetry && explicitSwitch->count == 10 &&
                explicitSwitch->position == 1 && !explicitSwitch->hid.enabled && explicitSwitch->hid.index == 0 &&
                explicitSwitch->hid.timeoutMs == 60000,
            "typed switch options changed");
    for (const auto* invalid : {"pos=nan", "pos=-0.1", "pos=1.1", "count=0", "count=11", "hid-index=-1",
                                "hid-timeout-ms=0", "hid-timeout-ms=60001"}) {
        require(!cli::parseControlSwitchRequest({"switch", "direction=1", invalid}, &switchError),
                "invalid switch option accepted");
    }
    cli::SetupOptions setup;
    std::string error;
    require(cli::parseSetupOptions({"--mouse=0", "--keyboard", "2", "--channel", "7", "--dry-run"}, &setup, &error),
            "valid setup options did not parse: " + error);
    require(setup.mouseIndex == "0" && setup.keyboardIndex == "2" && setup.channel == 7 && setup.dryRun,
            "setup options were not mapped to typed values");

    require(!cli::parseSetupOptions({"--mouse", "0", "--mouse", "1"}, &setup, &error),
            "duplicate setup option was accepted");
    require(error == "duplicate option: --mouse", "duplicate setup option error mismatch");
    require(!cli::parseSetupOptions({"--channel", "256"}, &setup, &error), "out-of-range setup channel was accepted");
    require(!cli::parseSetupOptions({"--keyboard", "0", "--no-link-device"}, &setup, &error),
            "conflicting keyboard setup options were accepted");
    require(!cli::parseSetupOptions({"--dry-run", "--start"}, &setup, &error),
            "dry-run and start were accepted together");
    require(cli::parseSetupOptions({"--help", "--unknown"}, &setup, &error) && setup.help,
            "setup help should take precedence over other arguments");

    cli::StatusOptions status;
    require(cli::parseStatusOptions({"--host=192.168.1.9", "--port", "59901", "--watch", "--interval-ms=500", "--raw"},
                                    &status, &error),
            "valid status options did not parse: " + error);
    require(
        status.host == "192.168.1.9" && status.port == 59901 && status.watch && status.raw && status.intervalMs == 500,
        "status options were not mapped to typed values");
    require(!cli::parseStatusOptions({"--interval-ms", "500"}, &status, &error),
            "status interval without watch was accepted");
    require(!cli::parseStatusOptions({"--port", "65536"}, &status, &error), "out-of-range port was accepted");
    require(!cli::parseStatusOptions({"--verbose"}, &status, &error), "unknown status option was accepted");

    require(cli::parseLinkDeviceChoice(" yes ", false) == true, "yes link-device choice was not recognized");
    require(cli::parseLinkDeviceChoice("NO", true) == false, "no link-device choice was not recognized");
    require(cli::parseLinkDeviceChoice("", true) == true, "empty link-device choice did not keep its default");
    require(!cli::parseLinkDeviceChoice("maybe", false), "invalid link-device choice was accepted");

    const auto generic = cli::parseCliOptions({"--flag", "item", "--value=one"}, {{"--flag", false}, {"--value", true}},
                                              true, "test", &error);
    require(generic && generic->has("--flag") && generic->value("--value") == "one" &&
                generic->positionals == std::vector<std::string>{"item"},
            "generic CLI option parsing failed");
}

void testSetupDeviceSelectionAndIdentity() {
    auto mouse = hidDevice("/dev/hidraw0", "Logitech MX Master 3");
    mouse.uniq = "mouse-serial";
    mouse.productId = 0xb023;
    mouse.hasRelativeAxes = true;

    auto receiver = hidDevice("/dev/hidraw1", "Logitech USB Receiver");
    receiver.hasRelativeAxes = true;

    auto keyboard = hidDevice("/dev/hidraw2", "Logitech MX Keys");
    keyboard.uniq = "keyboard-serial";
    keyboard.productId = 0xb35b;
    keyboard.hasInputKeys = true;

    auto otherMouse = hidDevice("/dev/hidraw3", "Generic Mouse", false);
    otherMouse.hasRelativeAxes = true;
    const std::vector<cli::HidRawDeviceInfo> devices{mouse, receiver, keyboard, otherMouse};

    const auto mice = cli::setupDeviceIndices(devices, cli::SetupDeviceRole::Mouse);
    const auto keyboards = cli::setupDeviceIndices(devices, cli::SetupDeviceRole::Keyboard);
    require(mice == std::vector<std::size_t>{0}, "setup mouse list included a receiver or non-Logitech device");
    require(keyboards == std::vector<std::size_t>{2}, "setup keyboard list did not filter Logitech keyboards");
    require(cli::setupDeviceIndex(0, devices, mice, cli::SetupDeviceRole::Mouse) == 0,
            "zero-based mouse index did not map to the underlying HID device");
    require(cli::setupDeviceIndex(0, devices, keyboards, cli::SetupDeviceRole::Keyboard) == 2,
            "zero-based keyboard index did not map to the underlying HID device");
    require(!cli::setupDeviceIndex(1, devices, mice, cli::SetupDeviceRole::Mouse),
            "out-of-range setup index was accepted");

    cli::ConfiguredFlowDevice configuredMouse;
    configuredMouse.path = "/dev/hidraw9";
    configuredMouse.uniq = "mouse-serial";
    configuredMouse.vendorId = mouse.vendorId;
    configuredMouse.productId = mouse.productId;
    require(cli::configuredSetupDeviceIndex(devices, mice, configuredMouse) == 0,
            "saved setup selection did not match by stable serial");

    auto stalePathDevice = hidDevice("/dev/hidraw9", "Different mouse");
    stalePathDevice.uniq = "different-serial";
    stalePathDevice.productId = mouse.productId;
    auto movedMouse = mouse;
    movedMouse.path = "/dev/hidraw5";
    const auto resolved = cli::resolveConfiguredDevice(configuredMouse, {stalePathDevice, movedMouse});
    require(resolved && resolved->path == "/dev/hidraw5", "device resolution did not prefer matching serial over path");
    require(!cli::resolveConfiguredDevice(configuredMouse, {stalePathDevice}),
            "stale path matched a different device despite both serials being available");

    cli::ConfiguredFlowDevice pathOnly;
    pathOnly.path = "/dev/hidraw9";
    const auto pathResolved = cli::resolveConfiguredDevice(pathOnly, {stalePathDevice});
    require(pathResolved && pathResolved->path == "/dev/hidraw9", "path fallback failed when no serial was saved");

    auto mismatchedProduct = movedMouse;
    mismatchedProduct.productId++;
    require(!cli::configuredDeviceMatches(configuredMouse, mismatchedProduct),
            "serial match with a conflicting product ID was accepted");
    auto missingRuntimeSerial = mouse;
    missingRuntimeSerial.path = configuredMouse.path;
    missingRuntimeSerial.uniq.clear();
    require(cli::configuredDeviceMatches(configuredMouse, missingRuntimeSerial),
            "stored-path fallback failed when the current HID interface has no serial");
    require(cli::resolveConfiguredDevice(configuredMouse, {missingRuntimeSerial}).has_value(),
            "compatible path fallback did not resolve without a runtime serial");
    for (const bool missingConfiguredSerial : {false, true}) {
        auto configured = configuredMouse;
        if (missingConfiguredSerial)
            configured.uniq.clear();
        for (const bool vendorMismatch : {false, true}) {
            auto other = missingRuntimeSerial;
            if (vendorMismatch)
                other.vendorId ^= 1;
            else
                other.productId ^= 1;
            require(
                !cli::configuredDeviceMatches(configured, other) && !cli::resolveConfiguredDevice(configured, {other}),
                "path fallback accepted conflicting hardware IDs without serials");
            other.uniq = configuredMouse.uniq;
            require(
                !cli::configuredDeviceMatches(configured, other) && !cli::resolveConfiguredDevice(configured, {other}),
                "matching serial or path bypassed conflicting hardware IDs");
        }
    }
    auto legacy = configuredMouse;
    legacy.uniq.clear();
    legacy.vendorId = legacy.productId = 0;
    require(cli::configuredDeviceMatches(legacy, missingRuntimeSerial),
            "unspecified legacy hardware IDs stopped acting as wildcards");
}

cli::SetupRuntime setupRuntime(bool interactive = false) {
    auto mouse = hidDevice("/dev/hidraw-test-mouse", "Logitech MX Master 3");
    mouse.uniq = "setup-mouse";
    mouse.productId = 0xb023;
    mouse.hasRelativeAxes = true;

    auto keyboard = hidDevice("/dev/hidraw-test-keyboard", "Logitech MX Keys");
    keyboard.uniq = "setup-keyboard";
    keyboard.productId = 0xb35b;
    keyboard.hasInputKeys = true;

    cli::SetupRuntime runtime;
    runtime.settingsPath = "test-settings.conf";
    runtime.settings.flowDevice = cli::ConfiguredFlowDevice{.path = mouse.path,
                                                            .hidName = mouse.hidName,
                                                            .uniq = mouse.uniq,
                                                            .vendorId = mouse.vendorId,
                                                            .productId = mouse.productId,
                                                            .lastKnownFlowChannel = 3};
    runtime.settings.keyboardDevice = cli::ConfiguredFlowDevice{.path = keyboard.path,
                                                                .hidName = keyboard.hidName,
                                                                .uniq = keyboard.uniq,
                                                                .vendorId = keyboard.vendorId,
                                                                .productId = keyboard.productId,
                                                                .lastKnownFlowChannel = std::nullopt};
    runtime.devices = {mouse, keyboard};
    runtime.interactive = interactive;
    runtime.inferFlowChannel = [](const std::string&, int, std::ostream*, std::string*) {
        return std::optional<int>{};
    };
    return runtime;
}

void testSetupWorkflowWithoutHardware() {
    std::string error;
    cli::SetupOptions options;
    auto dryRunRuntime = setupRuntime();
    int saveCalls = 0;
    dryRunRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings&) {
        ++saveCalls;
        return true;
    };
    dryRunRuntime.reportInputDevicePermissions = [](std::ostream&) {};
    require(cli::parseSetupOptions({"--dry-run"}, &options, &error), "dry-run setup options failed to parse");
    std::istringstream noInput;
    std::ostringstream dryRunOut;
    std::ostringstream dryRunErr;
    require(cli::runSetup(options, dryRunRuntime, noInput, dryRunOut, dryRunErr) == 0,
            "setup dry run failed: " + dryRunErr.str());
    require(saveCalls == 0, "setup dry run called the settings persistence dependency");
    require(dryRunOut.str().find("Dry run: no configuration changed") != std::string::npos,
            "setup dry run did not report that settings were unchanged");

    auto disableRuntime = setupRuntime();
    disableRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings& settings) {
        ++saveCalls;
        require(!settings.keyboardDevice, "--no-link-device did not clear the keyboard setting");
        return true;
    };
    disableRuntime.reportInputDevicePermissions = [](std::ostream&) {};
    require(cli::parseSetupOptions({"--dry-run", "--no-link-device"}, &options, &error),
            "dry-run no-link options failed to parse: " + error);
    std::ostringstream disableOut;
    std::ostringstream disableErr;
    require(cli::runSetup(options, disableRuntime, noInput, disableOut, disableErr) == 0,
            "dry-run no-link setup failed: " + disableErr.str());
    require(saveCalls == 0, "dry-run no-link setup persisted settings");
    require(disableRuntime.settings.keyboardDevice.has_value(),
            "dry-run no-link setup mutated the injected settings snapshot");
    require(disableOut.str().find("Keyboard link: disabled") != std::string::npos,
            "dry-run no-link setup did not show the requested change");

    auto invalidRuntime = setupRuntime();
    invalidRuntime.settings.flowDevice.reset();
    invalidRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings&) {
        ++saveCalls;
        return true;
    };
    require(cli::parseSetupOptions({"--mouse", "1"}, &options, &error), "invalid-index options did not parse");
    std::ostringstream invalidOut;
    std::ostringstream invalidErr;
    require(cli::runSetup(options, invalidRuntime, noInput, invalidOut, invalidErr) == 2,
            "setup accepted an out-of-range mouse index");
    require(invalidErr.str().find("zero-based indexes") != std::string::npos,
            "setup invalid-index error did not explain the valid index list");

    auto interactiveRuntime = setupRuntime(true);
    int interactiveSaveCalls = 0;
    interactiveRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings& settings) {
        ++interactiveSaveCalls;
        require(settings.keyboardDevice && settings.keyboardDevice->uniq == "setup-keyboard",
                "interactive yes/index choices did not retain the selected keyboard");
        return true;
    };
    interactiveRuntime.reportInputDevicePermissions = [](std::ostream&) {};
    require(cli::parseSetupOptions({}, &options, &error), "interactive setup defaults failed to parse");
    std::istringstream answers("\nmaybe\nyes\n0\nn\n");
    std::ostringstream interactiveOut;
    std::ostringstream interactiveErr;
    require(cli::runSetup(options, interactiveRuntime, answers, interactiveOut, interactiveErr) == 0,
            "interactive setup failed: " + interactiveErr.str());
    require(interactiveSaveCalls == 1, "interactive setup did not persist once");
    require(interactiveErr.str().find("Please answer yes or no") != std::string::npos,
            "interactive setup did not reject an invalid yes/no answer");

    auto declineRuntime = setupRuntime(true);
    declineRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings& settings) {
        require(!settings.keyboardDevice, "interactive no choice did not clear the saved keyboard link");
        return true;
    };
    declineRuntime.reportInputDevicePermissions = [](std::ostream&) {};
    std::istringstream declineAnswers("\nno\nn\n");
    std::ostringstream declineOut;
    std::ostringstream declineErr;
    require(cli::runSetup(options, declineRuntime, declineAnswers, declineOut, declineErr) == 0,
            "interactive no-link setup failed: " + declineErr.str());
    require(declineOut.str().find("Keyboard link: disabled") != std::string::npos,
            "interactive no choice did not report keyboard linking disabled");
}

void testControlProtocolHelpers() {
    const auto fields = cli::parseControlFields("ok connected=1 peer=desktop peer=workstation count=4\n");
    require(fields.at("connected") == "1" && fields.at("peer") == "workstation" && fields.at("count") == "4",
            "control fields did not parse consistently");

    const std::string expectedStatus =
        "Daemon: running\n"
        "Flow: connected\n"
        "Pairing: paired\n"
        "Peer: desktop (192.168.1.20)\n"
        "Flow channel: 2 (slot 3)\n"
        "Peer channel: 1\n"
        "Advertising: active (pairing)\n"
        "Clipboard: pending text/plain (id clip-1)\n"
        "Session: 12 frame(s), key key-1\n";
    const auto human = cli::formatHumanStatus(
        "ok connected=1 ready=1 paired=true peer=desktop peerAddress=192.168.1.20 flowChannel=2 flowSlot=3 "
        "peerChannel=1 "
        "advertising=1 pairing=1 clipboardPending=1 clipboardFormat=text/plain clipboardId=clip-1 "
        "sessionFrames=12 sessionKeyId=key-1\n");
    require(human == expectedStatus, "human-readable status formatting mismatch");

    const auto handshaking = cli::formatHumanStatus("ok connected=1 ready=0 paired=false\n");
    require(handshaking.find("Flow: handshaking\n") != std::string::npos &&
                handshaking.find("Pairing: not paired\n") != std::string::npos,
            "incomplete Flow handshake was reported as connected or paired");

    std::uint64_t size = 0;
    require(cli::parseControlSize({{"size", "67108864"}}, "size", 64ULL * 1024 * 1024, &size) &&
                size == 64ULL * 1024 * 1024,
            "maximum control clipboard size was rejected");
    require(!cli::parseControlSize({{"size", "67108865"}}, "size", 64ULL * 1024 * 1024, &size),
            "control clipboard size above 64 MiB was accepted");

    cli::Bytes chunk;
    std::string error;
    require(cli::parseClipboardChunk("ok type=text-chunk clipboardId=clip-1 offset=0 totalSize=2 hex=6869\n",
                                     "text-chunk", "clip-1", 0, 2, &chunk, &error),
            "valid clipboard chunk failed validation: " + error);
    require(chunk == "hi", "clipboard chunk payload decode mismatch");
    require(cli::makeClipboardAckRequest("clip-1") == "clipboard ack clipboardId=clip-1\n",
            "clipboard acknowledgement request mismatch");
    require(cli::isClipboardAckSuccess("ok clipboard acknowledged\n"),
            "successful clipboard acknowledgement was not recognized");
    require(!cli::isClipboardAckSuccess("ok unrelated command\n"),
            "unrelated success response was accepted as a clipboard acknowledgement");
    require(!cli::isClipboardAckSuccess("ok clipboard acknowledged-no\n"),
            "malformed acknowledgement token was accepted");

    require(!cli::parseClipboardChunk("ok type=text-chunk clipboardId=other offset=0 totalSize=2 hex=6869\n",
                                      "text-chunk", "clip-1", 0, 2, &chunk, &error),
            "clipboard chunk with wrong clipboard ID was accepted");
    require(chunk.empty(), "failed clipboard chunk parsing left stale output data");
    require(!cli::parseClipboardChunk("ok type=text-chunk clipboardId=clip-1 offset=1 totalSize=2 hex=6869\n",
                                      "text-chunk", "clip-1", 0, 2, &chunk, &error),
            "clipboard chunk with wrong offset was accepted");
    require(!cli::parseClipboardChunk("ok type=text-chunk clipboardId=clip-1 offset=0 totalSize=2 hex=6x\n",
                                      "text-chunk", "clip-1", 0, 2, &chunk, &error),
            "clipboard chunk with invalid hex was accepted");
    require(!cli::parseClipboardChunk("ok type=text-chunk clipboardId=clip-1 offset=0 totalSize=67108865 hex=00\n",
                                      "text-chunk", "clip-1", 0, 67108865, &chunk, &error),
            "clipboard transfer above 64 MiB was accepted");

    const std::string oversizedHex(256 * 1024 * 2 + 2, 'a');
    const std::string oversizedResponse =
        "ok type=text-chunk clipboardId=clip-1 offset=0 totalSize=300000 hex=" + oversizedHex + "\n";
    require(!cli::parseClipboardChunk(oversizedResponse, "text-chunk", "clip-1", 0, 300000, &chunk, &error),
            "clipboard chunk larger than the chunk bound was accepted");
}

void testControlUnpairCancelsReconnectAndRemovesPeerSnapshots() {
    const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = std::filesystem::temp_directory_path() / ("logi-flow-cli-unpair-test-" + std::to_string(unique));
    std::filesystem::create_directories(root);
    const auto stateFile = (root / "paired-peer.conf").string();
    const auto lastPeerFile = stateFile + ".last";
    const auto removeGuardFile = stateFile + ".remove-pending";

    cli::PersistedPeerState peer;
    peer.valid = true;
    peer.peerAddress = "192.0.2.172";
    peer.peerHostName = "windows-peer";
    peer.localHostName = "linux-peer";
    peer.localChannel = 0;
    peer.peerChannel = 1;
    require(cli::savePeerState(stateFile, peer), "failed to create test peer state");
    require(cli::savePeerState(lastPeerFile, peer), "failed to create test last-peer snapshot");

    cli::PersistedPeerState provisional = peer;
    provisional.peerChannel = 2;
    provisional.peerAddress = "192.0.2.173";
    provisional.confirmed = false;
    const auto provisionalFile = (root / "provisional-peer.conf").string();
    require(cli::savePeerState(provisionalFile, provisional), "failed to save provisional peer state");
    const auto loadedProvisional = cli::loadPeerState(provisionalFile);
    require(loadedProvisional.valid && !loadedProvisional.confirmed,
            "provisional pairing state was restored as a confirmed peer");

    const auto legacyFile = (root / "legacy-peer.conf").string();
    {
        std::ofstream legacy(legacyFile);
        legacy << "peerAddress=192.0.2.174\npeerHostName=legacy-peer\nlocalHostName=linux-peer\n"
                  "localChannel=0\npeerChannel=1\nsettingsCounter=10\nenabled=true\n";
    }
    const auto loadedLegacy = cli::loadPeerState(legacyFile);
    require(loadedLegacy.valid && loadedLegacy.confirmed,
            "legacy saved-peer state without a confirmation field was not treated as paired");

    cli::AdvertisingState advertising;
    advertising.untilMs = cli::AdvertisingState::kForever;
    advertising.pairAdvertise = true;
    advertising.pairOutboundAttempted = true;
    cli::PeerFlowState peerFlow;
    cli::ClipboardSyncState clipboardState;
    int localChannel = 0;
    cli::Bytes bootstrapKeyId;
    cli::Bytes bootstrapKey;
    std::string error;
    const std::string localHostName = "linux-peer";
    const std::string broadcastAddress = "192.0.2.255";
    const std::string configuredPeerAddress = "192.0.2.172";
    cli::PeerConnectionState connection{
        .reconnectEnabled = true,
        .savedPeerPresenceEnabled = true,
        .savedPeerReconnectEnabled = true,
        .advertisePeerAddress = configuredPeerAddress,
        .pendingOutboundPeer = configuredPeerAddress,
        .queuedSavedPeerOutbound = true,
    };
    bool flowServiceEnabled = true;
    const bool manualAdvertise = true;
    const bool noReconnect = false;
    std::ostringstream output;
    cli::UdpSender udp{localChannel, bootstrapKeyId, bootstrapKey, error, localHostName, broadcastAddress};
    const auto daemonStart = cli::Clock::now();
    cli::ControlDispatcher dispatcher{
        .peerState = peer,
        .adState = advertising,
        .peerFlow = peerFlow,
        .clipboardState = clipboardState,
        .udp = udp,
        .daemonStart = daemonStart,
        .localChannel = localChannel,
        .removeGuardFile = removeGuardFile,
        .stateFile = stateFile,
        .lastPeerFile = lastPeerFile,
        .peerAddress = configuredPeerAddress,
        .broadcastAddress = broadcastAddress,
        .flowServiceEnabled = flowServiceEnabled,
        .connection = connection,
        .manualAdvertise = manualAdvertise,
        .noReconnect = noReconnect,
        .out = output,
        .scanFromDaemon = {},
        .reloadDeviceSettings = {},
        .handleDeviceSettings = {},
    };

    for (const auto& tokens : {cli::Args{"advertise", "seconds=1e308"}, cli::Args{"scan", "seconds=1e308"},
                               cli::Args{"advertise", "seconds=nan"}, cli::Args{"scan", "seconds=inf"}}) {
        require(std::get<cli::Bytes>(dispatcher.handleServerControl(tokens, false, false, {}, false, 0, 0, {}, {}, {}))
                    .starts_with("error"),
                "invalid control duration accepted");
    }

    // Exercise the real outbound deferred-command branch without a daemon,
    // network peer, HID access, or the host clipboard.
    const auto clipboardPath = root / "advertised clipboard file.txt";
    {
        std::ofstream file(clipboardPath);
        file << "test file contents";
    }
    auto flowSockets = socketPair();
    bool outboundUnpair = false;
    cli::AsyncSessionWriter outboundTransport(flowSockets[0].get());
    cli::HidSwitchPolicy pendingHidPolicy;
    const std::uint32_t keyboardChannel = 0;
    const cli::Bytes keyboardTail;
    namespace session = logi::flow::session;
    namespace wire = logi::flow::lib;
    session::SessionConfig sessionConfig;
    sessionConfig.mode = session::SessionMode::SavedReconnect;
    sessionConfig.localHostName = localHostName;
    sessionConfig.identity = wire::legacyIdentitySnapshot();
    sessionConfig.bootstrapId = cli::Bytes(32, 'i');
    sessionConfig.bootstrapKey = cli::Bytes(32, 'k');
    sessionConfig.peer = peer;
    std::vector<cli::Bytes> sent;
    session::FlowSession protocol(sessionConfig, [&](const session::SessionAction& action) {
        if (const auto* frame = std::get_if<session::SendFrame>(&action))
            sent.push_back(frame->bytes);
        return true;
    });
    const auto started = protocol.start(session::SessionTime::now());
    require(started && started.value() && !sent.empty(), "control test session did not start");
    wire::Frame hello;
    cli::Bytes plaintext;
    require(wire::parseMarconiFrame(sent.front(), &hello) &&
                wire::decryptAesGcm(hello, sessionConfig.bootstrapKey, &plaintext),
            "cannot decode control test hello");
    const auto server =
        wire::makePeerServerHelloMaterial(wire::parsePlaintextFarsPacket(plaintext).body, peer.peerHostName);
    const auto received = protocol.receive(
        wire::makeServerHelloFrame(server.serverHelloBody, sessionConfig.bootstrapId, sessionConfig.bootstrapKey),
        session::SessionTime::now());
    require(received && received.value(), "control test session did not establish keys");
    const auto& sessionKey = protocol.sessionKey();
    cli::ControlInput controlInput;
    cli::SessionControlHandler handler{
        .controlFd = -1,
        .controlEnabled = flowServiceEnabled,
        .controlInput = controlInput,
        .dispatcher = dispatcher,
        .protocol = protocol,
        .transport = outboundTransport,
        .outbound = true,
        .unpairRequested = outboundUnpair,
        .switchPolicy = pendingHidPolicy,
        .peerState = peer,
        .localKeyboardChannel = keyboardChannel,
        .keyboardLinkTail = keyboardTail,
        .localHostName = localHostName,
        .clipboardState = clipboardState,
        .out = output,
    };
    auto fileControl = socketPair();
    require(handler.controlInput.addClient(std::move(fileControl[0])), "failed to add outbound control client");
    const std::string fileCommand =
        "clipboard format=file file-hex=" + logi::flow::lib::bytesToHex(clipboardPath.string());
    require(cli::writeAll(fileControl[1].get(), fileCommand), "failed to write outbound file control");
    handler.process();
    require(clipboardState.localFileDescriptors.empty(), "outbound partial command changed advertised files");
    require(cli::writeAll(fileControl[1].get(), "\n"), "failed to complete outbound file control");
    handler.process();
    const auto fileReply = readAvailable(fileControl[1].get());
    require(fileReply.starts_with("ok ") && clipboardState.localFormat == "file" &&
                clipboardState.localFileDescriptors.size() == 1 && !clipboardState.localFileClipboardId.empty(),
            "outbound file control was routed to text instead of file advertisement: " + fileReply);
    logi::flow::lib::ClipboardUpdatePayload fileAdvertisement;
    require(logi::flow::lib::parseClipboardUpdatePayload(
                clipboardPayload(readAvailable(flowSockets[1].get()), sessionKey, "ClipboardUpdatePacket"),
                &fileAdvertisement) &&
                fileAdvertisement.formats == std::vector<std::string>{"file"} &&
                fileAdvertisement.clipboardId == clipboardState.localFileClipboardId,
            "outbound file control advertised the wrong wire format or clipboard ID");

    auto textControl = socketPair();
    require(handler.controlInput.addClient(std::move(textControl[0])), "failed to add outbound text control client");
    const std::string largeText(10000, 'z');
    require(cli::writeAll(textControl[1].get(), "clipboard hex=" + logi::flow::lib::bytesToHex(largeText) + "\n"),
            "failed to write large outbound text control");
    handler.process();
    require(readAvailable(textControl[1].get()).starts_with("ok ") && clipboardState.localData == largeText &&
                clipboardState.localFileDescriptors.empty() && clipboardState.localFileClipboardId.empty(),
            "outbound control request larger than 4096 bytes was truncated");
    require(!readAvailable(flowSockets[1].get()).empty(), "outbound text control sent no Flow frame");

    bool removalSent = false;
    const auto response = dispatcher.handleServerControl({"unpair"}, true, true, peer.peerHostName, true,
                                                         peer.peerChannel, 3, {}, {}, [&](std::string* message) {
                                                             removalSent = true;
                                                             if (message)
                                                                 *message = "sent test removal frame";
                                                             return true;
                                                         });

    require(removalSent, "active unpair did not invoke the removal sender");
    require(std::get<cli::ControlAction>(response) == cli::ControlAction::Unpair,
            "active unpair did not request session teardown");
    require(!peer.valid, "unpair retained the active peer state");
    require(
        !connection.savedPeerPresenceEnabled && !connection.savedPeerReconnectEnabled && !connection.reconnectEnabled,
        "unpair left saved-peer discovery/reconnect enabled");
    require(advertising.untilMs == 0 && !advertising.pairAdvertise, "unpair left the advertisement window active");
    require(connection.advertisePeerAddress.empty() && connection.pendingOutboundPeer.empty() &&
                !connection.queuedSavedPeerOutbound,
            "unpair did not cancel queued outbound reconnect work");
    require(!std::filesystem::exists(stateFile) && !std::filesystem::exists(lastPeerFile),
            "unpair retained a persisted or forensic peer snapshot");
    require(std::filesystem::exists(removeGuardFile), "unpair did not leave a reconnect-suppression guard");
    require(advertising.removePendingGuardActive(daemonStart, removeGuardFile),
            "the remove guard was not recognized by inbound reconnect policy");
    const auto restartedAdvertising = cli::AdvertisingState::makeInitial(false, removeGuardFile);
    require(restartedAdvertising.removePendingGuardActive(cli::Clock::now(), removeGuardFile),
            "a persisted remove guard was not recognized after daemon restart");
    std::filesystem::remove_all(root);
}

}  // namespace

int main() {
    try {
        testFiniteNumericInput();
        testJsonEscaping();
        testOptionParsing();
        testSessionReadinessTransitions();
        testSetupDeviceSelectionAndIdentity();
        testSetupWorkflowWithoutHardware();
        testControlProtocolHelpers();
        testNonblockingControlInput();
        testDeferredControlAndScans();
        testClipboardAdvertisementCommitAndRequests();
        testControlUnpairCancelsReconnectAndRemovesPeerSnapshots();
    } catch (const std::exception& exception) {
        std::cerr << "CLI behavior test failed: " << exception.what() << "\n";
        return 1;
    }
    return 0;
}
