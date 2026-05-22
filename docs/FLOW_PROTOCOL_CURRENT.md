# Logitech Flow / Marconi Protocol Reference

_Last updated: 2026-05-13 — revised from decrypted packet captures_

This document is the comprehensive reference for the Logitech Flow LAN protocol, based on Windows Logi Options+ captures, static analysis, decrypted session traffic, and the Linux implementation.

## Scope

Logitech Flow has two separate layers:

1. **Marconi LAN transport**
   - UDP discovery on the LAN.
   - TCP tunnel between peers.
   - Two-layer AES-GCM encryption (session key + bootstrap key).
   - Carries Flow-level packets like settings, handoff, heartbeat, clipboard, etc.

2. **Local device switching**
   - The physical mouse/keyboard Easy-Switch channel is changed locally via HID++.
   - Relevant HID++ features observed from Windows strings:
     - `0x1814` — `Feature1814ChangeHost`
     - `0x1815` — host metadata / host names

Flow pairing/transport is not Logitech account/auth driven. The useful part for Linux is Marconi LAN transport + HID++ channel switching.

## Hosts and captures referenced

Observed machines:

- `.172` = Windows Logi Options+ box, host `DESKTOP-BHSEAP9`
- `.27` = Windows Logi Options+ box, host `dinm1H85271XBC`
- `.241` = Linux development box, host `desktop-pc`
- `.56` = older official Windows peer used in earlier capture comparisons

### Captures and artifacts

Bootstrap-level (undiscovered pairing):

- `artifacts/logitech-flow/flow_pairing172_20260513_114736/` — `.172` initiates normal pairing to `.27`
- `artifacts/logitech-flow/flow172_accept27_20260513_123836/` — `.27` starts peer search; `.172` still initiates TCP
- `artifacts/logitech-flow/flow172_keepalive_20260513_124503/` — active connection keepalive behavior
- `artifacts/logitech-flow/flow172_disable27_20260513_124917/` — `.27` sends disable action to `.172`
- `artifacts/logitech-flow/flow_pktmon_20260510_001049.pcapng` — earlier `.56 <-> .172` official pairing reference

Decrypted session-level (session key c88bd2b1):

- `artifacts/logitech-flow/flow172_disable_decrypted_20260513_135401/` — decrypted disable action
- `artifacts/logitech-flow/flow172_mouse_move_20260513_135908/` — decrypted mouse peer transition
- `artifacts/logitech-flow/flow172_peer_position_20260513_140241/` — decrypted peer position change (left↔right)
- `artifacts/logitech-flow/flow172_unpair27_20260513_140655/` — decrypted unpair sequence

Tools:

- `artifacts/logitech-flow/keytrap/flow_decrypt_pcap.py` — decrypts pcaps given session key
- `artifacts/logitech-flow/keytrap/flow_extract_session_key_from_dump.py` — extracts session key from process memory dumps

## Ports

Observed ports:

- UDP `59870` — main broadcast/discovery port.
- UDP `59871` — peer/directed discovery response port.
- TCP `59869` — Marconi tunnel/listener port.

## Two-layer encryption model

The protocol uses **two distinct encryption layers** for different packet classes:

### Layer 1: Session key (outer)

- Derived from X25519 DHE during handshake (see § X25519 / session key derivation).
- Encrypts **all post-handshake traffic** (after `PromoteConnectionPacket`).
- Each session has a unique `keyId` and AES-256-GCM key.

Current known session key:

```text
keyId = c88bd2b1f9f0ad11d1a3b7a4794c438000687028f782f739597892e32b383054
key   = bad76077a082c9e9028f9b7c5df571d8f87c35aa10aff7f3e788e7c36538746a
```

### Layer 2: Bootstrap key (inner / nested)

- Static key shared by all Logi Options+ installations.
- Encrypts: UDP discovery, `ClientHelloPacket`, `ServerHelloPacket`, `PromoteConnectionPacket`.
- Also encrypts **nested Marconi frames** found inside `DeviceDataPacket` plaintexts (after session-key decryption).

```text
keyId = 10512c128c6053cea372259d74b8438e60e88d25e5ab463fed92bacde551f394
key   = 1316ee2215da62321e1e7257104dc24fd6a865e90eca357aa663c66f93da7182
```

### Decryption flow for post-handshake packets

