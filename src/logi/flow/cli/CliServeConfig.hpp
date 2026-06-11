
//
// CliServeConfig — parse and validate the `logi-flow-cli serve-peer` argv.
//
// `commandServePeer` historically did all its option parsing inline at the
// top of the function, then carried ~30 local variables through the giant
// session state machine.  That kept the parsing logic tightly coupled to
// the runtime, and made the parsing block (about 100 lines) hard to read.
//
// This header moves the parsing into a small POD-like result type.  The
// session state machine in FlowCli.cpp still owns the variables, but it
// constructs them from this struct, so:
//   * the parse/validate step is a single, testable function
//   * the session-machine body starts at "we have a config" rather than
//     "we have a list of strings"
//   * the help/exit codes are still produced in the same place so the
//     behaviour is identical from the user's perspective
//
// The struct holds plain values — no file descriptors, no threads, no
// callbacks.  Anything that needs a real handle (server socket, peer
// state file) stays in the caller.

#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <cstdint>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

// Port the Flow TCP tunnel listens on (also used by outbound handshakes
// and pair-handshake UDP probes).  Kept here so the config parser and
// banner renderer can both reference it without pulling in a header
// that defines a private anonymous-namespace constant.
inline constexpr std::uint16_t kFlowTunnelPort = 59869;

// UDP port Flow peers broadcast discovery + ping packets on.  The
// session runtime binds the same port to listen for replies.
inline constexpr std::uint16_t kFlowDiscoveryPort = 59870;

// UDP port that the official Logitech client uses for *directed*
// (peer-to-peer, not broadcast) discovery probes.  Equivalent to
// kFlowDiscoveryPort but never bound by the bootstrap broadcast
// socket; we bind it separately so we can answer pings on the port
// Windows actually sends to.
inline constexpr std::uint16_t kFlowPeerDiscoveryPort = 59871;

/// All the user-tunable knobs that the serve-peer / daemon command
/// accepts.  Populate with `parseServeConfig()`.
struct ServeConfig {
    // Network binding
    std::string bindAddress = "0.0.0.0";
    std::string peerAddress;       // empty => any discovered peer
    std::string broadcastAddress;  // defaults from bindAddress
    int timeoutMs = 120000;
    bool runForever = false;

    // State files
    std::string stateFile;        // defaults via defaultPeerStateFilePath()
    std::string removeGuardFile;  // = stateFile + ".remove-pending"
    std::string lastPeerFile;     // = stateFile + ".last"

    // Saved daemon config and resolved devices.
    DaemonSettings daemonSettings;

    // Flow device (explicit or loaded from daemon settings)
    std::string flowDevicePath;
    std::string flowDeviceUniq;

    // Optional keyboard device used to enable keyboard-link metadata.
    std::string keyboardDevicePath;

    // Peers / persistence
    PersistedPeerState peerState;  // loaded from stateFile at construction
    bool manualAdvertise = false;
    bool noReconnect = false;
    bool reconnectEnabled = false;           // derived: !manualAdvertise && !noReconnect && peerState.valid
    bool savedPeerPresenceEnabled = false;   // derived
    bool savedPeerReconnectEnabled = false;  // derived

    // Local identity
    std::string localHostName;  // --local-hostname, peerState fallback, system fallback
    int localChannel = 0;       // 0..255, always explicit or HID-inferred before startup

    // Control socket
    int controlPort = 0;  // 0 => control socket disabled
    std::string controlBindAddress = "127.0.0.1";

    // Bootstrap key material — held so the session machine can derive
    // session keys at runtime without re-parsing the protocol header.
    std::string bootstrapKeyHex;
    std::string bootstrapKeyIdHex;
};

/// Parse the serve-peer argv.  On success, returns a populated config
/// and leaves both streams untouched.  On failure, returns std::nullopt
/// after writing a one-line user-facing error to `err`; the exit code is
/// already 2 in that case (validation errors are usage errors).
///
/// `out` is used for the positive diagnostic when the channel is resolved
/// from the Flow device, so the user sees the same banner whether the parse
/// lives in this file or inline in commandServePeer.
///
/// Recognised options: --help/-h (early-exit handled by the caller),
/// --bind, --peer, --broadcast, --timeout-ms, --forever, --state-file,
/// --flow-device, --local-hostname, --flow-channel N,
/// --control-port, --control-bind, --manual-advertise, --no-reconnect.
/// Omitting --flow-channel means "read it from --flow-device".
/// Anything else is left for the runtime.
[[nodiscard]] std::optional<ServeConfig> parseServeConfig(const Args& args, std::ostream& out, std::ostream& err);

/// Render a one-line status banner for the serve-peer startup line,
/// matching the original format used by the daemon (so the log output
/// stays byte-identical to the pre-extraction version).
std::string formatServeConfigBanner(const ServeConfig& cfg);

}  // namespace logi::flow::cli
