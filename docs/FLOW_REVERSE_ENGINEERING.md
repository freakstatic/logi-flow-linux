# Logi Flow reverse-engineering notes

## Current conclusion

Logi Flow has two layers:

1. **LAN peer transport: `logitech::marconi`**
   - This is the network layer used to discover and connect host computers.
   - It uses UDP broadcast discovery and TCP tunnels.
   - It carries Flow packets such as edge handoff, keyboard forwarding, heartbeat, and clipboard/file transfer.

2. **Local device switching: HID++**
   - The actual mouse/keyboard channel switch is done locally through HID++.
   - Relevant HID++ features observed in the Windows agent:
     - `0x1814` — `Feature1814ChangeHost`
       - `GetHostInfo`
       - `SetCurrentHost`
       - `GetCookies`
       - Event: `ChangeHostRequestedEvent: from: %u to: %u`
     - `0x1815` — host metadata / host names. If missing, Options+ falls back to one host.

So Flow is **not account/auth driven**. Auth can be removed from the Linux port. The minimum viable Flow port needs Marconi LAN transport + HID++ channel switching.

## 2026-05-18 online-state fix: `.241` ↔ `.27`

Final working state: Linux `desktop-pc` (`192.168.7.241`, channel 1) is online with Windows `dinm1H85271XBC` (`192.168.7.27`, channel 2) over TCP `59869`.

What mattered:

- Discovery: when `.27` broadcasts search on UDP `59870`, Linux must reply like Windows: broadcast Beacon on `59870` and unicast Ping to `.27:59870`. Directed `59871` discovery gets directed Beacon/Ping on `59871`.
- Outbound TCP: `.27` did not initiate TCP back to Linux after discovery. Linux must make one guarded outbound TCP connection to saved peer `.27:59869` after seeing saved-peer discovery.
- Settings: do not send Settings x4. The old burst crashed Logi Options on `.27`.
- Settings shape: use compact state blob `0100010100000006b35b42c4573600000000ffffffff0101`; rows are `channel(u32) + position(u32) + host(len-prefixed) + enabled(u8)`. For `.27`, its own row position is `00000002`, not `ffffffff`.
- Heartbeat: do not send proactive outbound HeartbeatPacket from Linux in the Linux-initiated session. Windows sent TCP FIN immediately after Linux sent its first proactive heartbeat. Keeping Linux passive and only echoing peer heartbeats keeps the session online.
- HID switching: do not block the TCP/heartbeat loop while handling peer `SetCurrentHostPacket`. Long-run capture showed Windows FIN after Linux delayed a peer heartbeat echo by ~10s while synchronous HID++ ChangeHost probing was running. Queue HID ChangeHost asynchronously and keep echoing peer heartbeats on time.
- HID switching must be split per device. Even async grouped switching can delay the mouse behind an unavailable keyboard; the daemon now starts independent per-HID-path workers with short probes.

Known-good artifacts:

- Crash after malformed/duplicate Settings: `artifacts/logitech-flow/flow_guarded_advertise_20260518130233.*`
- FIN after proactive heartbeat: `artifacts/logitech-flow/flow_guarded_live_trigger_20260518134905.*`
- Working online session without proactive heartbeat: `artifacts/logitech-flow/flow_nohb_20260518135207.*`
- Disconnect after synchronous HID switch blocked heartbeat echo: `artifacts/logitech-flow/flow_long_20260518140907.*`

## Evidence from `logioptionsplus_agent.exe`

Paths/strings recovered from the binary:

- `C:\builds\kiros\kiros\logi\provider\flow\lib\flow\src\Device.cpp`
- `C:\builds\kiros\kiros\logi\marconi\lib\marconi\src\BroadcastDiscovery.cpp`
- `C:\builds\kiros\kiros\logi\marconi\lib\marconi\src\DiscoveryMgr.cpp`
- `C:\builds\kiros\kiros\logi\marconi\lib\marconi\src\Tunnel.cpp`
- `C:\builds\kiros\kiros\logi\provider\devices\src\devio\features\feature_1814_change_host.cpp`

Important feature flags:

- `marconi_broadcast_discovery_enabled`
- `marconi_nodestore_discovery_enabled`
- `marconi_discovery_listen_only`
- `flow_sentry_verbose`

