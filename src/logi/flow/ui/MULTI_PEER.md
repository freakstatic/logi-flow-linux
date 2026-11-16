# Multi-peer UI/control integration

The UI requires `protocolVersion=2 capabilities=multi-peer`, a nonempty
`daemonInstance`, and an indexed table with zero to two distinct stable peer IDs.
An incomplete/ambiguous v2 table is rejected. `selectedPeerId` affects neither
placement nor clipboard routing. Top-level fields remain a legacy singleton view.
An old/unsupported service reporting multiple peers cannot authorize unscoped
switching, peer changes, removal, or clipboard transfer.

Each peer owns a card widget, independent readiness/session facts and a placement
stored under `flow/peerPlacements/<hex-encoded-stable-id>`. One side cannot belong
to two computers. A global legacy preference migrates only when there is exactly
one identifiable peer. Offline and disabled assignments remain reserved; they
never route to another ready computer. Card context menus provide keyboard
placement and targeted enable/disable. Add computer offers explicit discovery
and validated manual IPv4 entry without replacing trust.

The one in-flight handoff pins daemon instance, peer ID, connection generation,
request ID and layout generation. A destination/session/request-matching ACK
is required; incoming return movements use the actual source's placement.
Placement edits wait for an outstanding handoff to return.

## Clipboard API

There is still **one** `ClipboardController` and desktop clipboard backend.

- `setMultiPeerMode(true)` disables continuous local-copy uploads.
- `setTarget(ClipboardPeerStatus)` pins an authorized handoff source/destination;
  unrelated `observeStatus` calls cannot change it.
- `publishForHandoff(target, completion)` reads the current authoritative local
  selection, advertises only to that target, then invokes completion. The UI
  revalidates the whole handoff before sending `switch`. An unavailable read or
  unsupported/remote-owned selection advertises nothing. A new local selection
  during the upload is serialized before completing the handoff.
- `clearTarget()` cancels target-generation authority without deleting active
  clipboard source files. Every request, chunk and ACK includes `peer-id` and
  `connection`; incoming metadata/chunks also include `clipboardId`.

The daemon must accept a **targeted preparatory clipboard advertisement** before
`switch`, retaining it on that peer/session and delivering it only through the
same destination's handoff. This is not a `select-peer` side effect or broadcast.
Upload completion means control acceptance, not remote delivery. The subsequent
switch uses `switch peer-id=… connection=… request-id=… direction=… pos=…`.
Source signatures survive target changes so a remote desktop selection cannot
be automatically relayed from A to B. Local data/paths are never logged.

Indexed event fields are `peerN.peerFlow.*` and `peerN.ackRequestId`
(`peerN.peerFlow.ackRequestId` is also accepted). Cursors are keyed by daemon
instance + stable peer ID + connection generation. New/recovered sessions are
baselined rather than replaying historical events.
`targetedPeerCommand(status, action, id)` is the pure per-card command policy
used by the widgets and regression tests; it never selects a fallback peer.

Specific-computer removal in the agreed v2 service uses native Flow Settings,
preserving the surviving peer. Its command is `unpair peer-id=… connection=…`
for connected targets, or `unpair peer-id=…` for offline targets. The service
completes the reply after the native grace interval and durable persistence:
`ok peer removed peer-id=… remoteConfirmed=0 recipients=…`. The UI explicitly
does not claim remote application/confirmation; offline computers may retain
old settings. At least one established connection must be available to carry
the native update. There is no local-forget fallback. `handoffPending` and
`removalPending` pause capture in the existing consent session and block new
handoffs until the operation completes.

## Pointer consent/session

`PortalEdgeDetector::configureSides(sides, layoutGeneration)` supports at most
two distinct sides in the same consented pointer-only session and one screen
zone. Private helper `CONFIG <generation> <comma-separated-sides-or->` replaces
barriers only while disabled. Generation-specific barrier IDs are validated on
both sides of the helper boundary. Replacement/Disable is bounded; stale edges,
unknown IDs, permission loss and cleanup failures never authorize switching.
Layout changes do not spawn helpers or repeat consent. Return/ownership guards,
release-before-edge dispatch and separate clipboard-before-pointer startup
approval remain in place. No native vertical wire encoding is changed.
If a Flow connection changes during a handoff, the old request is discarded.
An active pointer approval is kept, but switching stays suspended until a
ready edge and a confirmed local mouse are available. The first boundary
crossing after recovery releases a guard without switching; actual permission
loss still requires manual approval.

Regression coverage uses synthetic status, injected clipboard access, a fake
helper and a private D-Bus/libeis server. It does not establish real three-host
interoperability or use live devices or real desktop permissions.
