# LogiFlow C++20 library

Experimental Linux-first C++20 library for connecting applications to **Logi Options+** over
Logitech Flow (tested with **GCC 15** and **Clang 21**). Dependencies are OpenSSL (`libcrypto`),
`zlib`, and pthreads—no Qt, X11, or Wayland libraries are required.

| Target | Provides |
| --- | --- |
| `LogiFlow::Protocol` | Packet codecs, framing, OpenSSL cryptography, and per-instance identities. |
| `LogiFlow::Session` | Connection lifecycle, settings, ownership, host handoff, and clipboard state (includes `Protocol`). |

Your application owns networking, when to discover or reconnect, persistence, HID switching, and
OS clipboard access. The library provides discovery packet sequences, group Settings operations,
pairing admission helpers, and handoff routing state. The host still owns the event loop,
connection scheduling, and commits to durable storage.
See [`examples/SessionPeer.cpp`](../examples/SessionPeer.cpp) for an in-memory example with two
saved peers, targeted handoff and clipboard traffic, reconnect, and selective removal. The
installed-consumer test builds and runs it against the relocated library without CLI code.

## Build and install

```sh
cmake -S . -B cmake-library -G Ninja \
  -DLOGI_FLOW_BUILD_CLI=OFF -DLOGI_FLOW_BUILD_UI=OFF \
  -DBUILD_TESTING=OFF -DLOGI_FLOW_INSTALL=ON \
  -DLOGI_BIN_DIR="$PWD/cmake-library/artifacts"
cmake --build cmake-library -j2
cmake --install cmake-library --prefix /your/prefix
```

### Consume via `find_package`

```cmake
cmake_minimum_required(VERSION 3.16)
project(MyFlowApp LANGUAGES CXX)

find_package(LogiFlow 1.0.0 EXACT CONFIG REQUIRED)
add_executable(my-flow-app main.cpp)
target_link_libraries(my-flow-app PRIVATE LogiFlow::Session)
```

Configure with `-DCMAKE_PREFIX_PATH=/your/prefix`. Do not link private `LogiFlow::detail_*`
targets.

### Embed via `add_subdirectory`

```cmake
add_subdirectory(path/to/LogiFlowLinux flow-build)
target_link_libraries(my-flow-app PRIVATE LogiFlow::Session)
```

### CMake options

| Option | Default | Purpose |
| --- | --- | --- |
| `LOGI_FLOW_BUILD_CLI` / `LOGI_FLOW_BUILD_UI` | `ON` standalone, `OFF` embedded | Build CLI/daemon and Qt 6 UI. |
| `LOGI_FLOW_UI_PORTAL` | `ON` | Wayland InputCapture & Clipboard portal support (UI, needs `Qt6DBus`). |
| `BUILD_TESTING` | `ON` standalone | Build CTest targets. |
| `LOGI_FLOW_INSTALL` | `OFF` | Enable `cmake --install` package rules. |
| `LOGI_BIN_DIR` | `build/` standalone | Output directory for binaries and archives. |
| `LOGI_FLOW_POSITION_INDEPENDENT_CODE` | `ON` | Build PIC archives for shared-library embedding. |
| `LOGI_FLOW_LOG_LEVEL` | `info` | Compile-time default log level (`trace`..`off`). |
| `LOGI_FLOW_SANITIZERS` | *(empty)* | Semicolon-separated sanitizers (e.g. `address;undefined`). |

Review [third-party notices](third-party-notices.md) before redistributing binaries.

## Protocol API

Include `logi/flow/lib/protocol/ProtocolContext.hpp` and create a `ProtocolContext` with a
`ProtocolIdentity` (8-byte mouse identity + optional 8-byte keyboard identity). Operations return
`core::Result<T>` (`Bytes` owns data; `ByteView` borrows it). Use `unsetSettingsKeyboardChannel()`
for unmapped keyboards (channel `0` is valid).

Domain headers under `logi/flow/lib/protocol/`:
- `Channels.hpp` — typed Flow/keyboard channels, slots, and Settings-row conversions.
- `Settings.hpp` — native Settings tables, reply planning, and serialization.
- `Discovery.hpp` — LAN discovery parsing and ordered presence/reply plans. Use
  `discoveryPresencePlan()` or `discoveryReplyPlan()` to choose the packet kinds, destinations,
  flags, and padding; encode each with `ProtocolContext::discoveryFrame()` and send it via UDP.
- `DevicePackets.hpp` — `DeviceConnect` metadata and packet profiles.
- `ProtocolIdentity.hpp` & `Packets.hpp` — identities and FARS packet envelopes.