1. Strip 32-byte `keyId`, parse the frame header.
2. AES-256-GCM decrypt using the session key → plaintext.
3. Strip the random-padding wrapper (see § Plaintext wrapper).
4. Parse the outer FARS packet (e.g. `DeviceDataPacket`, `GlobalDataPacket`, `HeartbeatPacket`).
5. For `DeviceDataPacket`: the body contains **another** encrypted Marconi frame, this time encrypted with the **bootstrap key**.
6. Strip the inner `keyId` + frame header, AES-256-GCM decrypt with bootstrap key → inner plaintext.
7. Parse inner FARS packet (e.g. `SettingsPacket`, `InitiateFlowPacket`, `SetCurrentHostPacket`).

### Session key extraction methodology

The practical approach that works:

1. **Full-memory dump** via `MiniDumpWriteDump` (PowerShell) on the Windows host running `logioptionsplus_agent.exe`.
2. **Offline scan** with `flow_extract_session_key_from_dump.py` to locate the derived session key in the dump.
3. Use the extracted key + keyId to decrypt all session traffic with `flow_decrypt_pcap.py`.

Alternative (unreliable): live `cdb` breakpoint at `logioptionsplus_agent+0x19b6ae0` (`DHEKeyExchange::DeriveSharedSymmetricKey`) — this is too crash-prone for regular use.

## Marconi frame format

### General encrypted frame layout

```text
0x00..0x1f  keyId                         32 bytes
0x20..0x23  frameLength / ciphertext blob  u32be
0x24..0x25  ivLength                       u16be, normally 12
0x26..0x29  ciphertextLength               u32be
0x2a..0x2b  macLength                      u16be, normally 16
0x2c..      IV / nonce                     ivLength bytes
...         ciphertext                     ciphertextLength bytes
...         GCM tag / MAC                  macLength bytes
```

AES-GCM decrypt uses **no AAD** for the bootstrap frames we have decrypted.

## Plaintext wrapper after AES-GCM decrypt

After decrypting a frame, plaintext starts with a small random-padding wrapper:

```text
0x00  randomLength  u8
0x01  flags         u8
0x02  random bytes  randomLength bytes
...   optional session header if flags & 1
...   FARS packet body
```

Observations:

- The `FARS` packet does not necessarily start at a fixed offset.
- Official packets use varying random padding lengths.
- Matching official padding sizes matters; earlier too-short generated packets were ignored.

Typical padding sizes from captures:

- `InitiateDiscoveryPacket`: ~95 random bytes
- `BeaconPacket`: ~79 random bytes
- `PingPacket`: ~80 random bytes
- `PromoteConnectionPacket`: ~30 random bytes for typical hostname length

## FARS packet format

FARS packet body starts with ASCII `FARS` and a variable-length encoded class name:

```text
FARS | encoded class length | class name | u16 version | encoded payload length | payload
```

The class length byte also encodes a type tag. Observed class length prefixes:

```text
\x1f  —  31 → classes like HeartbeatPacket, SettingsPacket, SetOwnerPacket
\x21  —  33 → classes like InitiateDiscoveryPacket
\x25  —  37 → classes like InitiateFlowPacket
\x29  —  41 → classes like SetCurrentHostPacket
\x2d  —  45 → classes like PromoteConnectionPacket
!     —  0x21 (also) → DeviceDataPacket
%     —  0x25 (also) → InitiateFlowPacket
)     —  0x29 (also) → SetCurrentHostPacket
```

The prefix byte is the length of the class name string. The `!`, `%`, `)` notation in the class length byte corresponds to printable ASCII characters that happen to equal the string length of the class name.

### Observed packet classes

#### Discovery / bootstrap (bootstrap key encrypted)

- `InitiateDiscoveryPacket`
- `BeaconPacket`
- `PingPacket`
- `ClientHelloPacket`
- `ServerHelloPacket`
- `PromoteConnectionPacket`

#### Tunnel / Flow-level (session key encrypted, outer)

- `GlobalDataPacket`
- `DeviceDataPacket`
- `HeartbeatPacket`
- `ClientDeviceConnectPacket`
- `ServerDeviceConnectPacket`

#### Nested Flow-level (bootstrap key encrypted, inside DeviceDataPacket)

- `SettingsPacket`
- `InitiateFlowPacket`
- `SetCurrentHostPacket`
- `SetOwnerPacket` (inside GlobalDataPacket)

#### Clipboard/keyboard (from Windows strings)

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

## Discovery packet schemas

Recovered from static analysis and confirmed by decrypted packets.

### InitiateDiscoveryPacket

Fields:

```text
id            uint32
serialNumber  uint32
channel       uint32
force         bool
```

Observed device identity bytes: `0006b0234c477493`

### BeaconPacket

Fields:

```text
id            uint32
serialNumber  uint32
channel       uint32
hostId        string
force         bool
port          uint16/uint32
```

### PingPacket

Fields:

```text
id            uint32
serialNumber  uint32
channel       uint32
hostId        string
force         bool
port          uint16
```