## Network discovery: Marconi

The network subsystem is named `logitech::marconi`.

Observed classes:

- `logitech::marconi::DiscoveryMgr`
- `logitech::marconi::BroadcastDiscovery`
- `logitech::marconi::NodeStoreDiscovery`
- `logitech::marconi::ConnectionMgr`
- `logitech::marconi::Tunnel`
- `logitech::marconi::Device`
- `logitech::marconi::Watchdog`

Observed discovery log strings:

```text
Starting DiscoveryMgr on TCP port: %u.
DiscoveryMgr ended up using port %d.
Starting Broadcast discovery on UDP port: %u.
Broadcasting InitiateDiscoveryPacket: (%u, %u, %u), force: %s.
Received InitiateDiscoveryPacket: (%u, %u, %u) from: %s:%u, to: %s:%u, force: %s.
Broadcasting BeaconPacket: (%u, %u, %u), force: %s, ping port %u.
Received BeaconPacket: (%u, %u, %u), hostId: %s, from: %s:%u, to: %s:%u, force: %s, ping port %u, isEnabled: %s, peer hostId: %s.
Unicasting PingPacket: (%u, %u, %u), hostId: %s, address: %s:%u, force: %s.
Received PingPacket: (%u, %u, %u), hostId: %s, from: %s:%u, to: %s:%u, force: %s, connect port: %u, device.peer[%u]: hostId: %s
Initiating connection: (%u, %u, %u), hostId: %s, from: %s:%u, to: %s:%u, force: %s.
Peer is responsible for initiating connection: (%u, %u, %u), hostId: %s, from: %s:%u, to: %s:%u, force: %s.
```

Discovery packet types:

- `InitiateDiscoveryPacket`
- `BeaconPacket`
- `PingPacket`

Likely discovery sequence:

1. Host A starts a TCP listener (`DiscoveryMgr`).
2. Host A starts UDP broadcast listener (`BroadcastDiscovery`).
3. Host A broadcasts `InitiateDiscoveryPacket(device_id, serial, channel, force)`.
4. Host B receives it and broadcasts/replies with `BeaconPacket`, including:
   - `hostId`
   - source/destination address
   - force flag
   - `ping port`
   - enabled status
   - current peer hostId
5. Host A unicasts `PingPacket` back.
6. One side is elected as TCP initiator.
7. TCP tunnel is established through `ConnectionMgr` / `Tunnel`.

## TCP tunnel / handshake

Observed tunnel packet types:

- `ClientHelloPacket`
- `ServerHelloPacket`
- `PromoteConnectionPacket`
- `ClientKeyExchangePacket`
- `ServerKeyExchangePacket`
- `GlobalDataPacket`
- `DeviceDataPacket`
- `HeartbeatPacket`
- `DeviceErrorPacket`
- `ClientDeviceConnectPacket`
- `ServerDeviceConnectPacket`

Observed tunnel log strings:

```text
TCP socket connected, %s
Sending ClientHelloPacket, %s
Received ClientHelloPacket; hostId: %s, %s
Sending ServerHelloPacket, %s
Received ServerHelloPacket; hostId: %s, %s
Sending PromoteConnectionPacket, hostId: %s
Received PromoteConnectionPacket; hostId: %s
Received ClientKeyExchangePacket; %s
Sending ServerKeyExchangePacket, %s
Received ServerKeyExchangePacket; %s
Sending HeartbeatPacket, hostId: %s (%I64d, %I64d)
Received HeartbeatPacket, hostId: %s (%I64d, %I64d)
Sending GlobalDataPacket; size: %u, %s.
Sending DeviceDataPacket; size: %u, %s.
Received GlobalDataPacket, hostId: %s
Received DeviceDataPacket: (%u, %u, %u).
```

The tunnel likely wraps binary `thekogans::packet` packets, not protobuf directly.

## Flow packets carried over Marconi

Observed Flow packet classes:

