# thekogans Migration

This project now uses upstream `thekogans` components in the production
Linux runtime where that gives us wire-format parity without handing over
the Logitech-specific Flow behavior.

## Source Location

Upstream sources are tracked as git submodules under:

- [Linux/third_party/thekogans/util](/mnt/Data/Projects/LogiOptionsLinux/Linux/third_party/thekogans/util)
- [Linux/third_party/thekogans/stream](/mnt/Data/Projects/LogiOptionsLinux/Linux/third_party/thekogans/stream)
- [Linux/third_party/thekogans/crypto](/mnt/Data/Projects/LogiOptionsLinux/Linux/third_party/thekogans/crypto)
- [Linux/third_party/thekogans/packet](/mnt/Data/Projects/LogiOptionsLinux/Linux/third_party/thekogans/packet)

These are upstream submodules from `https://github.com/thekogans`, attached to
the `Linux/` git repository.

## License

The upstream `thekogans` libraries are GPLv3-licensed. The Linux runtime has
explicitly accepted that migration direction.

Relevant license files:

- [crypto/LICENSE](/mnt/Data/Projects/LogiOptionsLinux/Linux/third_party/thekogans/crypto/LICENSE)
- [packet/LICENSE](/mnt/Data/Projects/LogiOptionsLinux/Linux/third_party/thekogans/packet/LICENSE)
- [util/LICENSE](/mnt/Data/Projects/LogiOptionsLinux/Linux/third_party/thekogans/util/LICENSE)

## Current Runtime Usage

The production runtime now uses `thekogans` directly for:

- `thekogans/crypto`
  - AES-256-GCM encrypt/decrypt
  - X25519 ECDH
  - `FromSecretAndSalt`
  - frame/key-id related crypto plumbing

- `thekogans/util`
  - network-endian buffers
  - serializers
  - random source

- `thekogans/packet` headers
  - `PlaintextHeader`
  - `Session::Header`

Primary integration points:

- [Linux/src/logi/flow/lib/MarconiCrypto.cpp](/mnt/Data/Projects/LogiOptionsLinux/Linux/src/logi/flow/lib/MarconiCrypto.cpp)
- [Linux/src/logi/flow/lib/FlowProtocol.cpp](/mnt/Data/Projects/LogiOptionsLinux/Linux/src/logi/flow/lib/FlowProtocol.cpp)
- [Linux/src/logi/flow/lib/FlowProtocolDeviceData.cpp](/mnt/Data/Projects/LogiOptionsLinux/Linux/src/logi/flow/lib/FlowProtocolDeviceData.cpp)
- [Linux/src/logi/flow/lib/FlowProtocolClipboard.cpp](/mnt/Data/Projects/LogiOptionsLinux/Linux/src/logi/flow/lib/FlowProtocolClipboard.cpp)

## Still Project-Local

The following are intentionally still local to this project:

- Logitech-specific `SettingsPacket` row layout and reply planning
- Logitech Flow choreography and session sequencing
- discovery/advertise policy
- peer persistence / reconnect policy
- HID++ / hidraw device control
- `/dev/input` edge detection
- Qt / desktop integration

This is the right boundary today. `thekogans` gives us the generic crypto,
buffer, and packet-structure pieces; the Flow state semantics still belong to
the project.

## Remaining Migration Surface

What is still custom inside `src/logi/flow/lib`:

1. `SettingsPacket` parsing and synthesis in
   [FlowProtocol.cpp](/mnt/Data/Projects/LogiOptionsLinux/Linux/src/logi/flow/lib/FlowProtocol.cpp)
2. a few local big-endian helpers still used by the settings path
3. selected handshake object parsing in
   [FlowProtocolHandshake.cpp](/mnt/Data/Projects/LogiOptionsLinux/Linux/src/logi/flow/lib/FlowProtocolHandshake.cpp)

`thekogans_packet` is not fully driving the runtime yet. We use its wire
headers/struct sizes, but not its full packet/session implementation.

## Recommended Next Steps

1. Keep the current protocol behavior stable.
2. Continue pruning dead local helpers as serializer coverage expands.
3. Add more fixture coverage for real captured Flow sessions.