## UDP discovery choreography

### Normal discovery/search pattern (`.172` initiates)

```text
.172 -> broadcast:59870  InitiateDiscovery
.172 -> broadcast:59870  Beacon
.27  -> .172:59870      Ping
.172 -> .27:59869       TCP SYN
.172 -> .27             ClientHello       bootstrap
.27  -> .172            ServerHello       bootstrap
.172 -> .27             PromoteConnection bootstrap
.172 <-> .27            session-key traffic
```

### `.27` starts search, `.172` accepts/participates

```text
.27  -> broadcast:59870  InitiateDiscovery
.27  -> broadcast:59870  Beacon
.172 -> broadcast:59870  Beacon
.172 -> .27:59870        Ping
.27  -> .172:59870       Ping
.172 -> .27:59869        TCP SYN
.172 -> .27              ClientHello       bootstrap
.27  -> .172             ServerHello       bootstrap
.172 -> .27              PromoteConnection bootstrap
.172 <-> .27             session-key traffic
```

Later directed discovery during/after connection:

```text
.27  -> .172:59871  InitiateDiscovery
.27  -> .172:59871  Beacon
.172 -> .27:59871   Beacon
.172 -> .27:59871   Ping
.27  -> .172:59871   Ping
```

### Important TCP role finding

Even when `.27` starts the peer search, `.172` is still the TCP initiator:

```text
.172:ephemeral -> .27:59869
```

"Who starts search" does not necessarily determine TCP client/server role. The TCP initiator appears to be elected by Marconi/device/host state.

### Directed discovery rule (Linux daemon)

Current best observed pattern before TCP connect:

```text
InitiateDiscoveryPacket + BeaconPacket -> peer:59871
PingPacket                             -> peer:59870
```

Daemon must listen on both `59870` and `59871`.

## TCP handshake and session establishment

Verified Windows-Windows sequence from `.172 -> .27`:

```text
TCP connect:        .172:ephemeral -> .27:59869
ClientHelloPacket:  .172 -> .27      (bootstrap key)
ServerHelloPacket:  .27  -> .172     (bootstrap key)
PromoteConnection:  .172 -> .27      (bootstrap key)
```

### Corrected post-PromoteConnection order (from decrypted captures)

Immediately after `PromoteConnectionPacket`, the session-key traffic begins:

```text
1. DeviceDataPacket(ClientDeviceConnect)   — first session-key frame
2. GlobalDataPacket(SetOwnerPacket)         — sender claims hostname
3. HeartbeatPacket                          — periodic keepalive begins
```

There is **no** `ClientKeyExchange`/`ServerKeyExchange` before first data in a normal pairing. Our earlier experiments that sent `SetOwner` before `ClientDeviceConnect` did not match Windows behavior.

### PromoteConnectionPacket

Real Windows packet carries the hostname (e.g. `DESKTOP-BHSEAP9`). Plaintext ~79 bytes for that hostname length. It uses the bootstrap key and should include ~30 bytes of random padding.

## X25519 / session key derivation

Handshake uses X25519/ECDHE and AES-256-GCM.

Observed cipher suite string:

```text
AECDHE_ECDSA_AES-256-GCM_SHA2-512
```

From decrypted `ClientHelloPacket` and `ServerHelloPacket`, we can extract:

- client X25519 public key
- server X25519 public key
- client serialized X25519 object
- server serialized X25519 object
- session key ID

Derived key model used by current implementation:

```text
secret     = X25519(localPrivateKey, remotePublicKey)
salt       = 0x01 || clientObject || serverObject
sessionKey = KDF(secret, salt, length=32, rounds=1, hash=SHA512)
```

Both sides then use the negotiated session `keyId` for encrypted Marconi frames.

### Session key IDs observed

```text
c88bd2b1f9f0ad11d1a3b7a4794c438000687028f782f739597892e32b383054  (decrypted capture, 2026-05-13)
5e652635031803d8...  (.172 -> .27 pairing, earlier)
15cf2895acb5da44...  (.27 starts search, earlier)
94b3c8f70a4d8b3...   (older .20 <-> .27 capture)
```

These are key IDs (32 bytes), not keys. To obtain the actual AES key, you need endpoint instrumentation or memory extraction.

## Session-level packet schemas (decoded from real captures)

The following schemas were recovered from decrypted session traffic in capture session `c88bd2b1` (`.172:50403 <-> .27:59869`).

### HeartbeatPacket

```text
FARS\x1fHeartbeatPacket
version:          u16 = 0x0001
payload_length:   varint
payload:          33 bytes (0x21)
  field_1:        u64 (monotonic counter, e.g. 0x6a04745f00000000 → little-endian system uptime)
  field_2:        u64 (monotonic counter, e.g. 0x6a04746e00000000 → similar tick)
  padding:        17 zero bytes
```