- `SettingsPacket`
- `InitiateFlowPacket`
- `SetCurrentHostPacket`
- `keyboard::KeyPacket`
- `clipboard::ClipboardUpdatePacket`
- `clipboard::GetFormatDataPacket`
- `clipboard::GetFolderFileDescriptorsPacket`
- `clipboard::GetFileDescriptorsPacket`
- `clipboard::GetFileDataPacket`
- `clipboard::FormatDataPacket`
- `clipboard::FileDescriptorsPacket`
- `clipboard::FileDataPacket`
- `clipboard::ErrorPacket`
- `SetOwnerPacket`

Observed Flow logs:

```text
Device id: %u, serialNumber: %u, channel: %u peer %s discovered on channel %u.
Device id: %u, serialNumber: %u, channel: %u peer %s connected on channel %u.
Received SettingsPacket from peer @ channel %u
Received InitiateFlowPacket: (%s, %f) from peer @ channel %u.
Invalid edge in InitiateFlowPacket: (%s, %f) from peer @ channel %u.
Failed to switch device (%u %u) from channel %u to %u.
Keyboard link is off, not flowing the keyboard (%u %u).
Sending ClipboardUpdate packet to peers.
No route to peer: %s
```

## Flow high-level sequence

### Pair/discovery

1. Both computers must have the same Logitech device paired on different Easy-Switch channels.
2. The app reads local device ID/serial/channel through HID++.
3. Marconi discovery finds another host on LAN claiming the same device identity but another channel.
4. Hosts handshake over TCP tunnel.
5. Hosts exchange `SettingsPacket` and peer status.

### Moving across screen border

1. Local app tracks monitor edges.
2. Mouse reaches a configured edge.
3. App selects peer channel based on Flow arrangement.
4. App sends `InitiateFlowPacket(edge, position)` to the peer through Marconi.
5. App switches the physical mouse channel using HID++ `Feature1814ChangeHost::SetCurrentHost`.
6. Peer receives `InitiateFlowPacket`, warps cursor to matching edge, and starts accepting input.
7. If keyboard link is enabled, keyboard is switched/forwarded similarly.

### Clipboard

1. Clipboard listener sees a change.
2. If Flow copy/paste is enabled, sends `ClipboardUpdatePacket` to peers.
3. Peer lazily requests actual data with `GetFormatDataPacket` / file descriptor/data packets.

## What to implement first

Minimum Flow MVP:

1. Remove Logitech auth entirely.
2. HID++:
   - enumerate Logitech devices
   - read feature set
   - support `0x1814` / `0x1815`
   - switch current host channel
3. Marconi-lite:
   - UDP broadcast listener/sender
   - packet framing for `InitiateDiscoveryPacket`, `BeaconPacket`, `PingPacket`
   - TCP listener and basic hello/heartbeat
4. Flow:
   - screen edge detection
   - peer arrangement config
   - send/receive `InitiateFlowPacket`
   - switch device channel via HID++

## Live capture: Options+ Flow scan from `192.168.7.27`

Captured on `desktop-pc` (`192.168.7.241`) while the official Logi Options app scanned from another PC (`192.168.7.27`).

Observed traffic:

```text
192.168.7.27:<ephemeral> -> 192.168.7.255:59870 UDP
```

The official app sends repeated UDP broadcast packets to **port 59870**. No reply came from the Linux app because we do not yet bind/respond on that Marconi discovery port.

Packet shape observed in every UDP payload:

```text
e5 b4 b2 fb 47 2f 6a 8b 16 49 e2 36 ed f9 22 2e
fb a2 dd 52 fb 61 ea 26 68 8f 4a aa 51 7b 88 2d
00 00 <len> 00 0c 00 00 <len2> 00 10 <opaque/encrypted bytes...>
```

The first 32 bytes are stable across packets. The remaining payload looks opaque/encrypted or binary-framed, not protobuf text. This matches the Windows binary strings around `thekogans::packet`, `ClientKeyExchangePacket`, and `ServerKeyExchangePacket`.

Implementation status:

1. `MarconiDiscovery` UDP listener on `0.0.0.0:59870` is implemented and starts with the daemon.
2. Incoming broadcasts are logged and surfaced in the UI with sender, size, known-header detection, and packet header preview.

Next implementation step:

1. Decode `InitiateDiscoveryPacket` candidates from broadcasts.
2. Reconstruct/emit a valid `BeaconPacket` response.
3. Only after the official app sees the host, implement TCP `Tunnel` handshake.