## Session API

Include `logi/flow/lib/session/FlowSession.hpp` and create one `FlowSession` per TCP connection:

```cpp
using namespace logi::flow::session;

FlowSession session(config, [&](const SessionAction& action) {
    return handleAction(action);
});

if (auto res = session.begin(SessionTime::now()); !res || *res == SessionProgress::Closed)
    return;
auto rx = session.processInput(tcpBytes, SessionTime::now());
auto tick = session.advance(SessionTime::now(), TickMode::TransportIdle);
```

| Method | Role |
| --- | --- |
| `begin()` / `processInput()` | Start once, then feed raw TCP bytes (fragmentation handled internally). |
| `advance()` / `nextDeadline()` | Drive timers; pass `TickMode::TransportBusy` while the write queue is busy. |
| `submitSwitch()` | Queue a host switch (`Deferred`, `FramesAccepted`, or `TransportRejected`). |
| `observeMouse()` | Report local HID mouse host index (a switch ACK alone does not prove ownership). |
| `updatePeerSettings()` / `refreshSettings()` | Toggle peer enablement or republish Settings. |
| `horizontalPeerOnRight()` / `setHorizontalPeerOnRight()` | Query or update peer edge placement. |
| `removePeer()` / `close()` | Request native removal (when ready) or tear down the session. |
| `snapshot()` | Inspect connection, pairing, and `SessionReadiness`. |

Serialize all calls on a `FlowSession`; callbacks must not re-enter, move, or destroy it. Create a
new `FlowSession` to reconnect. Never log `sessionKey()` or `sessionKeyId()`.

### Action sink contracts

| Action | Host responsibility |
| --- | --- |
| `SendFrame` | Return `true` only after atomic acceptance into an ordered TCP send queue. |
| `PersistPeer` | Return `true` only after durable save succeeds (readiness depends on it). |
| `CheckSettingsTopology` | When `coordinatedPeers` is enabled, return `false` to reject a conflicting layout. |
| `LocalSettingsUpdated` | Persist the device Settings snapshot independently of peer records. |
| `SwitchDevice` / `CancelDeviceSwitches` | Run HID host switching off the TCP read loop and cancel pending work on teardown. |
| `ClipboardPacket` | Route to `ClipboardSession` (below). |

Only `SendFrame`, `PersistPeer`, and `CheckSettingsTopology` use the sink's boolean return value.

### Coordinating multiple sessions

Include `logi/flow/lib/session/GroupSettings.hpp` for operations shared by a group of sessions:

- `placeHorizontalGroupPeer()` reorders the complete Settings rows while preserving channel and
  keyboard mappings. Select a current snapshot, assign a new revision, and encode the result with
  `ProtocolContext::settingsTableBody()`.
- `broadcastGroupSettings()` queues the same Settings body on each selected session. The host checks
  transport readiness first. A failed broadcast reports how many recipients were queued; queued
  packets cannot be rolled back, and queue acceptance is not remote confirmation.
- `groupRemovalPeerIds()` resolves an incoming removal against saved peer IDs using channel and
  hostname. For native removal, build the broadcast and local Settings bodies with
  `ProtocolContext::hostRemovalBodies()`. `GroupRemoval` stages the local update, merges overlapping
  removals, and prepares the registry and Settings snapshot after the grace period. The host drains
  the affected transports and persists the resulting registry and Settings.
- `PeerGroupState`, `removeSavedGroupPeers()`, and `clearRemovedGroupRows()` maintain the in-memory
  registry and Settings rows before the host commits them. `reconcileGroupSettings()` classifies
  incoming tables as accepted, stale, or conflicting.

Keep one `GroupCoordinator` (from `logi/flow/lib/session/GroupCoordinator.hpp`) for the peer group.
It tracks pairing authorization, discovery admission, presence timing, and the active handoff
across your `FlowSession` instances. Apply endpoint and removal policy before admitting or dialing
a candidate; discovery alone does not confirm pairing. Use `disconnectedAction()` to decide when
to wait, dial, or discard an expired candidate. Handoffs are pinned to a peer, connection generation,
and request ID so stale acknowledgements cannot finish a different handoff.

The daemon remains the reference for orchestrating these operations with discovery, pairing,
reconnect, and handoff routing.

### Clipboard integration

Include `logi/flow/lib/session/ClipboardSession.hpp` and wire `ClipboardState` + `ClipboardServices`:

1. Forward `ClipboardPacket` actions to `handleClipboardPacket()`.
2. Poll `serviceClipboardSession()` for timeouts and retries.
3. Call `resetClipboardSession()` and invalidate pending background reads on close.