Example plaintext hex from frame #1:

```text
464152531f4865617274626561745061636b6574000121000000006a04745f000000006a04746e...
  FARS  \x1f  HeartbeatPacket  version=0001  payload_len=21
  payload: 000000006a04745f 000000006a04746e (then 17 zero bytes)
```

Both QWORDs (0x6a04745f, 0x6a04746e) increment every heartbeat. These are likely system uptime / tick counters. Both sides echo their own counters; there is no state machine — purely periodic.

### GlobalDataPacket

```text
FARS!GlobalDataPacket
version:          u16 = 0x0001
payload_length:   varint
hostname:         length-prefixed string (sender's hostname)
object_marker:    03 03 02
object_size:      encoded size of the nested object payload
inner_marker:     u8 = 0x01
inner_length:     encoded size
allocator_length: encoded size
allocator:        ASCII "DefaultAllocator"
inner_body:       nested plaintext FARS body (e.g. SetOwnerPacket)
```

Exact layout from `parseGlobalDataPayloadResult()`:

```text
<host_len> <host>
03 03 02
<object_size>
01
<inner_len>
<allocator_len> "DefaultAllocator"
<inner_fars_body>
```

Contains the sender's hostname and nested plaintext FARS frames. The `SetOwnerPacket` is always found inside a `GlobalDataPacket`, and unlike `DeviceDataPacket`, the nested body here is not separately bootstrap-encrypted.

### SetOwnerPacket (nested inside GlobalDataPacket)

```text
FARS\x1dSetOwnerPacket
version:          u16 = 0x0001
payload_length:   varint
flag:             u8 (0x00 or 0x01)
hostnames:        one or two length-prefixed strings
```

### DeviceDataPacket

```text
FARS!DeviceDataPacket
version:          u16 = 0x0001
payload_length:   varint
serial/identity:  8 bytes (0006b0234c477493)
channel:          u32be
object_marker:    03 03 02
object_size:      encoded size, observed = inner_frame_len + 84
inner_marker:     u8 = 0x01
inner_length:     encoded size
allocator_length: encoded size
allocator:        ASCII "DefaultAllocator"
inner_frame:      nested Marconi frame encrypted with the bootstrap key
tail:             84 bytes, host/context-specific
```

Exact layout from `extractDeviceDataInnerFrameResult()`:

```text
0006b0234c477493
<channel:u32be>
03 03 02
<object_size>
01
<inner_len>
<allocator_len> "DefaultAllocator"
<bootstrap_encrypted_inner_marconi_frame>
<84-byte tail>
```

The body after the header contains a **second layer** of encryption using the bootstrap key. Decrypting that inner frame yields one of: `ClientDeviceConnectPacket`, `ServerDeviceConnectPacket`, `SettingsPacket`, `InitiateFlowPacket`, or `SetCurrentHostPacket`.

### SettingsPacket (nested, bootstrap-key encrypted inside DeviceDataPacket)

Recovered from disassembly and corrected against decrypted captures. The online-state bug on
2026-05-18 was caused by emitting the wrong shape here: 32-bit enabled fields, a duplicated
counter/header layout, and wrong row metadata. Windows accepted the handshake but either crashed
or refused online state after malformed Settings responses.

```text
FARS\x1dSettingsPacket
version:          u16 = 0x0001
payload_length:   varint
serial/identity:  8 bytes (0006b0234c477493)
channel:          u32 (sender Flow channel)
counter:          u32 (increments each settings change, e.g. 0x36e5, 0x36e6, 0x36e7)
layout:           len-prefixed string, usually "horizontal"
state_blob:       22 bytes in all settled 2026-06-06 captures
rows[]:           heterogeneous row variants; see below
```

Observed state blob variants:

```text
keyboard link OFF, linked channels known:
0100010100000006b35b42c457360000000000000000

keyboard link ON, linked channels known:
0100010100010006b35b42c457360000000000000000

placeholder / unknown keyboard-channel variant:
010001010000ffffffffffffffff00000000ffffffff
```

Byte-by-byte interpretation of the 22-byte `state_blob`:

```text
offset  size  example        meaning
0x00    1     01             `on` boolean
0x01    1     00 / 01        `ctrlKey` boolean
0x02    1     00 / 01        `copyPaste` boolean
0x03    1     01             `dragDrop` boolean
0x04    1     00 / 01        `hotCorners` boolean
0x05    1     00 / 01        `keyboardLink` boolean
0x06    4     0006b35b       keyboardId (439131) when known, else ffffffff
0x0a    4     42c45736       keyboardSerialNumber (1120163638) when known, else ffffffff
0x0e    4     00000000       trailing u32 #1; zero in all known-identity and placeholder variants seen so far
0x12    4     00000000       trailing u32 #2; zero in known-identity variants, ffffffff in placeholder variants
```

