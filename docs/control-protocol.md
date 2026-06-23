# Control Protocol

The Linux daemon exposes a local TCP control socket on `127.0.0.1:59900` by default.

The protocol is line-based:

```text
<verb> [key=value | key]...\n
```

Responses start with `ok` or `error`.

## Supported Commands

- `status`
- `advertise`
- `scan`
- `switch`
- `clipboard`
- `unpair`
- `disable`
- `enable`
- `reload-devices`

## Status Fields

The `status` reply is a flat key/value line. Common fields include:

- `connected`
- `paired`
- `advertising`
- `pairing`
- `advertiseRemainingMs`
- `peer`
- `peerAddress`
- `peerChannel`
- `enabled`
- `flowChannel`
- `flowSlot`
- `sessionFrames`
- `sessionKeyId`
- `clipboardPending`
- `clipboardSeq`
- `clipboardFormat`

Flow-switch related status may also include:

- `peerFlow.seq`
- `peerFlow.direction`
- `peerFlow.position`
- `peerFlow.ackSeq`
- `peerFlow.ackTarget`

## Clipboard Commands

Examples:

```bash
./build/logi-flow-cli clipboard "hello"
./build/logi-flow-cli clipboard --hex 68656c6c6f
printf 'hello' | ./build/logi-flow-cli clipboard
./build/logi-flow-cli clipboard --pull
```

Behavior:

- send:
  - stores local clipboard data in daemon state
  - if a Flow session is active, sends `ClipboardUpdatePacket`
  - waits for the peer to request the payload with `GetFormatDataPacket`
  - replies with `FormatDataPacket` only after that request
- pull:
  - returns pending remote clipboard data cached by the daemon
  - clears the pending remote clipboard state after a successful pull

Current implementation supports plain-text clipboard transfer. Rich formats and file clipboard packets are not implemented yet.
