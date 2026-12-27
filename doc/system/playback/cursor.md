# Playback succession cursor

`PlaybackSuccession` and `PlaybackCursorSession` (`app/runtime/src/playback/`) own live-list
track succession over a detached `TrackListProjection`
([sources and projections](../library/sources-and-projections.md)). Frontends launch
playback with view and track identities rather than materialized queues, and live membership
or sort changes govern future transitions without interrupting, stopping, or restarting
audio that is already current.

## Source states and live anchors

Every succession and cursor mutation runs on the runtime callback executor. One active
`PlaybackCursorSession` pins one `TrackSourceLease` and owns one detached
`TrackListProjection` with no duplicate row vector; while active, `currentTrackId` is always
valid.

| Source state  | Session authority                                                                                          | Command behavior                                                                      |
| ------------- | ---------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------- |
| `Inactive`    | No active cursor session; `currentTrackId` and `sourceListId` are invalid; `shuffle` and `repeat` persist. | `tryMoveNext()`, `tryMovePrevious()`, and `clear()` are no-ops.                       |
| `Live`        | Session projection and cursor anchor are authoritative.                                                    | Uses repeat, shuffle, history, and Bound/Gap anchor rules.                            |
| `Invalidated` | Source list was deleted; `currentTrackId` and frozen `anchorIndex` remain observable.                      | Never consults projection or shuffle state; only `> 3000 ms` current restart applies. |

`clear()` transitions an active session to `Inactive`, disarms lookahead, and retains an
immutable last-restorable cursor snapshot without stopping active transport. Terminal
exhaustion or unrecoverable sequence failure stops transport first and then transitions
succession to `Inactive`.

While `Live`, the cursor maintains `anchorIndex` in `[0, projectionSize]` along an
independent Bound/Gap axis:

| Anchor  | Identity relation                                   | Sequential forward target |
| ------- | --------------------------------------------------- | ------------------------- |
| `Bound` | `currentTrackId` is at `anchorIndex < size`.        | `anchorIndex + 1`         |
| `Gap`   | `currentTrackId` is absent (`anchorIndex <= size`). | `anchorIndex`             |

Deleting or filtering out the playing track converts `Bound` to `Gap` without changing the
active audio subject; an empty `Live` projection is `Gap` at `0`.

Complete `TrackListProjectionDeltaBatch` updates are reconciled before cursor policy,
`PreparedNextRegistry`, or observers inspect state:

- **Insertion `[start, start + count)`:** `Bound` advances by `count` when
  `start <= anchorIndex`; `Gap` advances by `count` only when `start < anchorIndex`, so rows
  inserted at `anchorIndex` become the immediate successor.
- **Removal `[start, end)`:** Shifts left by `count` when `end <= anchorIndex`, collapses to
  `Gap` at `start` when `start <= anchorIndex < end`, and leaves `anchorIndex` unchanged
  when `start > anchorIndex`.
- **Update ranges:** No positional change.
- **Batch tie-break and reset:** After range math, `indexOf(currentTrackId)` rebinds `Bound`
  at its live index when present or clamps `Gap` to `[0, finalSize]` (a remove-plus-insert
  move settles directly to `Bound` without intermediate `Gap`). Singleton reset skips range
  transforms, binding `currentTrackId` if present or clamping `Gap` to
  `min(previousAnchor, finalSize)`.

## Launch capture and flat sequence order

`playFromView(viewId, startTrackId)` captures a fixed `PlaybackLaunchSpec` from
`ViewService`: the exact source `ListId`, quick-filter expression, and effective `sortBy` as
a flat sequence of `TrackSortTerm`s (including disc-number expansion when a header override
sorts by track number, or source/saved-rank order when empty;
[track browsing](../presentation/track-browsing.md)). Grouping, visible/redundant fields,
preset id, and column identity are excluded — a grouping-column override that leaves visual
sections intact can reverse flat playback order. Closing or modifying the originating view
after launch never alters the active session.

