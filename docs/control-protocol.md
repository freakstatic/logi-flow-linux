# Daemon control protocol

The daemon listens on `127.0.0.1:59900` by default and accepts newline-terminated commands:

```text
<verb> [key=value | key]...\n
```

Replies start with `ok` or `error`. Local acceptance does not guarantee remote confirmation.

## Commands

| Command | Purpose |
| --- | --- |
| `status` | Read daemon, peer, ownership, and clipboard metadata. |
| `scan [timeout-ms=3000] [passive] [debug]` | Collect LAN broadcast discoveries (1–30000 ms). |
| `advertise [ms=30000] [peer=ADDR] [add] \| stop` | Open a pairing/reconnect window, add a peer, or stop advertising. |
| `switch [left\|right] [pos=0.55] [no-hid] [hid-dry-run]` | Request a host switch (`hid-index=N`, `hid-timeout-ms=N`, `request-id=N`). |
| `peer-place left\|right` | Update a ready peer's horizontal placement. |
| `clipboard ...` *(alias: `clip`)* | Publish, pull, or acknowledge clipboard transfers (see below). |
| `device ...` / `reload-devices` | Manage saved mouse/keyboard devices (`refresh-devices` aliases reload). |
| `service-enable` / `service-disable` | Pause or resume local Flow switching (`enable`/`disable`, `flow-enable`/`flow-disable`). |
| `peer-enable` / `peer-disable` | Toggle a peer's enabled state. |
| `unpair` | Queue native removal of a peer and delete its local pairing record. |

### Peer selection (multi-peer)

The daemon supports up to two remote peers. Pass `peer-id=<ID>` (and `connection=<N>` from `status`
for switching and clipboard commands) to target a specific peer. Commands without a selector are
accepted only when a single peer is unambiguous.

## Status fields

`status` returns a single `key=value` line (`protocolVersion=2 capabilities=multi-peer`):

- **Top-level**: `connected`, `ready`, `paired`, `advertising`, `pairing`, `advertiseRemainingMs`,
  `flowEnabled`, `flowChannel`, `flowSlot`, `flowOwnerKnown`, `flowOwnerHostHex`, `flowOwnerOs`,
  `flowMouseLocal`, `daemonInstance`, `selectedPeerId`, `peerCount`.
- **In-flight coordination**: `handoffPeerId`, `handoffConnection`, `handoffRequestId`,
  `handoffPending`, `settingsConflict`, `pairingPeerId`, `removalPending`.
- **Per-peer (`peerN.*`)**: `id`, `host`, `hostHex`, `address`, `channel`, `paired`, `connected`,
  `ready`, `enabled`, `connection`, `horizontalSide`, `sessionFrames`, `sessionKeyId`,
  `clipboardPending`, `clipboardId`, `clipboardFormat`, `peerFlow.*`, `ackRequestId`.

`connected=1 ready=0` means the tunnel is not yet finalized; reading `status` never consumes
pending clipboard data.

## Clipboard IPC

| Command | Purpose |
| --- | --- |
| `clipboard format=text hex=<utf8-hex>` | Advertise text clipboard data to the peer. |
| `clipboard format=file file-hex=<utf8-hex> ...` | Advertise one or more regular files. |
| `clipboard pull` | Read pending remote clipboard metadata. |
| `clipboard pull text-offset=<N> length=<N>` | Read a UTF-8 text chunk. |
| `clipboard pull file-index=<N> offset=<N> length=<N>` | Read a file chunk. |
| `clipboard ack clipboardId=<ID>` | Acknowledge after receiving/applying the full transfer. |

Limits: **256 KiB** max pull chunk, **128 files / 64 MiB** total file selection, ~**1 MiB** UTF-8
text within the **2 MiB** control-line cap. Folders, symlinks, and rich formats are not supported.
