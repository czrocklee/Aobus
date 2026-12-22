# Playback session persistence

`PlaybackSessionPersistence` (`app/runtime/src/PlaybackSessionPersistence.h`) coordinates
composite capture, validation, deferred restoration, event-driven checkpointing, write
sealing, and library-switch retirement for the `playback-session` group (`schemaVersion: 1`,
defined in [playback session state](../../reference/playback/session-state.md)). It persists
application listening intent (`launchSpec`, `currentTrackId`, URI/ordinal identity,
`anchorIndex`, `elapsed`, `shuffle`, `repeat`, `volume`, and `muted`) and never persists
materialized projection rows, workspace selection, `PreparedNextToken`s, `Engine`
generations, output routes, or decoder state.

## Lifecycle states and coherent capture

All `PlaybackSessionPersistence` operations are confined to the runtime callback executor.

| Lifecycle     | Observation and save admission                                                                                  | Shutdown and retirement transitions                                                                                   |
| ------------- | --------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------- |
| `Dormant`     | No subscriptions or automatic saves; `start`, `restore`, `checkpoint`, or `discard` transitions to `Observing`. | `shutdown()` moves to `Shutdown` without saving; `retireForLibrarySwitch()` removes the group and moves to `Retired`. |
| `Observing`   | Connects succession, snapshot, and library subscriptions; admits natural, debounced, explicit, and exit saves.  | `shutdown()` writes one final checkpoint and moves to `Shutdown`; `sealWrites()` → `WriteSealed`; retire → `Retired`. |
| `WriteSealed` | Permanently disconnects subscriptions and cancels debounce with no store I/O; blocks all future writes.         | `retireForLibrarySwitch()` may still remove the group and enter `Retired`; `shutdown()` moves to `Shutdown` silently. |
| `Retired`     | Group removed, runtime restorable snapshots cleared, and all future saves or rearms permanently blocked.        | Repeated `retireForLibrarySwitch()` and `shutdown()` are no-ops.                                                      |
| `Shutdown`    | Subscriptions and debounce absent; no further saves admitted.                                                   | Repeated `shutdown()` is a no-op; `retireForLibrarySwitch()` returns `InvalidState`.                                  |

Two orthogonal flags refine `Observing`: `_restoring` suppresses checkpoints during
candidate installation, and `_sessionDiscarded` suppresses checkpoints after explicit
discard until a discrete active-session mutation establishes new restorable intent.

Every save synchronously captures coherent succession and transport state on the callback
executor:

- While succession is active, save reads live `launchSpec`, `currentTrackId`, and
  `anchorIndex` alongside transport state.
- After ordinary `clearSequence`, `stop`, exhaustion, or source invalidation removes live
  state, save reads the immutable last-restorable snapshots retained by `PlaybackSuccession`
  and `PlaybackTransport` (`stop` freezes both sides on the same subject before its `Idle`
  checkpoint, so a later shutdown checkpoint writes that frozen pair rather than cleared
  state).
- If cursor and transport snapshots disagree on `currentTrackId`, save fails closed rather
  than combining state from different playback generations.

## Candidate validation, identity check, and deferred restore

### Schema validation and library identity

`PlaybackSessionYamlSchema` validates version `1` structure and semantics before any library
lookup — rejecting schema mismatches, invalid IDs, non-canonical URIs, ordinals outside
`0..99`, overflowing anchors or offsets, unsupported modes or volume,
invalid/duplicate/excess sort terms, and unparseable or uncompilable quick-filter
expressions.

Restore then compares the payload against one read snapshot of the open library, dropping
the session cleanly (`restored = false`, live state untouched) on any identity mismatch:

| Condition                                                                                      | Consequence and rationale                                                                                                                                         |
| ---------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `libraryId != openLibrary.id()`                                                                | Dropped: IDs belong to another library.                                                                                                                           |
| `currentTrackId` resolves to a different `(URI, ordinal)` pair                                 | Dropped: guards against a rolled-back database copy reissuing `TrackId` to an unrelated file ([database reference](../../reference/library/storage/database.md)). |
| `currentTrackId` is absent, while another track holds `(currentTrackUri, currentTrackOrdinal)` | Dropped: the track was recreated under a new ID (such as after YAML backup restore), invalidating the saved anchor and offset.                                    |

Ordinal `0` denotes a whole-file track; nonzero ordinals denote immutable CUE segment
ordinals. Live relinks keep `TrackId` while changing the file URI:
`PlaybackSessionPersistence` caches the library-confirmed `(URI, ordinal)` and refreshes it
— scheduling a debounced save — whenever library commits mutate `currentTrackId` (falling
back to the last confirmed or launch URI if a live library restore removes a still-playing
track).

### Source resolution and candidate normalization

When `sourceListId` exists, `anchorIndex` is clamped to live projection size and resolved
deterministically without consulting shuffle:

| Subject presence in live source                                         | Restored cursor and offset                           |
| ----------------------------------------------------------------------- | ---------------------------------------------------- |
| `currentTrackId` exists and is projected                                | `Bound` at live index; retain saved offset.          |
| `currentTrackId` exists, excluded by filter                             | `Gap` at clamped `anchorIndex`; retain saved offset. |
| `currentTrackId` absent, successor exists at `anchorIndex`              | Promote successor to `Bound`; reset offset to `0`.   |
| `currentTrackId` absent at end, `RepeatMode::All`, non-empty projection | Promote row `0` to `Bound`; reset offset to `0`.     |
| `currentTrackId` absent with no deterministic successor                 | Drop candidate (`restored = false`).                 |

