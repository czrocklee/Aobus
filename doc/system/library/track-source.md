---
id: library.track-source
---

# Track sources

## Scope

This specification defines the observable ordered-membership and incremental-update contracts of track sources.
It owns leases, source identity, saved-List expression and rank composition, source edit algebra, cache rebinding, and invalidation.

Projection behavior belongs to the [track-list](track-list-projection.md) and [track-detail](track-detail-projection.md) specifications.
Changeset production belongs to [library change publication](change-publication.md).

## Code boundary

This contract belongs to the **application runtime** layer in the [system architecture](../overview.md).
Its public boundary is `app/include/ao/rt/source/`, its implementation is `app/runtime/source/`, and it may consume `ao::rt::library` values and core library/query facilities without depending on projections, UIModel, or frontends.

## Terminology

- **Source order** is the ordered `TrackId` sequence exposed by one `TrackSource`.
- **Regular batch** is an ordered sequence of remove, insert, and update ranges.
- **Reset** installs a complete replacement state.
- **Invalidation** is the terminal semantic end of a source identity.
- **Lease** is the non-null shared ownership handle that pins a source and its dependency graph.
- **Raw order** is one saved List's persisted unique `orderTrackIds` sequence, including hidden ranks.
- **Effective List order** is matching ranked members followed by matching unranked members in filtered-parent order.

## Invariants

- Every published regular batch transforms the subscriber's preceding sequence into the source's already-installed final sequence.
- Range coordinates are sequential: each operation is interpreted in the state produced by preceding operations in the batch.
- Reset and invalidation are singleton batch kinds and never mix with regular edits.
- Invalid or duplicate identities in a unique source state are programmer errors.
- Invalidation publishes at most once; destruction or cache teardown alone is not semantic invalidation.
- A lease pins the exact source identity and every upstream dependency needed for its subscription lifetime.
- A List expression determines membership and a saved order determines rank; neither field selects a persisted List kind.
- An empty List expression is the identity predicate `true`.

## Source kinds

### All tracks

The all-tracks source contains every stored track id in its canonical source order.
It consumes committed track insertions, deletions, and metadata updates and publishes one sequential batch per changeset.
Mixed changesets combine collection edits and surviving metadata updates in that batch; update ranges address the final sequence after removals and insertions.
A metadata-only changeset resolves each updated id by binary search in the sorted order, bounding publication work by the changeset rather than the source size.
Synchronous consumers therefore evaluate changed and inserted tracks together without an intermediate collection-only notification.
Changesets with no effective track edits publish no batch.
Runtime factories construct it only after `MusicLibrary::open()` has validated every persisted Track pair and required dictionary reference.
They complete one initial full reload before exposing `CoreRuntime` or `AppRuntime`, so consumers never observe an empty or partial bootstrap followed by repair.

### Saved Lists

Every saved List uses one fixed pipeline:

```text
parent source
  -> SmartListSource(local expression)
  -> ListOrderSource(raw order)
  -> CachedListSource stable shell
```

`SmartListSource` preserves the stable subsequence of parent order that matches the local expression.
An empty expression matches all upstream tracks.
An invalid expression exposes empty membership and an expression error without invalidating sibling sources.
The error identifies the saved List whose stored expression failed.
A child whose own expression is valid but whose parent chain contains that failure also exposes empty membership and propagates the originating parent error unchanged.
`TrackSourceCache::orderableTrackIds` returns a saved List's effective sequence only when its source is live and has no source error, and otherwise fails as `InvalidState`.
Moving, resetting, and forgetting hidden positions bind to that sequence, so none runs against the empty membership of a failed expression, where forgetting hidden positions would forget every saved position.
Removing Tracks from a List and deleting a Track or List drop only the ranks of the tracks they name, and YAML restore writes the payload's order; none of them binds to that sequence.

For filtered membership `M` and raw order `R`, `ListOrderSource` exposes:

```text
ranked   = [id in R where id is in M]
unranked = [id in M where id is not in R]
effective = ranked followed by unranked
```

An id in `R` but not `M` remains a hidden rank.
If it later re-enters membership, it returns according to its position in `R`.
New matching ids enter the unranked tail in filtered-parent order.
A parent reorder changes only unranked-tail order; ranked members keep raw-order precedence.

