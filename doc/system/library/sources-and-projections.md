# Library sources and projections

`TrackSourceCache`, `TrackSource`, `TrackListProjection`, and `TrackDetailProjection` (`app/runtime/include/ao/rt/source/`, `projection/`) turn committed `MusicLibrary` state and `LibraryChanges` revisions into leased ordered `TrackId` sequences, grouped/sorted table rows, and aggregated Inspector/Properties snapshots.
Storage and publication sequencing belong to [library structure](structure.md) and [mutation and publication](mutation-and-publication.md); predicate compilation belongs to [query evaluation](../query-evaluation.md), and presentation sort/group specs belong to [track browsing](../presentation/track-browsing.md).

## `TrackSource` leases and source kinds

A `TrackSource` exposes a unique ordered `TrackId` sequence (`size()`, `trackIdAt()`, `indexOf()`, `state()`) and synchronous `TrackSourceDelta` batches. Callers acquire a non-null `TrackSourceLease` from `TrackSourceCache`, which pins the target source and every upstream dependency for the lease's lifetime.

### All Tracks, Saved Lists, and Ad-hoc filters

- **All Tracks:** Constructed after `MusicLibrary::open()` admission and populated before `CoreRuntime` is returned. Consumes committed track insertions, deletions, and metadata mutations in one sequential batch per revision (binary-searching sorted IDs on metadata-only commits so work scales with the changeset rather than library size, and omitting empty batches).
- **Saved Lists (`CachedListSource`):** Every saved List composes one uniform pipeline without persisted List kinds:

  ```text
  parent TrackSource
    -> SmartListSource (local filter expression; empty = true)
    -> ListOrderSource (persisted unique orderTrackIds raw rank)
    -> CachedListSource (stable shell retained until List deletion)
  ```

  For filtered membership `M` (preserving upstream relative order) and persisted raw order `R`, `ListOrderSource` exposes `[id in R where id in M]` followed by `[id in M where id not in R]`. IDs in `R` outside `M` remain hidden ranks and reclaim their relative rank if they re-enter `M`; parent reorders affect only the unranked tail, and raw-order edits touching only hidden ranks emit no source batch.

- **Expression errors and `orderableTrackIds`:** A saved List whose stored filter fails compilation exposes empty membership and an error naming the failing List (propagating unchanged to valid descendants) without invalidating sibling Lists. `TrackSourceCache::orderableTrackIds(lease)` succeeds only when the source is `Live` with no source error (`InvalidState` otherwise), preventing saved-order commands such as `forgetHiddenListOrderAsync` from wiping ranks against an empty error state.
- **Ad-hoc filters (`SourceSpec{baseListId, filterExpression}`):** Weak-cached by equal `SourceSpec` while leased (pruning all expired weak entries before creating a new ad-hoc source). Reports its own filter error first, otherwise propagating any base-List source error.

### Checking membership without opening a source

`LibrarySnapshot::selectionListCounts` evaluates only the selected track IDs, using the same read transaction for the List definitions and track records. Each result counts the tracks that pass the parent chain and the subset that also pass the local filter. A missing List or invalid ancestor filter makes that result unavailable, not an empty match. The Playlist chooser uses these counts for nested destinations and `selectionTagCounts` for root Playlists. Neither operation loads a browsing source or subscribes to future changes.

When a user opens a saved List, the cache reads uncached ancestor definitions in one transaction and builds sources parent first. A cache hit needs no new reader.

### Incremental source evaluation, edit algebra, and reentrancy

`TrackSourceCache` is the runtime's single bound `LibraryChanges` replica: for each revision it applies deletions, raw-order edits, List upserts (rebinding `CachedListSource` shells in place while invalidating deleted List shells and descendants terminally — deleted `ListId`s are never reissued), and track mutations before phase-two observers run.

