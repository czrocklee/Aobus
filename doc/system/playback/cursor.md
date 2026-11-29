---
id: playback.cursor
---

# Playback succession cursor

## Scope

This specification defines current application-level track succession over a runtime-owned live projection.
It owns launch capture, cursor and anchor behavior, next/previous resolution, repeat and shuffle policy, source invalidation, prepared-next correlation, recovery walking, and frontend-neutral succession observations.

Playback ownership and execution domains belong to the [playback architecture](README.md).
Ordered source membership belongs to [track sources](../library/track-source.md), projection delta production belongs to the [track-list projection](../library/track-list-projection.md), presentation ordering belongs to [track-list presentation](../presentation/track-presentation.md), and persisted payload and restore behavior belong to [playback session persistence](session-persistence.md).
The public application boundary coordinates commits without replacing the succession behavior owned here.

## Code boundary

This contract belongs to the **application runtime** layer in the [system architecture](../overview.md) and refines the succession authority in the [playback architecture](README.md).
Its public snapshot and command values live in [`app/include/ao/rt/playback/`](../../../app/include/ao/rt/playback), while the `PlaybackSuccession` owner and its implementation live entirely under [`app/runtime/playback/`](../../../app/runtime/playback).
It consumes `ViewService`, source leases, live projections, library reads, and the private application-transport collaboration surface; it does not depend on UIModel, frontend types, or Core audio policy.

## Terminology

- **Launch spec** is the captured source list, quick-filter expression, and sort order for one playback conversation.
- **Session projection** is the detached live projection owned by that conversation.
- **Current subject** is the valid `TrackId` identifying the audio that is already present, even when that track no longer belongs to the projection.
- **Bound anchor** means the current subject is present at the anchor index.
- **Gap anchor** means the current subject is absent and the anchor index denotes the successor position that remains after removal or filtering.
- **Prepared commitment** correlates one best-effort application successor with an audio lookahead token and its independently maintained anchor.
- **Semantic tuple** is `(source state, current TrackId, has-next, has-previous, resolved successor)`.
- **Terminal succession** means no further source-derived track may be chosen; it does not by itself erase the already-current audio subject.

## Invariants

- The live list governs succession, never the present: membership and order changes do not interrupt, stop, or restart audio that is already current.
- Frontends launch with view and track identities only and never provide an ordered queue or visible-row snapshot.
- One active session owns one source lease and one detached live projection; it owns no second materialized succession vector.
- The launch spec remains fixed for the session, while committed library changes continue to update its projection.
- An active cursor always has a valid current `TrackId`.
- While the source is Live, the anchor index remains in `[0, projection size]`; Bound is strictly below the size and Gap may equal it.
- A complete projection batch is reconciled before cursor state, prepared commitments, or observers see its result.
- Source invalidation is terminal for that source identity; a deleted list id is never allocated again, so nothing revives the session.
- Prepared tokens, audio item ids, cancellation generations, projection positions, and library identities retain separate meanings.
- Cursor and service mutation runs on the runtime callback executor; lower audio callbacks marshal there before changing succession state.

## State model

The public succession state has three source states:

| State       | Cursor/session meaning                                                                                                | Command authority                                                                             |
| ----------- | --------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------- |
| Inactive    | No active cursor session; current and source identities are invalid. Shuffle and repeat preferences remain available. | Succession commands are no-ops.                                                               |
| Live        | The session projection and cursor are valid succession authority.                                                     | Commands use repeat, shuffle, history, and anchor policy.                                     |
| Invalidated | The source identity was deleted; the current subject and frozen anchor remain observable.                             | No projection or shuffle state may be consulted; only current-track restart remains possible. |

An explicit `clear()` transitions an active succession session to Inactive, disarms lookahead, and preserves a last-restorable cursor snapshot.
It does not stop audio that is already playing.
Terminal exhaustion or unrecoverable sequence failure instead stops transport and then transitions succession to Inactive.

### Live anchor states

While the source is Live, Bound and Gap form an independent anchor axis:

| Anchor | Identity relation                               | Successor position                           |
| ------ | ----------------------------------------------- | -------------------------------------------- |
| Bound  | `currentTrackId` is present at `anchorIndex`.   | Sequential next begins at `anchorIndex + 1`. |
| Gap    | `currentTrackId` is absent from the projection. | Sequential next begins at `anchorIndex`.     |