Open question: exact binary packet layout and crypto/key-exchange details still need extraction from the Windows binary or paired live captures between two official Options+ hosts.

## Static RE: discovery packet payload schemas

Disassembly of `Windows/LogiOptionsPlus/logioptionsplus_agent.exe` shows the discovery packet classes are registered through `thekogans::packet` and have JSON-like field serializers/deserializers before being wrapped by the encrypted/framed Marconi transport.

Relevant recovered functions/strings:

- `logitech::marconi::InitiateDiscoveryPacket::StaticInit` at `0x1414ea860`
- `logitech::marconi::BeaconPacket::StaticInit` at `0x1414eb8b0`
- `logitech::marconi::PingPacket::StaticInit` at `0x1414ecf90`
- `thekogans::packet::Packet::Serialize` / `Deserialize`
- `thekogans::packet::FrameParser::HandleBuffer`
- Errors: `Unable to verify session header`, `Invalid session header`, `Invalid ciphertext length`, `Invalid key id`

### `InitiateDiscoveryPacket`

`InitiateDiscoveryPacket.cpp` deserializes/serializes these fields:

```text
id            uint32  object offset +0x10
serialNumber  uint32  object offset +0x14
channel       uint32  object offset +0x18
force         bool    object offset +0x1c
```

Evidence:

- `0x1414ea790`: reads `id`, `serialNumber`, `channel`, `force` into offsets `+0x10`, `+0x14`, `+0x18`, `+0x1c`.
- `0x1414eadf0`: writes those same fields using `%I32u` for the integers and bool formatting for `force`.
- `0x1414eb040`: constructor/deserializer path builds an `InitiateDiscoveryPacket` and fills the same fields.

### `BeaconPacket`

`BeaconPacket` extends the same identity tuple and adds host/connectivity data:

```text
id            uint32
serialNumber  uint32
channel       uint32
hostId        string
force         bool
port          uint16/uint32 formatted as %I32u
```

Likely additional Beacon-only runtime fields from log strings and object layout:

```text
isEnabled
peer hostId
source/destination address
```

Evidence:

- Static init at `0x1414eb8b0` registers fields at offsets `+0x10`, `+0x14`, `+0x18`, `+0x20`, `+0x40`, `+0x42`.
- Log string: `Received BeaconPacket: (%u, %u, %u), hostId: %s, from: %s:%u, to: %s:%u, force: %s, ping port %u, isEnabled: %s, peer hostId: %s.`

### `PingPacket`

`PingPacket` has the clearest recovered schema:

```text
id            uint32  object offset +0x10
serialNumber  uint32  object offset +0x14
channel       uint32  object offset +0x18
hostId        string  object offset +0x20
force         bool    object offset +0x40
port          uint16  object offset +0x42
```

Evidence:

- `0x1414ee120`: deserializes `id`, `serialNumber`, `channel`, `hostId`, `force`, `port`.
- `0x1414ee860`: serializes those same fields; integer fields use `%I32u`, `hostId` is written as a string, `force` as bool, and `port` is read from `word ptr [rdi + 0x42]`.

### Current wire-level interpretation

The UDP broadcast payload is not plain JSON on the wire. The packet object serializes fields into a `thekogans::packet` representation, then the transport applies a fixed session/header/framing layer and ciphertext validation. This matches live captures:

```text
32-byte stable header
outer envelope: len/type/flags, observed type 0x000c
inner envelope: len/type, observed type 0x0010
opaque encrypted packet bytes
```

So the next implementation step is not protobuf extraction; it is reproducing the `thekogans::packet` frame/session wrapper enough to emit a valid encrypted `BeaconPacket`/`PingPacket`.

### Live capture refinement: 28-byte session header before ciphertext

The first Marconi listener logs initially labeled bytes after offset `44` as `cipher`, but Ricardo's scan output revealed the `innerLength` always equals `payload.size() - 72`, not `payload.size() - 44`.

So the clearer UDP layout is now:

```text
0x00..0x1f  32-byte stable magic/header
0x20..0x23  u32be outerLength == payload.size() - 36
0x24..0x25  u16be outerType   == 0x000c
0x26..0x27  u16be outerFlags  == 0x0000
0x28..0x29  u16be innerLength == outerLength - 36 == payload.size() - 72
0x2a..0x2b  u16be innerType   == 0x0010
0x2c..0x47  28-byte session header / key-id / nonce / auth metadata candidate
0x48..end   innerLength bytes ciphertext
```

