# LogiOptionsLinux — C++ + Qt Logitech Device Manager for Linux

A Linux-native replacement for Logi Options+ Flow feature.

## Goals

1. Integration with the official Logi Options+.
2. Support for host switch when reaching the end of the monitor edges.
3. Support for keyboard link for Logitech Mx Keys.
4. Support for clipboard transfer.

## Architecture

```
┌─────────────────────────────────────┐
│           Qt5 UI Layer               │
│  (MainWindow, TrayIcon, Settings)    │
└──────────────┬──────────────────────┘
               │ D-Bus / local IPC
┌──────────────▼──────────────────────┐
│          Core Daemon                 │
│  ┌──────────┐ ┌────────┐ ┌────────┐  │
│  │ HID++    │ │ Flow   │ │ Update │  │
│  │ Protocol │ │ Engine │ │ Check  │  │
│  └──────────┘ └────────┘ └────────┘  │
│  ┌──────────┐                        │
│  │ Device   │                        │
│  │ Manager  │                        │
│  └──────────┘                        │
└─────────────────────────────────────┘
        │               │
   USB/BT/HID++     LAN Flow transport
   (via hidraw)     (Marconi packets)
```

## Tech Stack

- **Language:** C++20
- **UI:** Qt5 (Widgets + QSystemTrayIcon)
- **Protobuf:** Protocol Buffers (from reverse-engineered .proto files)
- **HID++:** Via Linux hidraw (leveraging Solaar's protocol knowledge)
- **Build:** CMake
- **Crypto:** current runtime uses OpenSSL libcrypto; upstream `thekogans`
  sources are tracked as `Linux/third_party/thekogans/*` submodules for the
  GPLv3 migration path

## Project Structure

```
Linux/
├── src/
│   └── logi/flow/     — Flow lib, CLI daemon/runtime, and Qt UI
├── docs/              — See ../ReverseEngineering/docs/ for all RE docs
│   ├── (moved to ../ReverseEngineering/docs/)
│   └── (moved to ../ReverseEngineering/docs/)
├── proto/             — Reconstructed .proto files (72 files, 1162 messages)
│   ├── logi/protocol/      — 63 protocol protos
│   └── logi/common_protocol/ — 9 common protos
└── tools/             — RE utilities, protos.bin (FileDescriptorSet)
```

## Flow CLI

The first Flow implementation target is a standalone CLI so protocol work is testable before it touches the GUI/daemon.

Build:

```bash
cmake -S . -B build
cmake --build cmake -j2
```

Useful commands:

```bash
# Actively scan for Flow peers via UDP 59870
logi-flow-cli scan --timeout-ms 3000

# Scan and emit machine-readable peer candidates
logi-flow-cli scan --json

# Pair handshake: TCP 59869, bootstrap ClientHello, ServerHello parse,
# session key derivation, then bootstrap PromoteConnection.
logi-flow-cli pair --host 192.168.7.56

# Derive a Flow session AES key from captured FromSecretAndSalt inputs
logi-flow-cli derive --secret HEX --salt HEX

# Decrypt Marconi frames from a classic pcap using one or more AES keys
logi-flow-cli decrypt-pcap --pcap flow.pcap --key BOOTSTRAP_HEX --key SESSION_HEX --out-dir decrypted

# Build an encrypted Marconi frame from plaintext bytes
logi-flow-cli encrypt-frame --key-id KEYID_HEX --key AES_KEY_HEX --plaintext-hex HEX --random-nonce
```

Current verified behavior:

- `scan` broadcasts an encrypted `InitiateDiscoveryPacket` and decrypts bootstrap `BeaconPacket` replies.
- `pair` sends bootstrap `ClientHelloPacket`, parses bootstrap `ServerHelloPacket`, derives the X25519/thekogans session AES key, and sends bootstrap `PromoteConnectionPacket`.
- One live run against `192.168.7.56` reached `ServerHelloPacket` and derived a session key; a later run could not reconnect because the peer disappeared from scan / stopped answering TCP.
- Fixture `captures/windows-192.168.7.172-v31/flow_v31.pcap` decrypts 93/93 frames with the bootstrap key plus the v31 session key.

Migration note:

- Upstream `thekogans` sources used by Logi Options are tracked in the
  `Linux/third_party/thekogans/` submodules.
- See [docs/THEKOGANS_MIGRATION.md](/mnt/Data/Projects/LogiOptionsLinux/Linux/docs/THEKOGANS_MIGRATION.md).

## Status

- [x] Windows binary analysis
- [x] Protocol namespace mapping (70+ .proto files identified)
- [x] Flow protocol structure identified
- [x] Cloud endpoints discovered
- [x] Protobuf descriptors extracted from agent binary (72 files)
- [x] .proto files reconstructed (1,162 messages, 259 enums)
- [ ] Implement HID++ protocol layer
- [x] Implement initial Flow CLI crypto/KDF/decrypt tooling
- [ ] Implement Flow engine
- [ ] Build Qt5 UI

## References

- [Solaar](https://github.com/pwr-Solaar/Solaar) — existing HID++ implementation
- [Reverse Engineering Notes](../ReverseEngineering/GUIDE.md)
- [Proto Extraction Notes](../ReverseEngineering/docs/proto-extraction.md)