What is confirmed vs still open:

- Confirmed:
  - bytes `0x00..0x05` match the live Windows Flow XML booleans
    - `on`, `ctrlKey`, `copyPaste`, `dragDrop`, `hotCorners`, `keyboardLink`
  - bytes `0x06..0x09` are `keyboardId`
  - bytes `0x0a..0x0d` are `keyboardSerialNumber`
- Not fully decoded yet:
  - exact meaning of the last two u32s beyond the placeholder vs known-identity distinction

The boolean mapping is backed directly by live Logi Options+ mouse XML on both Windows peers:

```xml
<settings
  on="true"
  ctrlKey="false"
  copyPaste="true"
  dragDrop="true"
  hotCorners="false"
  keyboardLink="true"
  keyboardId="439131"
  keyboardSerialNumber="1120163638">
```

which matches the observed blob prefix exactly:

```text
01 00 01 01 00 01 0006b35b 42c45736
```

Historical stability note:

- Across the older 2026-05-27 captures, `ctrlKey`, `copyPaste`, and `keyboardLink` each toggled as single inner-blob bytes.
- `keyboardId` / `keyboardSerialNumber` stayed fixed.
- The trailing two u32s did not surface as the changing part in those action captures.
- So far, only two trailing forms have been observed:
  - known keyboard identity: `00000000 00000000`
  - placeholder / unknown keyboard-channel view: `00000000 ffffffff`

Observed row variants after the state blob:

```text
compact host-only row:
  hostname:       length-prefixed string
  enabled:        u8

full row:
  channel:        u32be
  keyboardChannel:u32be
  hostname:       length-prefixed string (may be empty)
  enabled:        u8
```

Important corrections from live three-host captures:

- The rows are not always "sender first".
- A `full row` can legally carry an empty hostname (`host_len = 0`, then `enabled = 0x01`).
- `keyboardChannel = ffffffff` is the no-keyboard / placeholder sentinel.
- In three-host linked sessions, the first row can be a compact host-only row, followed by one or more full rows.
- The `state_blob` is 22 bytes, not 23.

Example working two-row payload for `.241` channel 1 and `.27` channel 2:

```text
0006b0234c477493 00000001 <counter>
15 "horizontal"
0100010100000006b35b42c457360000000000000000
00000001 00000001 15 "desktop-pc" 01
00000002 00000002 1d "dinm1H85271XBC" 01
```

Windows local Flow XML mirrors this field as `keyboardChannel`. On `.172`, the mouse config
`flow/devices/438307_1279751315.xml` has `keyboardLink="true"`, `keyboardId="439131"`,
keyboard serial `1120163638`, and peer rows where linked hosts use `keyboardChannel == channel`.
If Linux sends its own row as `ffffffff`, the Windows peer can show Flow online but will not
trigger the linked keyboard on host switch.

For position/unpair operations, the peer rows can contain `--remove-from-flow` as a length-prefixed string instead of a hostname, with additional flag bytes.

### Settled 3-host SettingsPacket examples (`.20`, `.172`, `.56`)

Final stable `.20 <-> .56` / `.172 <-> .56` captures on 2026-06-06 resolved to these exact inner `SettingsPacket` payloads:

1. `.20 -> .56`, counter `0x3dcd`, keyboard link OFF:

```text
0006b0234c477493 00000000 00003dcd
15 "horizontal"
0100010100000006b35b42c457360000000000000000
1f "DESKTOP-6JKCGN0" 01
00000001 00000001 1f "DESKTOP-BHSEAP9" 01
00000002 ffffffff 1d "dinm1H85271XBC" 01
```

2. `.56 -> .20`, counter `0x3dce`, placeholder keyboard-channel view:

```text
0006b0234c477493 00000002 00003dce
15 "horizontal"
010001010000ffffffffffffffff00000000ffffffff
1f "DESKTOP-6JKCGN0" 01
00000001 ffffffff 01 "" 01
00000002 ffffffff 1d "dinm1H85271XBC" 01
```

3. Final settled linked state (`.20 -> .56`, counter `0x3dd1`) with keyboard link ON:

```text
0006b0234c477493 00000000 00003dd1
15 "horizontal"
0100010100010006b35b42c457360000000000000000
1f "DESKTOP-6JKCGN0" 01
00000001 00000001 1f "DESKTOP-BHSEAP9" 01
00000002 ffffffff 1d "dinm1H85271XBC" 01
```

