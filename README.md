# LogiOptionsLinux

Linux implementation work for Logitech Flow interoperability: protocol library, CLI daemon/runtime, and Qt UI.

This repository is implementation-focused. Reverse-engineering methodology and protocol documentation live in [../ReverseEngineering](../ReverseEngineering/).

## Status Checklist

### Flow protocol support

- [x] UDP discovery (`InitiateDiscoveryPacket`, `BeaconPacket`, `PingPacket`)
- [x] TCP handshake (`ClientHelloPacket`, `ServerHelloPacket`, `PromoteConnectionPacket`)
- [x] Session key derivation (X25519 + Logitech/thekogans KDF)
- [x] `SettingsPacket` parsing/building
- [x] `GlobalData(SetOwnerPacket)` ownership flow
- [x] Heartbeat echo behavior
- [x] Host switching (`InitiateFlowPacket`, `SetCurrentHostPacket`)
- [x] Keyboard-link support
- [x] Saved-peer reconnect flow
- [x] Plain-text clipboard transfer
- [ ] Rich clipboard formats (images / HTML / RTF / platform-specific formats)
- [ ] File clipboard packets
- [ ] Full `ErrorPacket` handling

### Linux implementation

- [x] Flow protocol library in `src/logi/flow/lib`
- [x] CLI daemon/runtime in `src/logi/flow/cli`
- [x] Qt UI in `src/logi/flow/ui`
- [x] Device add/remove configuration for mouse and keyboard
- [x] Local control socket API between UI and daemon
- [x] Manual clipboard send/pull CLI commands
- [x] Extracted-packet protocol test coverage
- [ ] Packaging / install flow
- [ ] Broader device-management features beyond Flow

## Repository Layout

```text
Linux/
├── CMakeLists.txt
├── README.md
├── docs/
│   ├── README.md
│   └── THEKOGANS_MIGRATION.md
├── proto/                 # reconstructed Logi Options+ protobufs
├── src/
│   ├── core/
│   └── logi/flow/
│       ├── lib/           # protocol, crypto, packet parsing/building
│       ├── cli/           # daemon, control API, HID switching, config
│       └── ui/            # Qt UI
├── tests/
└── third_party/
    └── thekogans/
```

## Build

```bash
cmake -S . -B cmake
cmake --build cmake
```

Artifacts are written to `Linux/build/`.

## Main Binaries

- `build/logi-flow-cli` - CLI, daemon, pairing/control entry point
- `build/logi-flow-ui` - Qt UI
- `build/flow-protocol-tests` - protocol regression tests

## Supported Today

- pairing with Logi Options+ peers
- saved-peer reconnect
- host switching
- keyboard-link propagation
- plain-text clipboard transfer
- CLI-driven daemon control and manual clipboard send/pull

## Known Limits

- clipboard support is currently plain text only
- image / rich clipboard formats are not implemented yet
- file clipboard packets are not implemented yet
- no packaging or install flow yet
- device-role inference depends on the current HID detection heuristics

## Common Commands

```bash
# Start the daemon
./build/logi-flow-cli daemon

# Show configured devices
./build/logi-flow-cli device show

# Add devices (role is inferred from the HID device)
./build/logi-flow-cli device add --path /dev/hidraw10
./build/logi-flow-cli device add --path /dev/hidraw11

# Trigger pairing through the daemon control socket
./build/logi-flow-cli pair --peer 192.168.7.56

# Inspect daemon status
./build/logi-flow-cli control status

# Manually send clipboard text through an active Flow session
./build/logi-flow-cli clipboard "hello from linux"
printf 'hello from pipe' | ./build/logi-flow-cli clipboard

# Run tests
ctest --test-dir cmake --output-on-failure
```

## Architecture

```text
Qt UI  <---- local control TCP ---->  CLI daemon/runtime
                                         |
                                         +-- Flow protocol library
                                         +-- HID++ host switching
                                         +-- persisted peer/device settings
                                         +-- UDP/TCP Flow transport
```

The daemon owns Flow transport, pairing, reconnect, and device switching. The UI talks to it through the local control socket. Clipboard ownership stays in the UI; the daemon transports clipboard packets and caches pending data for the UI to apply.

## Control Protocol

The daemon exposes a local TCP control socket, `127.0.0.1:59900` by default.

- command verbs: `status`, `advertise`, `scan`, `switch`, `clipboard`, `unpair`, `disable`, `enable`, `reload-devices`
- clipboard-specific flow:
  - `clipboard <text>` or `clipboard --hex ...` sends local clipboard data through the active Flow session
  - `clipboard --pull` fetches pending remote clipboard data cached by the daemon
- status output includes session state and clipboard metadata (`clipboardPending`, `clipboardSeq`, `clipboardFormat`)

See [docs/control-protocol.md](docs/control-protocol.md) for the current control API.

## Release Checklist

- [ ] `cmake --build cmake`
- [ ] `ctest --test-dir cmake --output-on-failure`
- [ ] verify README command examples against the current CLI
- [ ] verify `third_party/thekogans` submodules are initialized
- [ ] confirm no private captures / dumps / machine-specific files are included
- [ ] confirm docs still match the current daemon/UI behavior

## Notes

- The current runtime uses OpenSSL `libcrypto`.
- Upstream `thekogans` sources used by Logi Options+ are tracked in `third_party/thekogans/` and documented in [docs/THEKOGANS_MIGRATION.md](docs/THEKOGANS_MIGRATION.md).
- Reverse-engineering references are intentionally kept outside this README; see [../ReverseEngineering/README.md](../ReverseEngineering/README.md).