The current library record may disappear while its decoded audio remains current.
That changes a Bound cursor to Gap without changing the current subject.
An empty Live projection is Gap at zero.

## Commands and transitions

### Launch

`playFromView(viewId, startTrackId)` captures one coherent launch description from `ViewService`.
The captured spec contains the exact source list id, quick-filter expression, and effective `sortBy` order. That order is a flat sequence of `TrackSortTerm`s derived from a header override, including disc-number expansion when the clicked column's sort key is track number. The display-column identity is not stored. Grouping, visible fields, redundant fields, preset id, base `sortBy`, and other display state do not become succession context. The detached projection therefore does not follow grouped section order: a grouping-column override that leaves the table's sections in place can still reverse those keys in playback.
An empty sort preserves source order, including the effective saved rank exposed by `ListOrderSource`.

Changing or destroying the originating view after launch does not alter the session.
Changing its filter or presentation affects only a later launch.
Library edits continue to affect the session through its own source lease and projection.

Launch resolution is strict:

- `kAllTracksListId` resolves the permanent virtual All Tracks source.
- Every other list id must resolve that exact list; launch never substitutes All Tracks.
- The view, source, filter, start track, and resolved playback request must all be valid.
- The start track must occur in the captured projection.

Launch prepares the source lease, filter, projection, anchor, and audio request before replacing the accepted session.
Failure before transport accepts the new start leaves the preceding succession and transport state unchanged.
After acceptance, the new session is authoritative and later asynchronous playback failure follows the recovery rules below.

Restore constructs the same launch spec and detached session chain without claiming a view identity.
Its candidate normalization and installation order belong to [playback session persistence](session-persistence.md).

### Projection-batch reconciliation

The cursor consumes the sequential range coordinates, singleton reset, and terminal invalidation batches defined by the [track-list projection](../library/track-list-projection.md).
Projection deltas carry ranges rather than track identities, so the cursor transforms the working anchor by range and reconciles the final identity with `indexOf(currentTrackId)` after the complete batch.

For insertion of `[start, start + count)`:

- Bound advances by `count` when `start <= anchorIndex`.
- Gap advances by `count` only when `start < anchorIndex`; insertion exactly at the gap becomes the next content.

For removal of `[start, end)`:

- when `end <= anchorIndex`, the anchor moves left by `count`;
- when `start <= anchorIndex < end`, the anchor collapses to `start`, and Bound becomes Gap;
- a range strictly after the anchor has no effect.

Update ranges have no positional effect.
After all ranges, identity wins: a present current subject becomes Bound at its actual index; otherwise it remains Gap and clamps to the final size.
A remove-plus-insert move can therefore return directly to Bound without publishing an intermediate Gap.

Reset skips range transformation.
It binds to the current subject when present and otherwise retains a Gap at `min(previous anchor, final size)`.

### Resolution precedence

Policy precedence is:

1. Source invalidation disables every source-derived result.
2. Previous restarts the current track when elapsed time is strictly greater than three seconds.
3. Repeat-one decides forward succession.
4. Shuffle decides forward succession and history-backed previous.
5. Sequential anchor policy decides the remaining commands.