4. `.172 -> .56`, counter `0x3dd0`, same settled three-host topology from channel 1:

```text
0006b0234c477493 00000001 00003dd0
15 "horizontal"
0100010100000006b35b42c457360000000000000000
1f "DESKTOP-6JKCGN0" 01
00000001 00000001 1f "DESKTOP-BHSEAP9" 01
00000002 ffffffff 1d "dinm1H85271XBC" 01
```

These captures confirm that the final three-host steady state is encoded entirely through nested `SettingsPacket` updates inside `DeviceDataPacket`, with no post-bootstrap `GlobalDataPacket` phase on the settled `.56` links.

### Settled 3-host session choreography (`.56`)

Recovered inner packet sequence for the final stable sessions:

#### `.20:50322 <-> .56:59869` (keyId `b01c1266...`)

1. `ClientDeviceConnectPacket` from `.20` (`DESKTOP-6JKCGN0`, channel 0)
2. `ServerDeviceConnectPacket` from `.56` (`dinm1H85271XBC`, channel 2)
3. `SettingsPacket` x7
4. `HeartbeatPacket` every ~15s

#### `.172:54728 <-> .56:59869` (keyId `440d0747...`)

1. `ClientDeviceConnectPacket` from `.172` (`DESKTOP-BHSEAP9`, channel 1)
2. `ServerDeviceConnectPacket` from `.56` (`dinm1H85271XBC`, channel 2)
3. `SettingsPacket` x2
4. `HeartbeatPacket` every ~15s

There were no `GlobalDataPacket`s on either final stable `.56` link after bootstrap.

### InitiateFlowPacket (nested, bootstrap-key encrypted inside DeviceDataPacket)

```text
FARS%InitiateFlowPacket
version:          u16 = 0x0001
payload_length:   varint (= 0x11, 17 bytes)
payload:
  data:           8 bytes (zeros or counter/state, e.g. 00000001 3eae9ef6)
  padding:        9 bytes
```

Observed payloads:

- All zeros (`00000000 00000000`) — used during unpair initiation
- Non-zero counter (`00000001 3eae9ef6`) — used during mouse transition initiation

### SetCurrentHostPacket (nested, bootstrap-key encrypted inside DeviceDataPacket)

```text
FARS)SetCurrentHostPacket
version:          u16 = 0x0001
payload_length:   varint (= 0x09, 9 bytes)
payload:
  host_id:        u32 (0x00000001 or 0x00000002)
```

Host IDs correspond to the peers in the flow session (1 and 2).

## Decrypted action catalog (session c88bd2b1)

### Disable action

**Frame #3** +12.684s, `.27 -> .172`:
- Outer: `FARS!DeviceDataPacket` (605 bytes, plaintext 533)
- Inner (bootstrap-key encrypted): `FARS\x1dSettingsPacket`
- Nested strings: `horizontal`, `DESKTOP-BHSEAP9`, `dinm1H85271XBC`
- Payload: counter `36e5`, `horizontal=1`, flags `01 00 01`, B.W6 timestamp, then peer rows:
  - `DESKTOP-BHSEAP9` → `enabled = ffffffff` (-1 = **disabled**)
  - `dinm1H85271XBC` → (other peer, enabled)

**Key insight:** Disable = `SettingsPacket` where the peer's enabled flag is set to `0xffffffff` (-1).

### Enable action

**Frame #5** +17.374s, `.27 -> .172`:
- Outer: `FARS!DeviceDataPacket` (601 bytes, plaintext 529)
- Inner: `FARS\x1dSettingsPacket`
- Nested strings: `horizontal`, `DESKTOP-BHSEAP9`, `dinm1H85271XBC`
- Payload: nearly identical to disable, but counter is `36e6` and `DESKTOP-BHSEAP9`'s enabled flag is `0x01` (enabled)

**Key insight:** The difference between disable and enable is the `enabled` byte on the target hostname's row changing from `0xffffffff` to `0x01`.

### Mouse peer transition (complete choreography)

**Frame #1** +0.000s, `.172 -> .27`:
- `FARS!GlobalDataPacket` (265 bytes, plaintext 193)
- Contains: hostname `DESKTOP-BHSEAP9`, nested `FARS\x1dSetOwnerPacket` with hostname `DESKTOP-BHSEAP9`
- **Meaning:** "Mouse is leaving this host, I'm taking ownership."

**Frame #2** +7.096s, `.27 -> .172`:
- `HeartbeatPacket` (141 bytes) — normal keepalive in between

