# LogiOptionsLinux — C++ + Qt Logitech Device Manager for Linux

A Linux-native replacement for Logi Options+ with deeper ecosystem integration than Solaar.

## Goals
1. Device discovery and management (USB Unifying/Bolt + Bluetooth)
2. Logitech account login (SSO via id.logi.com)
3. Cloud settings sync
4. Flow: automatic cursor/clipboard switching at screen edges
5. Qt5 GUI + system tray

## Architecture

```
┌─────────────────────────────────────┐
│           Qt5 UI Layer               │
│  (MainWindow, TrayIcon, Settings)    │
└──────────────┬──────────────────────┘
               │ D-Bus / local IPC
┌──────────────▼──────────────────────┐
│          Core Daemon                 │
│  ┌──────────┐ ┌────────┐ ┌────────┐ │
│  │ HID++    │ │ Flow   │ │ Auth   │ │
│  │ Protocol │ │ Engine │ │ SSO   │ │
│  └──────────┘ └────────┘ └────────┘ │
│  ┌──────────┐ ┌────────┐ ┌────────┐ │
│  │ Device   │ │ Cloud  │ │ Update │ │
│  │ Manager  │ │ Sync   │ │ Check  │ │
│  └──────────┘ └────────┘ └────────┘ │
└─────────────────────────────────────┘
        │               │
   USB/BT/HID++     HTTPS to Logitech
   (via hidraw)     (flow, accounts, backup)
```

## Tech Stack
- **Language:** C++17
- **UI:** Qt5 (Widgets + QSystemTrayIcon)
- **Protobuf:** Protocol Buffers (from reverse-engineered .proto files)
- **HID++:** Via Linux hidraw (leveraging Solaar's protocol knowledge)
- **Bluetooth:** BlueZ D-Bus API
- **HTTP:** Qt Network (for cloud APIs)
- **Build:** CMake
- **Crypto:** OpenSSL libcrypto for Flow AES-GCM/KDF CLI work

## Project Structure
```
Linux/
├── src/
│   ├── daemon/        — Core daemon (device mgmt, HID++ engine)
│   ├── ui/            — Qt5 GUI
│   ├── protocols/     — Protobuf definitions + HID++ protocol
│   ├── flow/          — Flow edge detection + host switching
│   └── auth/          — Logitech SSO (PKCE OAuth2)
├── docs/              — Reverse engineering notes
│   ├── REVERSE_ENGINEERING.md — Full RE findings
│   └── PROTO_EXTRACTION.md   — Proto extraction methodology
├── proto/             — Reconstructed .proto files (72 files, 1162 messages)
│   ├── logi/protocol/      — 63 protocol protos
│   └── logi/common_protocol/ — 9 common protos
└── tools/             — RE utilities, protos.bin (FileDescriptorSet)
```

## Flow CLI

The first Flow implementation target is a standalone CLI so protocol work is testable before it touches the GUI/daemon.

Build:

```bash
cmake -S Linux -B Linux/build-openclaw
cmake --build Linux/build-openclaw -j2
```

Useful commands:

```bash
# Actively scan for Flow peers via UDP 59870
Linux/build-openclaw/logi-flow-cli scan --timeout-ms 3000

# Scan and emit machine-readable peer candidates
Linux/build-openclaw/logi-flow-cli scan --json

# Pair handshake: TCP 59869, bootstrap ClientHello, ServerHello parse,
# session key derivation, then bootstrap PromoteConnection.
Linux/build-openclaw/logi-flow-cli pair --host 192.168.7.56

# Derive a Flow session AES key from captured FromSecretAndSalt inputs
Linux/build-openclaw/logi-flow-cli derive --secret HEX --salt HEX

# Decrypt Marconi frames from a classic pcap using one or more AES keys
Linux/build-openclaw/logi-flow-cli decrypt-pcap --pcap flow.pcap --key BOOTSTRAP_HEX --key SESSION_HEX --out-dir decrypted

# Build an encrypted Marconi frame from plaintext bytes
Linux/build-openclaw/logi-flow-cli encrypt-frame --key-id KEYID_HEX --key AES_KEY_HEX --plaintext-hex HEX --random-nonce
```

Current verified behavior:
- `scan` broadcasts an encrypted `InitiateDiscoveryPacket` and decrypts bootstrap `BeaconPacket` replies.
- `pair` sends bootstrap `ClientHelloPacket`, parses bootstrap `ServerHelloPacket`, derives the X25519/thekogans session AES key, and sends bootstrap `PromoteConnectionPacket`.
- One live run against `192.168.7.56` reached `ServerHelloPacket` and derived a session key; a later run could not reconnect because the peer disappeared from scan / stopped answering TCP.
- Fixture `captures/windows-192.168.7.172-v31/flow_v31.pcap` decrypts 93/93 frames with the bootstrap key plus the v31 session key.

## Status
- [x] Windows binary analysis
- [x] Protocol namespace mapping (70+ .proto files identified)
- [x] Flow protocol structure identified
- [x] Account/SSO flow mapped (PKCE OAuth2)
- [x] Cloud endpoints discovered
- [x] Protobuf descriptors extracted from agent binary (72 files)
- [x] .proto files reconstructed (1,162 messages, 259 enums)
- [ ] Implement HID++ protocol layer
- [x] Implement initial Flow CLI crypto/KDF/decrypt tooling
- [ ] Implement Flow engine
- [ ] Implement Account SSO
- [ ] Build Qt5 UI

## References
- [Solaar](https://github.com/pwr-Solaar/Solaar) — existing HID++ implementation
- [Reverse Engineering Notes](docs/REVERSE_ENGINEERING.md)
- [Proto Extraction Notes](docs/PROTO_EXTRACTION.md)