Examples from live logs:

```text
size=135 outerLen=99  innerLen=63   -> 135 - 72 = 63
size=206 outerLen=170 innerLen=134  -> 206 - 72 = 134
size=126 outerLen=90  innerLen=54   -> 126 - 72 = 54
```

Repeated identical packets from the same sender/port were observed, likely retransmits during a single Flow scan:

```text
#2/#3   192.168.7.27:62469 size=206
#6/#7   192.168.7.27:56399 size=172
#8/#9   192.168.7.65:60223 size=126
#11/#12 192.168.7.27:62612 size=201
#13/#14 192.168.7.65:53578 size=183
```

Implementation update: `MarconiDiscovery` now logs `session=...` separately from actual `cipher=...`, where `cipher` starts at offset `0x48`.

### Session header hypothesis: AES-GCM nonce + tag

Ricardo's second run exposed full 28-byte session headers separately from ciphertext. The size and binary strings in `logioptionsplus_agent.exe` strongly suggest AES-256-GCM framing:

```text
28-byte session block = 12-byte nonce/IV candidate + 16-byte auth tag candidate
ciphertext length     = innerLength
```

Supporting evidence:

- `innerLength` exactly equals bytes after offset `0x48`, so the tag is not appended to ciphertext.
- The binary contains OpenSSL/AES-GCM strings including `EVP_aes_256_gcm`, `Encryptor::GetTag`, `Decryptor::SetTag`, `EVP_DecryptUpdate`, `EVP_EncryptUpdate`, and `ciphertext failed mac verification`.
- AES-GCM convention is 12-byte nonce + 16-byte authentication tag.

Example split from live packet #1:

```text
session=a9 00 6d 63 8d a7 9a 0b 88 fe 85 a8 81 55 7b e6 12 98 a3 19 59 5c 92 28 e4 e7 a3 31
nonce=  a9 00 6d 63 8d a7 9a 0b 88 fe 85 a8
tag=    81 55 7b e6 12 98 a3 19 59 5c 92 28 e4 e7 a3 31
```

Implementation update: `MarconiDiscovery` now logs `nonce=... tag=... cipher=...`.

## thekogans::packet wire format (verified from open-source library)

The open-source `thekogans/packet` and `thekogans/crypto` libraries on GitHub define the exact wire format that Logitech's Marconi transport uses. Key source files:

- `thekogans/packet` repo: `FrameParser.h`, `Packet.cpp`, `Session.h`, `PlaintextHeader.h`
- `thekogans/crypto` repo: `FrameHeader.h`, `CiphertextHeader.h`, `Cipher.h`, `ID.h`

### Complete frame structure on the wire

```
|<----------------------------- full frame ---------------------------------->|
|<----- frame header ---->|<----------- ciphertext (encrypted) ------------->|
+--------+----------------+-----------+-------------------+------------+------+---------------+-------+
| keyId  | ciphertextLen  | ivLength  | ctCiphertextLen   | macLength  |  IV  |  ciphertext   |  MAC  |
| 32 B   |     4 B        |    2 B    |       4 B         |     2 B    | var  |     var       |  var  |
+--------+----------------+-----------+-------------------+------------+------+---------------+-------+

Frame header (fhs = 36 B):
  keyId            = 32-byte SHA-256 hash (thekogans::crypto::ID = SHA2::DIGEST_SIZE_256)
  ciphertextLength = u32be (includes CiphertextHeader + IV + ciphertext + MAC)

Ciphertext header (chs = 8 B):
  ivLength         = u16be
  ciphertextLength = u32be
  macLength        = u16be

Payload (variable):
  IV               = ivLength bytes
  ciphertext       = ctCiphertextLen bytes
  MAC              = macLength bytes
```

### After decryption, the plaintext structure