Launch resolution is strict and atomic before acceptance:

- `kAllTracksListId` resolves the virtual All Tracks source; every other `ListId` must
  resolve that exact list without substituting All Tracks.
- View, source, quick filter, `startTrackId` membership in the captured projection, and the
  resolved playback request must all succeed before replacing the active session.
- Invalid stored smart-list filter expressions preserve their contextual `FormatRejected`
  error on both fresh launch and session restore rather than collapsing to `NotFound` or
  installing an empty cursor.

## Resolution precedence, repeat, and shuffle

Commands evaluate rules in strict order:

1. **`Invalidated` source:** Disables every source-derived transition.
2. **Previous restart (`> 3000 ms`):** `Previous` restarts `currentTrackId` when live
   elapsed time is strictly greater than `3000 ms` (`3000 ms` exact does not restart).
3. **`RepeatMode::One`:** Resolves forward succession to `currentTrackId` without consulting
   projection membership, including `Gap` or an empty `Live` projection.
4. **`ShuffleMode::On`:** Governs forward candidate selection and history-backed `Previous`.
5. **Sequential anchor:** Forward resolves `Bound` to `anchorIndex + 1` and `Gap` to
   `anchorIndex`; `Previous` resolves to `anchorIndex - 1` when `anchorIndex > 0`.
   `RepeatMode::All` wraps forward to `0` and backward to `size - 1` only when `size > 0`.

When no forward successor exists (`hasNext == false`), natural end and manual `Next` stop
transport and finish the sequence; `Previous` with neither restart eligibility nor a
predecessor is a no-op.

`PlaybackRestartDeadline` updates restart availability immediately on accepted `Final` seeks
(including while `Buffering`), arms a timer only while `Playing` below the `3000 ms`
threshold, cancels or reschedules on `Paused`, `Buffering`, subject/session replacement, or
shutdown, and hops back via a cancellation-checked executor task.

### Shuffle and navigation history

Forward shuffle is random and memoryless across accepted transitions (no cycle-exhaustion
rule), keeping a sticky pending candidate while eligible across unrelated projection churn.
Departure, relevant mode changes, invalidation, and failure rerolls replace it. `Bound`
excludes `currentTrackId` unless it is the sole projected row under `RepeatMode::All`; `Gap`
excludes nothing. Turning shuffle off resumes sequential navigation from the continuously
maintained anchor.

`ShuffleHistory` retains at most the newest 64 entries:

- Every accepted transition to a different track pushes the departed track (including
  sequential `Previous`); restarts, same-track replays, and history-backed `Previous` never
  push.
- History `Previous` pops until it finds a projected row distinct from `currentTrackId`
  (`hasPrevious` scans without mutating; `RepeatMode::All` never synthesizes history).
  Failed pops stay discarded while recovery continues backward through history.

`shuffle` and `repeat` preferences persist while `Inactive` and seed the next launch.
When either preference changes, a `Live` cursor reconciles its anchor by track identity
before resolving navigation: its track may have moved while a pending start was preparing.
`setPlaybackMode` settles both values before resolving the successor once. It emits
dedicated mode events only on actual change, while `onChanged` fires synchronously only when
`(sourceState, currentTrackId, hasNext, hasPrevious, optResolvedSuccessor)` changes.

## Source invalidation

A deleted `ListId` is never reallocated, making `ProjectionSourceInvalidated` terminal for
that session: it switches `Live` to `Invalidated`, clears shuffle history and sticky
candidates, and disarms lookahead while leaving current audio uninterrupted and freezing
`anchorIndex` for session snapshots. While `Invalidated`, `hasNext` is `false`, natural end
and manual `Next` stop transport regardless of repeat mode, `Previous` only restarts past
`3000 ms`, failure recovery never walks the stale projection, and neither projection nor
history is consulted.

## PreparedNextToken correlation