Natural advance and manual next use the same forward resolution, except when
succession is [walking past tracks that ended before playback started](#failure-and-cancellation).
When no forward successor exists, either command takes the terminal stop path; `hasNext` remains false before that command.
Previous is different: when neither restart nor a predecessor exists, it is a no-op and does not stop playback.

### Live sequential and repeat behavior

- Repeat-one resolves forward succession to the current subject without consulting projection membership, including a Gap or empty Live projection.
- Sequential next resolves Bound to `anchorIndex + 1` and Gap to `anchorIndex`.
- Repeat-all wraps forward to row zero only when the projection is non-empty.
- Sequential previous resolves to `anchorIndex - 1` when the anchor is greater than zero.
- Repeat-all wraps previous to the last projected row only when the projection is non-empty.
- Repeat-all never turns an empty projection into a successor.
- `hasNext` and `hasPrevious` report the exact availability implied by these rules and the current restart policy.

The previous restart threshold is strict: exactly 3000 ms remains unavailable and elapsed time greater than 3000 ms enables restart.
A final seek updates restart eligibility from the requested position even while `Buffering`. No deadline runs while the playback clock is held, including when resuming or reopening an output leaves the current track `Buffering`. When that occurrence reaches `Playing`, succession checks live elapsed time and arms one deadline if the threshold has not yet been crossed.
Pause, current-track change, session replacement, and shutdown also reschedule or cancel the deadline.
The deadline returns through a cancellation-checked callback-executor hop, so an obsolete task cannot change availability; a separate synchronization revision detects only synchronous reentrancy from availability publication.

### Source invalidation

`ProjectionSourceInvalidated` changes Live to Invalidated, clears shuffle history and its sticky candidate, and asks transport to disarm prepared-next.
The current audio continues.
The frozen anchor remains available for a coherent session snapshot but is no longer succession authority.

While Invalidated:

- `hasNext` is false and no resolved successor exists;
- natural end and manual next stop transport and finish the sequence, regardless of repeat mode;
- previous restarts the current subject only after the elapsed threshold and is otherwise a no-op;
- pause, resume, seek, and output control remain transport operations;
- recoverable track failure never walks the stale projection;
- no command queries the projection or shuffle history.

Runtime shutdown may destroy the graph without publishing a user-visible invalidation.

### Shuffle

Shuffle forward selection is random and memoryless across accepted transitions, but its pending candidate is sticky while it remains eligible.
Unrelated projection changes do not reroll it.
Departure, a relevant repeat/shuffle mode change, and explicit invalidation can change it.
[Failure recovery](#failure-and-cancellation) can also reroll it; a cancelled, superseded, or stale lookahead completion cannot.

A Bound current is excluded from the forward candidate set; a Gap current excludes nothing.
When no alternative exists, repeat-all may select the sole projected Bound current.
Otherwise an empty candidate set has no successor.

The transient history records the actual navigation path:

- every successful transition to a different track pushes the track being left, including sequential previous;
- restart, same-track replay, and history-backed previous do not push;
- history previous pops until it finds a projected entry different from the current subject;
- an entry that fails to start remains discarded, and the failure walk continues in the history direction;
- `hasPrevious` scans for an eligible entry without mutating history;
- repeat-all never synthesizes history;
- history retains at most the newest 64 entries and clears on source invalidation.

Turning shuffle off resumes sequential navigation from the continuously maintained current anchor.
No-repeat-until-cycle-complete is not current policy.

### Prepared next

Prepared next is a best-effort audio commitment, not a transaction with live membership.
Every active or retired commitment carries a nonzero opaque token, an issuance generation, a successor `TrackId`, and its own Bound or Gap anchor.
Projection batches maintain each commitment independently with the same anchor rules as the current subject.

The resolved successor determines which track may be prepared, but a successor can remain resolved without an active commitment.
Succession reconciles lookahead when the successor changes and after projection updates.
Unless replacement is forced, it keeps the active commitment if its `TrackId` still matches the resolved successor.
It keeps an in-flight preparation only while the original task is pending, the successor remains eligible for the current playback occurrence, and the freshly resolved request matches the captured request, including its Now Playing fields.
A cancelled task cannot supply a commitment, even if the successor is unchanged.
Output-device changes and Final seeks may replace lookahead even when the successor `TrackId` is unchanged.

Replacement and cancellation follow proof rather than timing assumptions:

- an exact disarm acknowledgement removes that token immediately;
- an unacknowledged replaced token becomes retired because its transition may already be queued; a later failure for that token cannot disarm its replacement;
- a cancellation barrier removes only commitments whose issuance generation it proves unreachable;
- an exact active or retired winner supplies its maintained anchor and closes the whole competing-token window;
- an unknown non-null token is stale and must not be reclassified as an explicit start.

PlaybackSuccession is the production owner of preparation and clears or
invalidates its active commitment before arming a replacement. The synchronous
`PlaybackTransport` preparation seam remains private to runtime-focused tests
and the callback-executor domain; invoking it while an active token remains is
a caller precondition violation, not a recoverable transport state conflict.

An explicit start has no prepared token.
While Live, it anchors by current projection identity or by the clamped preceding gap.
While Invalidated, it may update only the current subject and leaves the frozen anchor non-authoritative.

Invalidation retires an unacknowledged prepared token.
If that already-started transition wins the race, its track becomes current and may play out, but the cursor remains Invalidated and prepares no further successor.

### Clear and mode changes

`clear()` removes succession authority without stopping present transport.
`tryMoveNext()`, `tryMovePrevious()`, and `clear()` are no-ops when no session is active.
Public observer reentrancy is serialized by the owning `PlaybackService` commit boundary rather than rejected by succession.

Shuffle and repeat preferences exist even while Inactive and are inherited by the next launch.
Setting a mode to its current value is a no-op.
An actual mode change invalidates or replaces the sticky/prepared forward candidate as needed and publishes its dedicated mode event.
Paired shuffle/repeat changes settle both values before resolving the successor, invalidating a live sticky candidate once without choosing a candidate for an intermediate mode.
Lookahead preparation and public snapshot publication use the final pair; setting both modes to their current values is a no-op.

## Failure and cancellation

Launch failures are atomic before acceptance as described above.
Expected missing view, source, projected start, invalid transient filter, inherited stored source-expression error, missing library record, and audio preparation errors return recoverable failures.
A stored source-expression error retains its contextual `FormatRejected` diagnostic rather than being collapsed into an empty-source `NotFound` result.
The same rule applies to fresh launch and persisted-session restoration; restore does not install an empty projection as a successful cursor.

Navigation and recoverable current-track open/decode failure walk candidates in the requested direction against the latest live projection.
Each candidate is resolved immediately before its attempt.
Shuffle-forward failure excludes attempted candidates before rerolling; shuffle-previous failure continues through popped history rather than falling through to sequential previous.

Before a token is installed, a lookahead staging failure may silently reroll
and try another eligible candidate when shuffle determines the successor.
Each shuffle lookahead retry chain allows at most three preparation attempts
and excludes candidates that failed staging within that chain.
An unavailable output or released stream can prevent admission without the
candidate having failed. Cancellation, supersession, and `Conflict` completion
clear only matching pending preparation state and never reroll. Acceptance and
completion carry a weak reference to the pending lookahead object and may
mutate succession only while that exact object remains current.

After installation, a recoverable `Decode` failure for the active prepared
token on the still-current predecessor occurrence drops the commitment without
interrupting the predecessor or counting toward the current-track recovery limit
or grouped skip report. Succession does not prepare that track again with the
same effective `audio::PlaybackInput` during that occurrence. Display-only
metadata changes, lookahead refreshes, and seeks within the occurrence do not
clear this suppression. It does not carry over to a different input (for
example, after relinking) or a new predecessor occurrence. The suppression
applies only to lookahead: natural EOF and explicit play still follow their
normal start paths. If the prepared track has already become current when its
decode fails, the failure follows current-track recovery instead.

An armed `Decode` failure can continue the same shuffle retry chain. If a
search in that chain finds no eligible alternative, succession keeps the
current foreground candidate. In a new chain with only staging failures, an
unsuccessful search leaves the next shuffle resolution free to redraw, even
if an earlier chain left an input suppressed.

Three consecutive unplayable candidates terminate transport and succession.
The terminal report counts all three failures. The grouped skip report includes
all three if the third candidate's start request is rejected, but only the first
two if the third failure arrives after acceptance as `TrackOpen` or `Decode`.
An accepted explicit launch begins a fresh streak; a correlated final-setup
failure counts toward the new streak. Manual Next and Previous reset the streak
before resolving navigation in an active session.

If a failure notification observer requests Next or clears the sequence, the
[command boundary](application-commit.md#admission-and-execution) keeps that
command from taking effect until recovery or the terminal stop settles.

If the streak contains no recoverable `Decode` failure correlated to the
activated current source, a successful automatic start resets the streak and
its skip grouping, even when transport announcements are suppressed. A backend
open or start acceptance alone does not reset the streak. During automatic
recovery, an accepted candidate whose final decoder setup fails retains its
current-track identity and cancellation proof. The correlated `TrackOpen`
failure counts toward that streak.

Once such a `Decode` failure enters the streak, automatic recovery starts
preserve the failure count and grouped skip report whether they start the same
track or a different one. Intervening open failures count toward the same limit.
A `Decode` failure counts whether or not PCM has rendered. Even with repeat
off, succession stops before the fourth track if each of the first three plays
partway and then fails to decode.

A candidate that reaches clean EOF before playback starts neither counts as a
failure nor breaks the `Decode` streak. When a launch or navigation request at
offset zero ends this way, succession looks for an eligible track whose current
playback input has not already ended this way during the walk. Sequential and
shuffle playback can try another track; Repeat One permits only the current
track. Relinking that track to another file makes it eligible again; changing
only its title does not. If no eligible input remains,
succession stops and reports the sequence finished once, not a failure limit.
A new explicit play can retry the track. Normal playback ends this no-progress
walk. Neither a zero elapsed reading, a seek to the endpoint, nor resuming a
deferred track establishes that it had no PCM.

When a candidate plays and completes naturally, including at a prepared advance,
succession clears the failure count and grouped skip report before resolving
the next successor. No minimum elapsed playback time is required. An accepted
[Final seek to the endpoint while Playing](application-commit.md#quick-mutations-and-external-settlement)
follows this same natural-end path; a preview or rejected stale seek does not.

A [pending output request](application-commit.md#snapshot-borrowing-and-output-intent)
that interrupts the current track, or a Final seek to its endpoint while Paused,
releases the decoder and holds the track for explicit resume. This ends the
`Decode` streak even if the track was already Paused when the output was
selected. A later reopen does not inherit the streak, even if final setup fails.
A device-list change alone does not establish a hold. Seeking within the open
track, pausing and resuming it, or switching to an available output without
interrupting the occurrence does not by itself reset the streak.

A current-track failure after source invalidation, or any non-recoverable
device or route failure, stops without a recovery walk.

Stopping, explicit session replacement, and cancellation barriers retire prepared correlations according to their proof generation.
Queued callbacks from a replaced session cannot become explicit succession transitions.

## Persistence and versioning

The launch spec, current subject, anchor index, shuffle mode, and repeat mode are durable listening intent.
Prepared commitments, source validity, projection rows, sticky shuffle candidates, navigation history, and audio generations are transient and are never serialized.

An active session supplies its live cursor snapshot.
Before clear, stop, exhaustion, or invalidation removes succession authority, the runtime captures an immutable last-restorable cursor snapshot.
Composite persistence rejects a cursor/transport current-subject mismatch instead of combining different playback generations.

The restore matrix and event-driven save timing belong to [playback session persistence](session-persistence.md); exact fields and schema compatibility belong to the [session-state reference](../../reference/playback/session-state.md).
Application coordination and persistence installation belong to the `PlaybackService` commit boundary; cursor policy remains in succession.

## Frontend observations

Internal `PlaybackSuccessionState` exposes source state, current and source identities, next/previous availability, resolved successor, and modes without exposing projection rows or prepared tokens.

`onChanged` publishes synchronously on the callback executor only when the semantic tuple changes.
Anchor movement, membership churn, or preparation replacement that leaves the tuple unchanged is not a semantic event.
Source invalidation, current-track transition, successor change, and crossing the previous-restart threshold publish only when they change that tuple.

Shuffle and repeat have dedicated events for actual mode changes because a mode can change without changing the semantic tuple.
No-op commands publish neither semantic nor mode events.
Observers are observational and do not choose succession policy.

## Implementation map

- [`PlaybackSuccession.h`](../../../app/runtime/playback/PlaybackSuccession.h) defines the internal succession owner, state, commands, and subscriptions; [`PlaybackSnapshot.h`](../../../app/include/ao/rt/playback/PlaybackSnapshot.h) defines its public read-only projection.
- [`PlaybackLaunchSpec.h`](../../../app/include/ao/rt/PlaybackLaunchSpec.h) defines captured launch context.
- [`PlaybackSuccession.cpp`](../../../app/runtime/playback/PlaybackSuccession.cpp) coordinates launch, commands, failure walking, transport collaboration, and internal publication.
- [`PlaybackCursor`](../../../app/runtime/playback/PlaybackCursor.h) owns the pure source/anchor/mode state machine and semantic tuple.
- [`PlaybackCursorSession`](../../../app/runtime/playback/PlaybackCursorSession.h) owns the lease, detached projection, cursor policy, and observation lifetime.
- [`ProjectionAnchor`](../../../app/runtime/playback/ProjectionAnchor.h), [`ShuffleHistory`](../../../app/runtime/playback/ShuffleHistory.h), [`PreparedNextRegistry`](../../../app/runtime/playback/PreparedNextRegistry.h), and [`PlaybackRestartDeadline`](../../../app/runtime/playback/PlaybackRestartDeadline.h) own the focused policy mechanisms.

## Test map

- [`PlaybackCursorModelTest.cpp`](../../../test/runtime/playback/PlaybackCursorModelTest.cpp) proves state precedence, semantic/restorable mutation effects, paired-mode reconciliation without intermediate shuffle selection, complete-batch observation, and model-based anchor invariants.
- [`ProjectionAnchorTest.cpp`](../../../test/runtime/playback/ProjectionAnchorTest.cpp) proves insertion/removal boundaries, move reconciliation, reset, empty gaps, and range invariants.
- [`ShuffleHistoryTest.cpp`](../../../test/runtime/playback/ShuffleHistoryTest.cpp) proves sticky candidates, eligibility, path history, failed-pop behavior, invalidation, and the 64-entry bound.
- [`PreparedNextRegistryTest.cpp`](../../../test/runtime/playback/PreparedNextRegistryTest.cpp) proves active/retired replacement, independent anchors, exact disarm, winner resolution, invalidation races, and cancellation barriers.
- [`PlaybackTransportTokenTest.cpp`](../../../test/runtime/PlaybackTransportTokenTest.cpp) protects the runtime-private synchronous token seam, while the `duplicate-prepared-next` runtime fatal-probe scenario under [`test/fatal/`](../../../test/fatal) — executed by the application suite's probe child — proves uncleared replacement aborts as a caller precondition.
- [`PlaybackRestartDeadlineTest.cpp`](../../../test/runtime/playback/PlaybackRestartDeadlineTest.cpp) proves the strict threshold, replacement and owner-destruction cancellation after callback queueing, synchronous reentrancy, pause/resume/seek control, session replacement, and shutdown.
- [`PlaybackSessionTest.cpp`](../../../test/runtime/PlaybackSessionTest.cpp) proves persisted session behavior and that a contextual invalid stored source expression rejects cursor construction before playback.
- [`PlaybackSuccessionLaunchTest.cpp`](../../../test/runtime/PlaybackSuccessionLaunchTest.cpp)
  proves launch atomicity and detached view context;
  [`PlaybackSuccessionProjectionTest.cpp`](../../../test/runtime/PlaybackSuccessionProjectionTest.cpp)
  proves live membership and repeat behavior;
  [`PlaybackSuccessionAdvanceTest.cpp`](../../../test/runtime/PlaybackSuccessionAdvanceTest.cpp)
  proves prepared transitions.
- [`PlaybackSuccessionPreparedFailureTest.cpp`](../../../test/runtime/PlaybackSuccessionPreparedFailureTest.cpp)
  checks suppression across an in-track Final seek, foreground starts, and a
  new predecessor occurrence.
  [`PlaybackPreparedAlternativeTest.cpp`](../../../test/runtime/PlaybackPreparedAlternativeTest.cpp)
  checks shuffle exhaustion and the distinction between relinking and changing a title.
- [`PlaybackSuccessionEmptyTrackTest.cpp`](../../../test/runtime/PlaybackSuccessionEmptyTrackTest.cpp)
  checks normal completion, explicit retry, and reaching a playable successor
  after empty tracks. [`PlaybackEmptyProjectionTest.cpp`](../../../test/runtime/PlaybackEmptyProjectionTest.cpp)
  covers relinking a visited track and admitting a newly eligible row.
- [`PlaybackSuccessionFailureTest.cpp`](../../../test/runtime/PlaybackSuccessionFailureTest.cpp)
  protects failure walking, recovery limits, grouped skip reporting, and
  internal observations. The [application commit tests](application-commit.md#test-map)
  cover command ordering across recovery and public snapshot projection.
- Source and projection suites linked from their owning specifications prove the ordered live input contract consumed here.

## Related documents

- [Playback architecture](README.md)
- [Track sources](../library/track-source.md)
- [Track-list projection](../library/track-list-projection.md)
- [Track-list presentation](../presentation/track-presentation.md)
- [List model reference](../../reference/library/model/list.md)
- [Track presentation preset reference](../../reference/presentation/track-preset.md)
- [Playback session persistence](session-persistence.md)
- [Playback session state reference](../../reference/playback/session-state.md)