```
|<----------------------------------- plaintext ------------------------------------->|
+-----------------+------------------+-----------------+-------------------+
| plaintextHeader |   random data    |  session header  |     packet        |
+-----------------+------------------+-----------------+-------------------+
| 2 B             | randomLength B   | 0 or 24 B       | variable           |

PlaintextHeader (2 B):
  randomLength = u8   (1..100, random padding to thwart histogram analysis)
  flags        = u8
    FLAGS_SESSION_HEADER = 1  (Session::Header follows random data)
    FLAGS_COMPRESSED     = 2  (packet data is zlib deflated)

Session::Header (if flags & 1, 24 B):
  id              = 16-byte GUID (session ID)
  sequenceNumber  = u64be

Packet (variable):
  |<------------- packet header -------------->|
  +-------+-----------------+---------+-----------------+
  | magic |       id        | version |      size        |
  | 4 B   | variable length |   2 B   | variable length |
  +-------+-----------------+---------+-----------------+
  magic   = u32  (type-specific magic number)
  id      = serialized string/GUID (variable)
  version = u16
  size    = u16/u32 (variable)
```

### Key exchange mechanism

The `thekogans::packet` library uses a Diffie-Hellman-style key exchange via:

1. **ClientKeyExchangePacket** — client sends `cipherSuite` string + `KeyExchange::Params` (public key)
2. **ServerKeyExchangePacket** — server responds with its `cipherSuite` + `KeyExchange::Params`
3. Both sides derive the same `SymmetricKey` from the exchange
4. The `SymmetricKey` ID (SHA-256 hash of the key) becomes `FrameHeader::keyId`
5. All subsequent packets are encrypted with this key via `Cipher` (AES-256-GCM)

`CipherSuite::Strongest` is the default. The `cipherSuite` string identifies the algorithm combination.

### Mapping to our observed Marconi packets

The Marconi 32-byte magic header (`e5 b4 b2 fb...`) is **not** part of the standard `thekogans::packet` frame. Logitech wraps the entire `thekogans::packet` frame inside a Marconi-specific envelope. Our observed layout:

```
|<--- Marconi envelope --->|<--- thekogans::packet frame --->|
+-------------------------+--------+----------------+-----------+-----+-----+-------+
| 32 B magic | outer env  | keyId  | ciphertextLen  | ctHeader  | IV  | CT  | MAC   |
+-------------------------+--------+----------------+-----------+-----+-----+-------+
```

The "outer envelope" and "inner envelope" we observed are likely the Marconi wrapper around the thekogans frame:

```text
0x00..0x1f  32-byte Marconi magic header
0x20..0x23  u32be outerLength (Marconi envelope length)
0x24..0x25  u16be outerType   = 0x000c (Marconi encrypted-packet type)
0x26..0x27  u16be outerFlags  = 0x0000
0x28..0x2b  u32be/16be inner fields...
0x2a..0x2b  u16be innerType   = 0x0010
```

Starting around offset 0x2c, we should find the thekogans `FrameHeader`:
- **keyId** (32 bytes = `thekogans::crypto::ID` = SHA-256 of the SymmetricKey)
- **ciphertextLength** (4 bytes, u32be)

Then `CiphertextHeader` (8 bytes):
- **ivLength** (2 bytes)
- **ciphertextLength** (4 bytes)  
- **macLength** (2 bytes)

Then IV + ciphertext + MAC.

### Re-interpreting the "28-byte session header"

Our previous assumption was that bytes at offset 0x2c were a 28-byte nonce+tag. With the full thekogans wire format, we need to re-examine: those 28 bytes are actually the **start of the `FrameHeader`** — specifically the first 28 bytes of the 32-byte `keyId` (SHA-256), followed by... wait, keyId is 32 bytes total, and ciphertextLength is 4 bytes, making FrameHeader = 36 bytes.

So offset 0x2c..0x4f (36 bytes) = `FrameHeader::keyId` (32 B) + `FrameHeader::ciphertextLength` (4 B)

Then offset 0x4c..0x53 (8 bytes) = `CiphertextHeader`

Then offset 0x54..end = IV + ciphertext + MAC

**But** our math shows `innerLength == payload.size() - 72`, and `0x48 == 72`. If the Marconi inner envelope ends at offset 0x2c (44 bytes), and FrameHeader is 36 bytes, that's offset 0x50 (80), not 0x48 (72). There's a discrepancy of 8 bytes — exactly `CiphertextHeader::SIZE`.