**Frame #3** +8.144s, `.172 -> .27`:
- `FARS!DeviceDataPacket` (398 bytes, plaintext 326)
- Contains nested `FARS%InitiateFlowPacket` with payload: `00000001` (version) `3eae9ef6` (counter/id)

**Frame #4** +8.149s, `.27 -> .172`:
- `FARS!DeviceDataPacket` (380 bytes, plaintext 308)
- Contains nested `FARS)SetCurrentHostPacket` with payload: `00000002` (host ID 2)
- Also contains UTF-16 path: `\wekyb3d8bbwe\PhoneExperienceHost.exe` (the Windows app receiving the transition)

**Frame #5** +8.554s, `.27 -> .172`:
- `FARS!GlobalDataPacket` (303 bytes, plaintext 231)
- Contains hostname `dinm1H85271XBC`, nested `FARS\x1dSetOwnerPacket`
- Both hostnames listed: `DESKTOP-BHSEAP9` and `dinm1H85271XBC`
- **Meaning:** "Mouse arrived here, I confirm handoff."

Remaining frames: `HeartbeatPacket`s at ~15s intervals.

**Mouse transition choreography summary:**

1. Source sends `GlobalDataPacket` with `SetOwnerPacket` (claims hostname).
2. ~8 seconds later: `InitiateFlowPacket` from source, `SetCurrentHostPacket` from target (within ~5ms).
3. Target responds with `GlobalDataPacket` with `SetOwnerPacket` (confirms handoff).
4. Both continue heartbeat.

### Peer position change (left ↔ right)

**Frame #3** +0.705s, `.27 -> .172`:
- `FARS!DeviceDataPacket` (606 bytes, plaintext 534)
- Inner: `FARS\x1dSettingsPacket` (bootstrap-key encrypted)
- Strings: `horizontal`, `dinm1H85271XBC`, `DESKTOP-BHSEAP9`, `--remove-from-flow`
- Payload: counter `36e7`, `horizontal=1`, two hostname rows:
  - `dinm1H85271XBC` → `ffffffff` (enabled, channel 1)
  - `DESKTOP-BHSEAP9` → `00000000` (enabled flag 0, channel 0)
- The `--remove-from-flow` string appears, suggesting edge direction is encoded by removing/adding entries.
- The `horizontal` field and hostname order encodes left/right positioning.

### Unpair action (full sequence)

**Frame #2** +3.675s, `.172 -> .27`:
- Outer `FARS!GlobalDataPacket`/`SetOwnerPacket`
- Contains nested `FARS%InitiateFlowPacket` with payload all zeros

**Frame #3** +3.679s, `.27 -> .172`:
- Outer `FARS!DeviceDataPacket`
- Contains nested `FARS)SetCurrentHostPacket` with host ID 2

**Frame #7** +26.188s, `.27 -> .172`:
- `FARS!DeviceDataPacket`
- Contains nested `FARS%InitiateFlowPacket` with payload `00000001 3e391809`

**Frame #8** +26.190s, `.172 -> .27`:
- `FARS!DeviceDataPacket`
- Contains nested `FARS)SetCurrentHostPacket` with host ID 1

**Frame #10** +32.561s, `.27 -> .172`:
- `FARS!DeviceDataPacket`
- Contains nested `FARS\x1dSettingsPacket`
- Strings: `horizontal`, `--remove-from-flow` (appears twice)
- Payload: `horizontal=1`, then two `--remove-from-flow` entries with host IDs 1 and 2

**+32.817s:** `.27` initiates TCP FIN/ACK (teardown)
**+32.819s:** `.172` sends TCP FIN/ACK (teardown)

**Key insight:** Unpairing sends `InitiateFlowPacket`/`SetCurrentHostPacket` exchange first, then a `SettingsPacket` with `--remove-from-flow` entries for both peers, then TCP close.

## Keepalive behavior (confirmed with decrypted captures)

- **Exactly every ~15 seconds**: alternating `HeartbeatPacket` exchange.
- `.27` sends first, `.172` replies within ~2–26ms.
- Both sides echo monotonic counters that increment each interval.
- No UDP activity during stable connection.
- It is not TCP keepalive; it is application-level encrypted traffic on the existing TCP tunnel.

## Implementation notes / lessons learned

### Discovery

- Listen on UDP `59870` and `59871`.
- Official clients use both broadcast and directed packets.
- Directed discovery on `59871` matters.
- Packet padding/random lengths matter enough that too-short packets may be ignored.
- Auto-channel selection matters. Example: if peer advertises channel 1, our daemon should choose a different local channel, commonly 2 or 3.

### TCP outbound (Linux as TCP client)