If `sourceListId` was deleted, restore substitutes All Tracks, preserves `sortBy`, clears
quick filter, and succeeds only if `currentTrackId` still exists (retaining offset). If
`sourceListId` exists with an invalid stored smart-list filter (on itself or an ancestor),
restore returns that contextual `FormatRejected` error without installing an empty session.

Offset is clamped against resolved track duration: `offset >= duration > 0` resets to `0`
(including saved endpoint holds), while nonempty `0 ms` segments restore at `0` and play
their frames. All normalizations stay in memory until the next natural or lifecycle
checkpoint.

### Atomic deferred installation

Restore constructs the detached source lease, filter, and live projection without creating a
UI view, then runs inside one synchronous `PlaybackService` command
([application commits](application-commit.md#command-serialization-and-supersession)):

1. Applies `volume` and then `muted` sequentially to the backend; if either fails, restore
   returns that typed `Error` and publishes the actual property state reached without
   attempting fallible rollback or installing the candidate.
2. Installs the deferred `Idle` transport subject (`hasDeferredResume = true`) and offset
   without lower publication, installs the `PlaybackCursorSession`, and publishes one
   combined `PlaybackSnapshot` with a new `PlaybackPositionRevision` and
   `PlaybackOccurrenceId` (recorded immediately as the persistence observation baseline so
   repeated idle restores do not re-save).

Restore never autoplays or opens a native output stream. The first later `Play` or
`PlayPause` that commits a start consumes the deferred token at the restored offset; a
pre-commit open rejection leaves the token armed for retry, whereas a post-commit backend
fault consumes it.

## Checkpoint triggers, discard, write sealing, and retirement

- **Immediate vs debounced checkpoints:** Subject changes, accepted `Final` seeks, and
  transitions to `Paused` or `Idle` write immediately via `ConfigStore::save`
  ([managed files](../persistence/managed-files.md)). Succession restorable-state updates,
  volume/mute changes, and live current-track relinks schedule a 1-second trailing
  cancellable task on `async::Runtime` returning via a stop-token-checked executor hop.
  Elapsed clock progress, anchor-preserving projection churn, source invalidation alone,
  `PreparedNextToken` changes, and shuffle candidates/history never trigger saves. Automatic
  save errors are logged without background retry; explicit `savePlaybackSession()` returns
  typed errors.
- **`discardRestorableSession()`:** Atomically removes `playback-session` from
  `ConfigStore`; only on success does it clear runtime last-restorable snapshots and latch
  `_sessionDiscarded`, leaving active playback uninterrupted.
- **`sealWrites()`:** Enters `WriteSealed` without I/O when a desktop successor's
  selected-root settings commit fails — disconnecting subscriptions and blocking all future
  saves while leaving stored payloads and runtime snapshots untouched.
- **`retireForLibrarySwitch()`:** Idempotent in `Retired` and rejected with `InvalidState`
  while `_restoring` or after `Shutdown`. Atomically removes `playback-session` (leaving
  live state intact on store failure so callers can abort the switch and retry), then enters
  `Retired`, disconnects subscriptions, cancels debounce, clears runtime restorable
  snapshots, and permanently blocks all subsequent saves including `shutdown()`.

## Store topology and session lifecycle

| Frontend | `playback-session` store                                                                            | Normal exit and library-switch sequence                                                                                                                                                                                                                                       |
| -------- | --------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| GTK      | Global application config ([application config](../../reference/persistence/application-config.md)) | Normal exit checkpoints then calls `stop()`. Library switch checkpoints, removes global group via `retireForLibrarySwitch()`, tears down parent, and starts successor dormant until root is durable.                                                                          |
| WinUI    | Global `windows-playback.yaml`                                                                      | Restores before controller binding; exit and library switch follow the same global checkpoint/retire/dormant-successor contract as GTK.                                                                                                                                       |
| TUI      | Workspace `ConfigStore`                                                                             | Starts observation and restores after workspace attachment before entering the event loop; logs any explicit pre-`stop()` checkpoint error and continues teardown.                                                                                                            |
| AppKit   | Per-library `appkit-workspace.yaml` under active database directory                                 | Restores before native binding. Normal exit detaches native consumers and relies on `AppRuntimeOwner::shutdown()`'s final `Observing` save. Library switch retires only the old library's store and starts the target dormant without reading any prior target-library group. |

Exact process-restart and in-process switch choreography belongs to
[desktop library lifecycle](../desktop-library-lifecycle.md) and
[interactive session lifecycle](../session-lifecycle.md).

## Related documents

- [Playback](README.md)
- [Application commits](application-commit.md)
- [Succession cursor](cursor.md)
- [Persistence](../persistence/README.md)
- [Managed files](../persistence/managed-files.md)
- [Interactive session lifecycle](../session-lifecycle.md)
- [Desktop library lifecycle](../desktop-library-lifecycle.md)
- [Playback session state reference](../../reference/playback/session-state.md)
- [Application config reference](../../reference/persistence/application-config.md)