**Most likely interpretation**: the Marconi inner envelope length field counts from after itself to end of the thekogans payload, but `FrameHeader::ciphertextLength` already encompasses `CiphertextHeader + IV + CT + MAC`. The "inner" length we see might skip `FrameHeader` and start at `CiphertextHeader`, or the Marconi wrapper strips the `FrameHeader` and only passes `CiphertextHeader + payload` to the inner envelope.

### Critical insight: UDP discovery packets may be UNENCRYPTED

The thekogans `FrameParser` requires a `PacketHandler::GetCipherForKeyId()` to look up the cipher. If UDP discovery packets are the **very first packets** exchanged (before any key exchange), they might be sent **without encryption** — i.e., as plaintext `thekogans::packet` frames with no cipher.

In `Packet::Serialize`, `cipher` and `session` are parameters — if no cipher is available, the packet might be sent as raw framed data without the encryption layer.

Alternatively, Logitech may use a **pre-shared/static key** for discovery packets specifically, since all Flow hosts need to read each other's broadcasts without prior negotiation.

### Next steps

1. **Re-parse captured packets** against the full thekogans frame structure to identify exact field boundaries
2. **Check if bytes 0x2c..0x4b are a 32-byte keyId** — if the first 32 bytes are SHA-256 of a known key, it would confirm a static pre-shared key
3. **Check the 4 bytes after keyId** for a valid `ciphertextLength` that matches remaining payload
4. **If keyId matches a known static key**, extract it from the binary and attempt AES-256-GCM decryption
5. **If no cipher is used for discovery**, the "ciphertext" region might actually be the `PlaintextHeader + random + Session::Header + packet` in the clear

## 2026-05-05 Windows↔Windows pairing trace correction: first 32 bytes are keyId, not magic

A netsh/NDIS trace from `192.168.7.20` pairing with `192.168.7.27` was converted from ETL XML fragments into `captures/windows-pairing-192.168.7.20/flow_from_etl.pcap` and parsed in `marconi_packets.csv`.

This capture confirms an important correction: the first 32 bytes of each Marconi packet are **not a fixed magic header**. They are the thekogans `SymmetricKey` ID / key hash. The bytes change when the tunnel switches from the bootstrap/discovery key to the newly-derived session key.

Observed key phases:

- Bootstrap/discovery keyId: `10512c128c6053cea372259d74b8438e60e88d25e5ab463fed92bacde551f394`
  - Used by UDP discovery packets and the first three TCP/59869 data packets.
- Derived session keyId: `94b3c8f70a4d8b3bfcef89ca703717429b75fa314cf6348c043f4259b1cbd13f`
  - Used by subsequent TCP/59869 tunnel packets after the initial key exchange.

Corrected packet layout:

```text
0x00..0x1f  keyId / SymmetricKey ID             32 bytes
0x20..0x23  outerLength                         u32be = payload_size - 36
0x24..0x25  outerType                           u16be = 0x000c
0x26..0x27  outerFlags                          u16be = 0x0000
0x28..0x29  innerLength                         u16be = payload_size - 72
0x2a..0x2b  innerType                           u16be = 0x0010
0x2c..0x37  AES-GCM nonce/IV candidate          12 bytes
0x38..0x47  AES-GCM auth tag candidate          16 bytes
0x48..end   ciphertext                          innerLength bytes
```

All ten Marconi packets in this pairing trace satisfy:

- `outerLength == payload_size - 36`
- `innerLength == payload_size - 72`
- `outerType == 0x000c`
- `innerType == 0x0010`

Binary strings support the observed transition: `ClientKeyExchangePacket`, `ServerKeyExchangePacket`, `DHEKeyExchange`, `SymmetricKey`, `ClientHelloPacket`, `ServerHelloPacket`, `PromoteConnectionPacket`, `ClientDeviceConnectPacket`, and `ServerDeviceConnectPacket` are all present in `logioptionsplus_agent.exe`.

Next RE target: break on key registration/use for the derived session keyId (`94b3c8f7...`) or `FrameParser::PacketHandler::GetCipherForKeyId`, then dump the 32-byte AES key. Decryption candidates should use nonce=`0x2c..0x37`, tag=`0x38..0x47`, ciphertext=`0x48..end`, with AAD first attempted as `0x00..0x2b`.