1. Send valid `ClientHelloPacket` with local host name.
2. Receive/decrypt `ServerHelloPacket` with bootstrap key.
3. Derive first session key using our ephemeral private key and server public key.
4. Send valid `PromoteConnectionPacket` using bootstrap key.
5. Send `DeviceData(ClientDeviceConnect)` first using first session key.
6. Wait for peer `DeviceData(ServerDeviceConnect)`.
7. Wait for peer `DeviceData(SettingsPacket)`.
8. Reply with exactly one corrected `DeviceData(SettingsPacket)` using `counter + 1`.
9. Stay passive for keepalive on `.27`: do not send a proactive outbound `HeartbeatPacket`. Echo peer heartbeats when received.
10. Keep any HID++ `SetCurrentHost`/ChangeHost work off the TCP event loop. Windows expects heartbeat replies on the same connection while switching; if Linux blocks in HID probing for ~10s, Windows closes the tunnel with FIN.
11. Keep the local Flow channel authoritative from HID/saved pairing. Do not auto-bump `.241` because an unrelated test host such as `.172` advertises the same channel.

Do **not** send a Settings x4 burst. On `.27`, the old x4 response crashed Logi Options. After the Settings shape was fixed, Windows still closed the TCP tunnel with FIN immediately after Linux sent its first proactive outbound `HeartbeatPacket`; disabling proactive outbound heartbeat kept the session online.

Do **not** perform synchronous HID switching while handling Flow frames. A later long-run capture showed normal peer heartbeat exchange until Linux blocked in HID++ ChangeHost handling after `SetCurrentHostPacket`; the next peer `HeartbeatPacket` was ACKed by TCP but not echoed by the daemon until after Windows had already sent FIN. The current daemon queues HID ChangeHost asynchronously and suppresses duplicate target switches for 10s.

The daemon must also split keyboard/mouse HID switching into independent per-device workers. A grouped `switchAllDiscoveredHidToChannel()` call can still make the mouse wait behind an unavailable keyboard. Current behavior enumerates Logitech HID paths and launches separate short-timeout `switchDiscoveredHidToChannel(..., onlyPath)` workers per path.

### TCP inbound (Linux as TCP server)

1. Receive `ClientHelloPacket` using bootstrap key.
2. Build/send `ServerHelloPacket` using bootstrap key.
3. Derive first session key from client public key and our private key.
4. Expect `PromoteConnectionPacket` using bootstrap key.
5. Expect session-key `DeviceData(ClientDeviceConnect)`.
6. Respond with `ServerDeviceConnect`, `SettingsPacket`, etc.

### Nested encryption

When processing `DeviceDataPacket` plaintext (after session-key decryption):

1. Locate the nested encrypted frame within the body.
2. Decrypt using the **bootstrap key** (not the session key).
3. Parse the inner FARS packet (`SettingsPacket`, `InitiateFlowPacket`, or `SetCurrentHostPacket`).

When processing `GlobalDataPacket` plaintext (after session-key decryption):

1. The nested `SetOwnerPacket` frames are **plaintext** within the `GlobalDataPacket` body — they are not separately encrypted with the bootstrap key.

### Flow action encoding summary

| Action | Outer packet | Inner packet | Key detail |
|--------|-------------|-------------|------------|
| Disable | DeviceDataPacket | SettingsPacket | Target peer's enabled flag = `0xffffffff` |
| Enable | DeviceDataPacket | SettingsPacket | Target peer's enabled flag = `0x01` |
| Mouse transition | GlobalDataPacket → DeviceDataPacket → DeviceDataPacket → GlobalDataPacket | SetOwnerPacket → InitiateFlowPacket → SetCurrentHostPacket → SetOwnerPacket | Source claims ownership, then initiates flow, target confirms |
| Peer position | DeviceDataPacket | SettingsPacket | `--remove-from-flow` entries encode edge direction |
| Unpair | GlobalDataPacket → DeviceDataPacket → DeviceDataPacket → DeviceDataPacket | InitiateFlowPacket → SetCurrentHostPacket → SettingsPacket | `--remove-from-flow` for both peers, then TCP FIN |
| Heartbeat | HeartbeatPacket | (none) | Monotonic counters, ~15s interval |

## Remaining unknowns

- Exact election rule for TCP initiator vs acceptor.
- Full schemas for `ClientDeviceConnectPacket` / `ServerDeviceConnectPacket` (inner payload structure).
- Whether `ClientKeyExchangePacket`/`ServerKeyExchangePacket` occur later in longer-lived sessions or only for specific tunnel modes.
- Exact semantics of every field in Beacon/Ping beyond the recovered identity/channel/host/force/port fields.
- Clipboard and keyboard packet schemas (not yet captured in decrypted form).