Exact raw-order scripts are applied without a reset fallback.
A move uses descending removals followed by one insertion.
A change affecting only hidden ranks updates raw order without publishing an effective source batch.
A reset clears the overlay and restores filtered-parent order.

Expression syntax and per-track truth belong to the [predicate language](../../reference/query/predicate-language.md) and [predicate evaluation](../query/predicate-evaluation.md) contracts.

`SmartListEvaluator` reads and combines the plans' access profiles through the query API without inspecting their bytecode. It maps the combined requirement for each batch to one physical TrackStore mode: `NoTrackData` and `HotOnly` use `Hot`, `ColdOnly` uses `Cold`, and `HotAndCold` uses `Both`.
`NoTrackData` still uses the least expensive concrete row side because source traversal and point updates must confirm Track existence, while the predicate itself reads no Track fields and TrackStore has no no-row mode.
For a metadata-only batch, the evaluator reads and evaluates only the touched tracks, derives membership edits against the installed buckets, and installs every bucket's final state before publishing any one bucket.
Structural insert, remove, and move batches retain the general rebuild path.
On full membership rebuilds (initial evaluation, expression reloads, and upstream resets), an evaluator given a parallel `ChunkRunner` (from `Runtime::chunkRunner()`) may split the upstream scan into contiguous chunks with [`ChunkRunner::runChunks`](../execution/README.md#worker-pool); each chunk evaluates with its own read transaction, reader, dictionary cache, bindings, and evaluator, and chunk members are concatenated in upstream order, so partitioned results match a serial scan against an unchanged committed snapshot; the [worker-pool contract](../execution/README.md#worker-pool) covers commits that land during the split.
Membership transitions are published as one atomic batch after the final state is installed.

### Ad-hoc filters

`TrackSourceCache` acquires ad-hoc smart sources by `SourceSpec`, consisting of a base list and expression.
Equal specs share one weak-cached source identity while leased.
Before creating a new ad-hoc source, the cache removes every expired weak entry, including entries for unrelated specs; live identities remain shared and untouched.
An ad-hoc source reports its own expression error first; when its expression is valid, it propagates any error from its saved-List base source.

## Cache and dependency behavior

The cache owns all-tracks, List source shells, expression evaluators, rank overlays, and List dependency links.
Cached list identities are stable shells that can rebind an updated implementation.
The cache retains each acquired list identity until that list is deleted or the cache is destroyed.
Ad-hoc filtered sources are weak-cached and may be rebuilt after their last lease is released.

A list definition update may rebind its implementation while preserving the shell identity.
Deleting a list invalidates its source and dependent chain terminally.
A deleted list id is never allocated again, so an invalidated lease never revives.

For each committed library changeset the cache applies deletions, raw order changes, List definition upserts, and track metadata changes in the order required to expose one coherent derived result.
Reentrant mutations are rejected while the cache applies a committed revision.
Only refresh requests discovered during that application are queued and drained afterward, so observers never see a half-rebound graph.
After the cache applies the revision as the publication replica, live views recompute source errors from their retained leases.
Repairing an invalid saved ancestor therefore clears the contextual error in every affected descendant view without rebuilding that view.

## Edit algebra

`delta::RegularTrackEditScript` is the dependency-neutral remove/insert/update representation shared by library changes, sources, and projections.
`TrackSourceDelta` is a variant of that regular script, `SourceReset`, or `SourceInvalidated`; reset and invalidation remain singleton alternatives.

`IndexedTrackSequence` applies update-only scripts and a bounded small structural script in place, then repairs the affected index suffix once after the final sequence is installed.
A larger multi-range script uses the linear edit reducer and rebuilds the index once, preserving O(n + k) work instead of repeatedly shifting and reindexing the remaining sequence.
Malformed coordinates, empty ranges, divergent reducer state, and a final sequence inconsistent with the installed source are fail-fast programming errors rather than recoverable cache-healing events.

## Failure and lifetime

Expected query compilation failures remain recoverable at their owning boundary.
Stored expression failures remain application source state rather than library-integrity faults: views expose the contextual error with an empty projection, playback launch returns it as `FormatRejected`, and a mutation that must interpret a stored parent expression returns contextual `FormatRejected` before committing any change.
Library read failures are exceptional and are not translated while consuming a source update.
Source handlers are ordinary callables; the owning signal emission diagnoses and aborts an escaping exception.
Delta-shape and internal-mirror violations use fail-fast contracts.

The cache is the library's [change-publication replica](change-publication.md).
It applies each committed revision before phase-two observers run. The publication owner contains replica exceptions
and treats an escape as fatal rather than exposing a recoverable replica transaction.
Invalidation clears each source snapshot before publishing its terminal event, so an outstanding lease cannot read old size or ids.

Source delivery is synchronous on the callback side.
A handler may release any lease during delivery, including the publishing source's own last lease or a sibling's, even during terminal delivery.
A new live subscription starts at the source snapshot visible when it connects. It does not receive a pending batch for that snapshot, even if an earlier sibling's callback connects it before the batch is published.
During nested delivery, a regular edit whose predecessor an observer missed is delivered to that observer as a reset to the latest snapshot. The observer does not receive the superseded batch afterward.

The smart-list evaluator installs every changed sibling before notifying any of them. It skips retired or superseded publications and keeps retired buckets alive until the outermost delivery returns.
On upstream invalidation, all smart lists sharing that upstream become terminal and clear their membership before the first sibling callback. A late subscription to any of those lists receives the terminal event immediately.
This consistency point covers siblings, not a graph-wide transaction: an order overlay, saved-list shell, or projection observes invalidation when its own upstream notifies it.
Destroying the cache or evaluator from inside a delivery remains unsupported.
Subscriptions release before their source or changes owner; source destruction disconnects subscribers but is not itself a semantic invalidation event.

## Implementation map

- [`TrackSource.h`](../../../app/include/ao/rt/source/TrackSource.h), [`TrackSourceDelta.h`](../../../app/include/ao/rt/source/TrackSourceDelta.h), and [`TrackSourceLease.h`](../../../app/include/ao/rt/source/TrackSourceLease.h) define source identity and batches.
- [`TrackSourceCache.h`](../../../app/include/ao/rt/source/TrackSourceCache.h) exposes acquisition and error lookup while its PImpl owns cache and dependency composition.
- [`CachedListSource.h`](../../../app/runtime/source/CachedListSource.h) retains stable saved-List identity and resolves local or inherited source errors.
- Source-private [`SmartListSource.h`](../../../app/runtime/source/SmartListSource.h), [`SmartListEvaluator.h`](../../../app/runtime/source/SmartListEvaluator.h), [`IndexedTrackSequence.h`](../../../app/runtime/source/IndexedTrackSequence.h), and [`ListOrderSource.h`](../../../app/runtime/source/ListOrderSource.h) own expression membership, indexed updates, and rank-overlay behavior.

## Test map

- [`TrackSourcePublicationTest.cpp`](../../../test/runtime/source/TrackSourcePublicationTest.cpp) proves one mixed commit publishes one final all-tracks batch and smart membership transition before phase-two observers and command completion.
- [`TrackSourceCachePublicationLifetimeTest.cpp`](../../../test/runtime/source/TrackSourceCachePublicationLifetimeTest.cpp) proves that a handler may release its own or a sibling's last lease, retire a whole evaluator bucket, or acquire a new sibling during update-only, structural, reset, and invalidation publication without stale batches or use-after-free.
- [`TrackSourceCacheTest.cpp`](../../../test/runtime/source/TrackSourceCacheTest.cpp) proves cache identity, expired ad-hoc pruning, dependency composition, contextual propagation of an invalid stored ancestor expression through saved and ad-hoc sources with empty membership, and that orderable track ids refuse a failed or invalidated source while a valid empty one succeeds.
- Source tests under [`test/runtime/source/`](../../../test/runtime/source) prove in-place indexed edits, update-only smart-list membership transitions, edit validation, leases, expression membership, ranked/unranked order, hidden-rank recovery, reentrancy, and mutation-storm equivalence.

## Related documents

- [Library architecture](structure.md)
- [Track expression architecture](../query/README.md)
- [Predicate evaluation](../query/predicate-evaluation.md)
- [Predicate language](../../reference/query/predicate-language.md)
- [Library change publication](change-publication.md)
- [Track-list projection](track-list-projection.md)
- [Playback architecture](../playback/README.md)