## 2026-05-05 bootstrap-key decrypt correction: tag is appended after ciphertext

A process-memory scan on `192.168.7.20` recovered the bootstrap/discovery AES key:

```text
keyId 10512c128c6053cea372259d74b8438e60e88d25e5ab463fed92bacde551f394
key   1316ee2215da62321e1e7257104dc24fd6a865e90eca357aa663c66f93da7182
```

Using this key against `captures/windows-pairing-192.168.7.20/flow_from_etl.pcap` decrypted frames `288`, `289`, `290`, `294`, `295`, and `296` with AES-GCM and **no AAD**.

This supersedes the earlier “tag at `0x38..0x47`, ciphertext at `0x48`” hypothesis. The correct thekogans encrypted frame layout is:

```text
0x00..0x1f  keyId / SymmetricKey ID             32 bytes
0x20..0x23  frameLength                         u32be = payload_size - 36
0x24..0x25  ivLength                            u16be = 0x000c (12)
0x26..0x29  ciphertextLength                    u32be
0x2a..0x2b  macLength                           u16be = 0x0010 (16)
0x2c..0x37  AES-GCM nonce/IV                    ivLength bytes
0x38..      ciphertext                          ciphertextLength bytes
end-0x10    AES-GCM auth tag/MAC                macLength bytes
```

Decrypted bootstrap packets from the `.20`↔`.27` pairing capture:

```text
288 UDP .20 -> broadcast  BeaconPacket              host DESKTOP-6JKCGN0
289 UDP .20 -> .27        PingPacket                host DESKTOP-6JKCGN0
290 UDP .27 -> .20        PingPacket                host dinm1H85271XBC
294 TCP .20 -> .27        ClientHelloPacket         AECDHE_ECDSA_AES-256-GCM_SHA2-512
295 TCP .27 -> .20        ServerHelloPacket         AECDHE_ECDSA_AES-256-GCM_SHA2-512
296 TCP .20 -> .27        PromoteConnectionPacket   host DESKTOP-6JKCGN0
```

The decrypted `ClientHelloPacket`/`ServerHelloPacket` carry `DHEKeyExchange::DHEParams`, `X25519Params`, and public keys:

```text
ClientHello public key: 5ca32417f9215bf1955ffca4eb4f2858ffdb326495492818526def5d6e588f1e
ServerHello public key: f0d6ae653cf56bb1085d838d3911f7616946d5b9c027aea15d6acf884dfd4a72
Derived session keyId: 94b3c8f70a4d8b3bfcef89ca703717429b75fa314cf6348c043f4259b1cbd13f
```

Frames `298`-`301` use the derived session keyId above and remain encrypted until that AES key is recovered from a live process/dump.

Reusable tooling and outputs live in:

```text
captures/windows-pairing-192.168.7.20/decrypt_marconi_pcap.py
captures/windows-pairing-192.168.7.20/decrypted/summary.json
captures/windows-pairing-192.168.7.20/decrypted/summary.csv
captures/windows-pairing-192.168.7.20/DECRYPTED_PACKET_SUMMARY.md
```

## 2026-05-18 keyboard-link Settings row correction

Windows test host .172 (DESKTOP-BHSEAP9) was captured while paired with .27 and configured
with linked mouse+keyboard Flow. Its local Options+ XML had keyboardLink=true,
keyboardId=439131, keyboardSerialNumber=1120163638, and peer rows where
keyboardChannel matched the host Flow channel for both DESKTOP-BHSEAP9 and dinm1H85271XBC.

This corrects the prior interpretation of the compact SettingsPacket row. The second u32 is
keyboardChannel, not a position marker. For linked hosts it should equal that host's Flow channel;
ffffffff is only the empty/no-keyboard placeholder. Sending Linux's own row as ffffffff can leave
the peer online but without enough keyboard-link state to trigger the keyboard during host switch.

Related daemon fix: do not auto-bump .241's local Flow channel when an unrelated host advertises
the same channel if the channel came from HID Easy-Switch or a valid saved pairing exists. .172
advertising channel 1 briefly bumped .241 to channel 3 before this was fixed.