`PreparedNextRegistry` manages best-effort audio lookahead commitments independently of live
membership. Each active or retired commitment holds a nonzero `PreparedNextToken`, audio
issuance generation, `TrackId`, and its own `ProjectionAnchor` updated by projection batches
alongside `currentTrackId`.

- Succession keeps an active commitment across projection updates when its `TrackId` matches
  the resolved successor (unless an output switch or `Final` seek forces replacement), and
  keeps an in-flight `Player::prepareNextAsync` task only while pending for the current
  occurrence with an identical `PlaybackRequest` (including Now Playing fields).
- Exact disarm acknowledgement drops that commitment immediately; unacknowledged replaced or
  invalidated tokens become retired so a late failure cannot disarm a newer replacement. If
  an already-spliced retired token wins after source invalidation, its track becomes current
  and plays out while the cursor remains `Invalidated` and arms no further successor.
- `PreparedCancellationBarrier` drops only commitments from strictly older audio
  generations. Resolving a known active or retired winner adopts its maintained anchor and
  closes the competing-token window; unknown nonzero tokens are ignored as stale. Arming a
  new token while an active slot remains uncleared aborts as a caller precondition fault.

## Recovery walking

Navigation and recoverable foreground `TrackOpen` or `Decode` failures walk candidates in
the requested direction against the latest live projection (excluding failed forward shuffle
draws; continuing through popped shuffle history without falling back to sequential
`Previous`). Source-invalidated failures and non-recoverable `RouteActivation` / `DeviceLost`
faults stop immediately without walking.

- **Lookahead failures:** Before token installation, shuffle staging failures silently
  reroll up to three attempts per chain while excluding failed candidates (unready outputs,
  cancellations, supersessions, and `Conflict` completions never reroll, and weak
  pending-object guards block stale mutations). After installation, a recoverable `Decode`
  failure on the active prepared token drops the commitment without interrupting the
  foreground track or counting toward foreground limits, suppressing lookahead
  re-preparation of that `(TrackId, PlaybackInput)` for the current predecessor occurrence
  (continuing the shuffle retry chain when eligible; cleared on relink or new occurrence,
  with natural EOF and explicit play unaffected).
- **Three-failure bound and `Decode` streak:** Three consecutive unplayable foreground
  candidates stop transport and transition succession to `Inactive` (grouped skip
  notifications include all three on synchronous rejection, or the first two when the third
  arrives post-acceptance as `TrackOpen` / `Decode`). Accepted explicit launches begin a
  fresh streak, and manual `Next` / `Previous` reset it in an active session. An automatic
  start resets the streak only when no current-source `Decode` failure has entered it; once
  a foreground `Decode` failure enters, automatic starts carry the count across partial
  playback and intervening `TrackOpen` failures until natural completion (including prepared
  advance or Playing endpoint `Final` seek), a pending-output hold, or a Paused endpoint
  hold resets it.
- **Zero-PCM walk (`endedWithoutPcm`):** Clean EOF during initial zero-offset preroll
  neither counts as a failure nor clears an active `Decode` streak. Launch or navigation at
  offset zero walks unvisited `(TrackId, PlaybackInput)` candidates (`RepeatMode::One`
  permits only `currentTrackId`; relinking re-admits a track), stopping once with a
  sequence-finished notice if none yield PCM.

Before `clear()`, stop, exhaustion, or invalidation retires live authority, succession
captures an immutable restorable snapshot (`launchSpec`, `currentTrackId`, `anchorIndex`,
`shuffle`, `repeat`) consumed by [session persistence](session-persistence.md)
([format reference](../../reference/playback/session-state.md)).

## Related documents

- [Playback](README.md)
- [Application commits](application-commit.md)
- [Audio execution](audio-execution.md)
- [Sources and projections](../library/sources-and-projections.md)
- [Track browsing](../presentation/track-browsing.md)
- [List model reference](../../reference/library/model/list.md)
- [Track preset reference](../../reference/presentation/track-preset.md)
- [Session persistence](session-persistence.md)
- [Playback session state reference](../../reference/playback/session-state.md)