- **`SmartListEvaluator` batching and partitioned scans:** Combines compiled plans' `AccessProfile`s (`NoTrackData` and `HotOnly` -> `Hot`, `ColdOnly` -> `Cold`, `HotAndCold` -> `Both`). Metadata-only upstream batches read and evaluate only touched tracks and install all sibling buckets' final snapshots before notifying any subscriber; structural upstream batches rebuild cleanly. On full membership rebuilds (initial load, expression reloads, and upstream resets), an evaluator supplied with a parallel `ChunkRunner` ([execution](../execution.md)) may split upstream ranges across worker chunks — each with its own read transaction, reader, bindings, and evaluator — and concatenate results in upstream order.
- **Sequential edit scripts (`delta::RegularTrackEditScript`):** `TrackSourceDelta` is either a `RegularTrackEditScript` (sequential remove/insert/update ranges interpreted against the state left by preceding operations in the batch), singleton `SourceReset`, or singleton `SourceInvalidated` (which clears snapshot contents before firing at most once). `IndexedTrackSequence` applies update-only and small structural scripts in place with one suffix reindex, switching to a linear reducer and single index rebuild on larger multi-range scripts; malformed coordinates or divergent state fail fast.
- **Nested delivery and lease release:** Source callbacks run synchronously on the callback executor and may release any `TrackSourceLease` — including the publishing source's or a sibling's last lease — during regular or terminal delivery (`SmartListEvaluator` keeps retired buckets alive until the outermost delivery unwinds). New subscriptions start at the current snapshot without receiving an already-pending batch, and nested regular edits whose predecessor an observer missed coalesce into a `SourceReset` to the latest snapshot.

## `TrackListProjection` rows, groups, and deltas

`TrackListProjection` combines one `TrackSourceLease` with a `TrackPresentationSpec` and optional `TextOrderingPolicy` to maintain rows, `TrackId` lookup indexes, and `TrackGroupSectionSnapshot` spans ([track preset](../../reference/presentation/track-preset.md), [track-field catalog](../../reference/library/model/track-field.md); transient playback and preview consumers pass `kInvalidViewId` at `ViewService` so detached projections never join view-keyed observation):

- **Visibility and sequential delta invariants:** Every batch publishes only after final rows, lookup indexes, and group sections are installed. Regular `TrackListProjectionDeltaBatch` sequences emit non-overlapping `ProjectionRemoveRange`s in descending start order, then ascending `ProjectionInsertRange`s, then ascending `ProjectionUpdateRange`s (so insert and update coordinates match final row indices). `ProjectionReset` and `ProjectionSourceInvalidated` are singleton batches.
- **Stable sort, derived text keys, and locale replacement:** An empty effective presentation sort (`effectiveSortBy()`, which includes `optColumnSort`) preserves exact source order; non-empty sorts break ties by current source order across both full and incremental merges. Group headings derive a locale-independent caseless identity key, an article-adjusted group-order key, and (when `TextOrderingPolicy` is present) a binary-comparable locale sort key interned before sorting so comparators never invoke ICU directly (flat unsorted views manufacture no ordering keys). Live `setTextOrderingPolicy` updates rebuild open `ViewService` projections with shared policy ownership and emit `ProjectionReset`, while leaving detached [playback](../playback/README.md) projections on the policy captured at their construction.
- **Partitioned full rebuilds:** When constructed with a parallel `ChunkRunner` ([execution](../execution.md)), full rebuilds (including arena rebases and snapshot-mismatch resets, whereas incremental edit replay remains serial) split into one contiguous chunk per runnable thread, but no more than `4` chunks or one per `2,048` rows (`4,096` when an unsorted, ungrouped view needs no sort keys or headings), staying serial below two chunks. Each chunk opens its own read transaction, arena shard (counted toward the arena rebase baseline), and dictionary-key cache (`TextOrderingPolicy` implementations must therefore support concurrent key derivation into distinct outputs); on full rebuilds and key-reusing `setPresentation()` re-sorts, active comparators also sort each chunk on the thread that runs it, merge pairs of sorted chunks through the `ChunkRunner` until two remain, and merge those two on the calling thread, breaking ties in source order to match serial output.
- **Incremental merge, snapshot-mismatch recovery, and `StringArena` rebase:** On a regular source batch, the projection replays and verifies its source-ID mirror; unsorted views update directly (skipping row reloads when metadata edits touch no projected field), while sorted views rebuild only inserted/updated rows, stably sort that subset, and merge it with retained sorted rows. If a batch or rebuild encounters a track already deleted in storage ahead of its `LibraryChanges` removal, the projection avoids fail-fast checks by rebuilding from the current source and snapshot and emitting `ProjectionReset` (or diff-reconciling against pre-batch rows when an unsorted flat rebase shrank below source order). Any group-section identity, order, or heading/cover change emits `ProjectionReset` carrying `optAffectedTrackIds` when known from a regular source edit so UI consumers can keep unaffected row caches. Changing `optColumnSort` without altering the effective comparator or required fields updates the stored spec without a row delta. Borrowed dictionary text points into stable `DictionaryStore` memory, while derived keys live in `StringArena` and trigger a full arena rebase when arena bytes reach `2x` post-rebuild baseline (`64 KiB` floor) or touched-row churn reaches `25%` (`256`-row floor).
- **Broadcast reentrancy and lifetime:** Observers connecting to a live projection subscribe before receiving an initial private `ProjectionReset` (invalidated projections deliver `ProjectionSourceInvalidated` without connecting). Callers must defer mutations to the same projection (such as re-sorting) while a batch is broadcasting; during `ProjectionSourceInvalidated`, an observer may drop the last `shared_ptr<TrackListProjection>`, halting remaining fanout cleanly.

## Short-lived `TrackDetailProjection` aggregation

`TrackDetailProjection` (`WorkspaceService::detailProjection`) tracks one `DetailTarget` — `FocusedViewTarget` (active workspace view selection), `ExplicitViewTarget{viewId}` (clearing and detaching if that view closes), or `ExplicitSelectionTarget{trackIds}` — and builds owning `TrackDetailSnapshot`s from a single `ReadTransaction` ([Track model](../../reference/library/model/track.md)):

- **Selection and captured `libraryRevision`:** Zero, one, or multiple requested IDs set `SelectionKind::None`, `Single`, or `Multiple`, retaining requested IDs even when tracks are missing. `snapshot.libraryRevision` records the `ReadTransaction` revision that built the snapshot (`0` only when an `ExplicitViewTarget` starts on an already-unknown `ViewId`); because unrelated library commits do not rebuild the projection, consumers treat `libraryRevision` as baseline provenance rather than the latest global revision ([authoring](../presentation/authoring.md)).
- **Field, Credit, custom, and single-track aggregation:**
  - Non-synthetic stored fields (excluding tag lists) produce a common `optValue` when all resolved tracks agree, `mixed = true` when resolved tracks differ, or empty state when no requested track resolves (missing tracks are omitted from display aggregation, though editor binding still requires every target to exist).
  - Credits aggregate independently per `CreditKind`: identical ordered `(name, role)` sequences including duplicates yield one common section (an empty section across all resolved tracks is a present common empty list), while differing tracks mark only that category `mixed`.
  - Custom metadata sorts by key, reporting whether each key is present on all or a subset of resolved tracks and whether values differ.
  - `Single` snapshots additionally populate primary cover `ResourceId`, `tagIds`, and `optSegment` (for CUE segments); `Multiple` snapshots never synthesize shared ranges, tag intersections, or covers.
- **Refresh and synchronous supersession:** Construction builds the initial snapshot, and `subscribe()` invokes the handler immediately while connected (disconnecting and propagating if the initial callback throws; later observer escapes are fatal). Snapshots remain valid until the callback returns even if the callback mutates selection or destroys the projection. Focus changes, tracked-view selection changes, view destruction, `libraryReset`, and track changes intersecting the retained IDs install a rebuilt snapshot before notifying observers; if an observer triggers a nested refresh on the same projection (or same view selection), remaining observers skip the superseded snapshot.

## Related documents

- [Library overview](README.md)
- [Structure and storage ownership](structure.md)
- [Mutation, publication, and task execution](mutation-and-publication.md)
- [Query evaluation](../query-evaluation.md)
- [Track browsing](../presentation/track-browsing.md)
- [Authoring](../presentation/authoring.md)
- [Track model](../../reference/library/model/track.md)
- [Runtime track field catalog](../../reference/library/model/track-field.md)
- [Track preset reference](../../reference/presentation/track-preset.md)
