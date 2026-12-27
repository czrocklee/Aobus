# Library mutation, publication, and task execution

`Library`, `LibraryCommands`, `LibraryChanges`, and `LibraryJobs` (`app/runtime/include/ao/rt/library/`) govern how runtime consumers read coherent snapshots, submit atomic mutations, observe committed revisions, and run cancellable background workflows over `MusicLibrary`.
Storage capabilities and `LibraryWriteLane` ownership belong to [library structure](structure.md); persisted entity rules belong to the [Track](../../reference/library/model/track.md), [List](../../reference/library/model/list.md), and [database](../../reference/library/storage/database.md) references.

## Snapshot reads (`Library` and `LibrarySnapshot`)

`Library::snapshot()` opens one movable `LibrarySnapshot` backed by a single `ReadTransaction` (`snapshot.revision()` returns the committed revision observed at transaction begin). All methods return owning values and never expose mapped `TrackView`, `ListView`, or manifest views.

- Pure misses return `false`, empty containers, invalid IDs, or `std::nullopt`; post-open invariant breaches abort fail-fast ([structure](structure.md)).
- Tag queries return exact stored names, including `""` for the empty-name tag (`TrackRow::tags` preserves stored order without display separators; see [authoring](../presentation/authoring.md)):
  - `selectionTags()` returns the unordered tag intersection across targets (any missing target ID yields an empty intersection).
  - `selectionTagCounts()` returns `(name, count)` ordered by ascending UTF-8 bytes, ignoring missing target IDs.
  - `allTagsByFrequency()` returns `(name, count)` ordered by descending track count, then ascending UTF-8 bytes.

## Command admission, authoring bindings, and live handoff

Every `LibraryCommands` method captures owning inputs (never borrowing caller spans, views, or transaction handles) and submits at most one atomic `WriteTransaction` to `LibraryWriteLane` ([Decision 0015](../../decision/0015-sequence-live-runtime-library-writes.md)). Sequential calls produce independent commits. `Mutation::apply()` previews execute the identical validation and staging path before explicitly aborting, discarding provisional IDs and rendering that `Mutation` unusable for `executeAsync()`.

Track and List preparation rejects malformed UTF-8 (`InvalidInput`), normalizes library text to NFC, and enforces storage byte limits before mutating state; filesystem URIs and List filter text stay byte-exact.

### Authoring bindings and status precedence

Metadata, tag, Properties, tag-backed List membership, and saved-order commits require runtime-created target evidence:

- `Library::bindTrackTargets(trackIds[, snapshot])` requires `Available` mode and verifies every target in one read snapshot (returning `NotFound` if any ID is missing, while preserving caller order and duplicates) to mint `BoundTrackTargets` for that runtime instance and revision.
- `Library::bindListOrder(listId, effectiveTrackIds)` requires `Available` mode and binds one saved `ListId` plus its complete current effective source order (`TrackSourceCache::orderableTrackIds`) at the committed revision.

On submission, bound commands classify non-error outcomes in strict precedence without committing partial subsets:

1. **`AuthoringStatus::Busy`:** Another interactive or background mutation is queued or active on the lane (`ResourceBusy` for unbound commands). `Busy` is transient contention: it preserves the caller's binding and draft for manual retry without emitting availability events.
2. **`AuthoringStatus::Stale` (runtime mismatch):** Binding came from a different runtime instance.
3. **`AuthoringStatus::Unavailable`:** `Maintenance` (`Import`) is active or the runtime is closing.
4. **`AuthoringStatus::Stale` (revision mismatch):** Any effective commit advanced the library revision since the binding was minted.
5. **`AuthoringStatus::NoOp`:** Staged values equal current persisted state; the transaction aborts, publishes nothing, and keeps the binding valid.
6. **`AuthoringStatus::Applied`:** State changed, committed, and settled; track authoring returns `optNextTargets` bound at the new revision.

Callers may mint fresh bindings inside an `Available(R)` callback, but submitting a mutation reentrantly from any publication or availability observer is rejected.

### Pre-commit preparation and worker settlement

`Mutation::executeAsync()` runs its synchronous callback on a worker and accepts `Result<OperationOutcome<Value>>` (`Unchanged<Value>` or `Changed<Value>{value, zeroRevisionChangeSet}` — a pre-stamped nonzero revision triggers `AO_INVARIANT`):

1. Errors, exceptions, and `Unchanged` abort the transaction immediately and release the lane turn without publishing.
2. For `Changed`, the coordinator allocates the one-shot settlement event, result slot, and terminal callback _before_ native commit so post-commit handoff uses only nothrow moves.
3. It commits the native transaction (prefixing any commit `Error` with the operation name), publishes staged dictionary tail entries, stamps `changeSet.libraryRevision` with the committed candidate revision, records `SubmittingPublication`, and invokes non-throwing `LibraryChanges::publishFromCoordinator()`.
4. Because callback-executor delivery can finish before `publishFromCoordinator()` returns on the worker, the one-shot event supports both signal-before-wait and wait-before-signal. The command enters `AwaitingPublication`, resumes on its worker executor once the terminal (`Published` or `RetiredByClosing`) arrives, and only then releases the lane turn.

## Track and List mutation commands

### Track authoring, file import, and deletion

- **Metadata, tags, and Properties:** `updateMetadataAsync`, `editTagsAsync`, and `updatePropertiesAsync` apply atomically across all bound targets. After NFC normalization, requesting the same tag in both `tagsToAdd` and `tagsToRemove` returns `InvalidInput`. `updatePropertiesAsync` executes metadata and tag edits in one `WriteTransaction::apply` root and publishes a single revision (`NoOp` if both halves are unchanged). Raw-ID `previewUpdateMetadataAsync` and `previewEditTagsAsync` inspect existing tracks without minting bindings.
- **Create from file (`createTrackFromFileAsync`):** Resolves an absolute or root-relative regular supported audio file inside the music root (`ValueTooLarge` if the relative URI exceeds `1,976` bytes, `IoError` if unresolvable, `InvalidInput` on malformed URI or undetermined CUE binding) and applies [CUE binding](scan-and-identity.md) — creating segment Tracks via `createCarrier` for bound FLAC/WAV files or one whole-file Track otherwise. After lane admission and before opening the write transaction, both commit and preview re-verify canonical path, URI, file size, mtime, and external CUE candidate digests against preparation, returning `Conflict` on any change.
- **Delete track (`deleteTrackAsync`):** Removes hot/cold rows, manifest bindings, and every occurrence in saved List raw orders (`NotFound` if absent). Deleting a carrier segment drops only that member until deleting the last member removes the manifest row; rescanning an unchanged carrier recreates a deleted ordinal unless all of its Tracks were deleted first.

### List definitions and lazy saved-order materialization

- **Definitions (`ListDraft`):** Carries `listId` (for update), `parentId`, `name`, `description`, and `filterExpression`. Lists have no persisted Manual/Smart/Folder/Playlist kind: an empty `filterExpression` is `true`, non-empty expressions must compile under [query evaluation](../query-evaluation.md), `ListWriter` enforces live parent existence and acyclicity, and definition updates preserve existing raw order verbatim.
- **Saved order:** After admission, `moveListOrderAsync` returns `NoOp` for an empty selection and echoes `optBeforeTrackId` without validating it. For a nonempty selection, all selected IDs must belong to the bound sequence. A supplied anchor must be an unselected member of that sequence; `nullopt` means the end of the raw order. The writer deduplicates `selectedTrackIds` in bound effective order (not request order) and simulates the move. An unchanged effective order returns `NoOp` with the normalized selection and anchor, without writing `orderTrackIds`.
  For an effective move, the writer appends unranked visible members in bound order, preserves hidden ranks, applies the move, verifies the visible projection, and commits. `resetListOrderAsync` clears all visible and hidden ranks; `forgetHiddenListOrderAsync` removes only hidden IDs absent from bound membership.

### Tag-backed membership editing

Direct playlist-style membership commands (`addTracksToListAsync`, `removeTracksFromListAsync`) are enabled if and only if the target List's parsed local filter AST is a single positive tag variable (`#name`, including `#""` and `#[""]` for the empty-name tag; [List model](../../reference/library/model/list.md)). Compound, negated, invalid, or non-tag expressions reject direct membership edits.

- **Add:** Validates all bound targets and, for nested Lists, requires every target to match the parent List's source. If evaluating any ancestor's stored filter fails, Add returns contextual `FormatRejected` naming that ancestor before mutating state. Valid Add attaches the tag atomically without materializing raw order, placing newly matching tracks in the unranked tail (existing tags are idempotent).
- **Remove:** Removes the tag and strips every target `TrackId` from the target List's persisted raw order in one transaction, emitting `tracksMutated`, `listsUpserted`, and `listOrderChanges` together. User-facing completion copy must name both the removed tag and any forgotten saved positions. Removing the same tag through generic `editTagsAsync` leaves raw order untouched so re-adding the tag restores hidden rank.

### List deletion and tag cleanup

`deleteListAsync` rejects Lists that still have child Lists, reporting their identities without reparenting. `previewDeleteListAndDescendantsAsync` inspects the current subtree, and `deleteListAndDescendantsAsync` rediscovers and deletes the live subtree children-first in one transaction. Deleting a single-tag List keeps track tags by default (preview reports the NFC-matched tag, tagged-track count, and remaining Lists referencing it) unless `DeleteListOptions::removeWritableTagFromTracks` requests atomic tag removal across affected tracks. Published `listsDeleted` drives shared presentation-preference cleanup.

## Revision allocation and change publication (`LibraryChanges`)

Every effective transaction commits its content records and incremented 64-bit revision together (fresh libraries start at revision `0`; aborted and preview transactions never consume revisions). One transaction produces at most one `LibraryChangeSet` carrying `libraryRevision`, `libraryReset`, `tracksInserted`/`Deleted`/`Mutated` (marking a Track mutated whenever stored data read by rows — metadata, tags, technical/file properties, URI, or file status — changed), `listsUpserted`/`Deleted`, and `listOrderChanges` (`RegularTrackEditScript` with descending stored-coordinate removals followed by zero or more ascending insertions into the running post-removal sequence, or `ListOrderReset`; manifest-only commits publish an empty-category changeset to advance revision ordering).

`LibraryChanges` enforces strict `lastPublishedRevision + 1` successor admission without buffering out-of-order or overlapping submissions, delivering on the callback executor outside internal mutexes in two phases:

1. **Phase 1 — Replica application:** Invokes the single bound derived-state replica (`TrackSourceCache`), updating all live sources and attached projections before any general observer runs ([sources and projections](sources-and-projections.md)). `appliedRevision()` reports the newest revision whose Phase 1 has completed (or the construction baseline before any), advancing before Phase 2 observers run so consumers comparing a `LibrarySnapshot` revision against `appliedRevision()` can tell whether storage is ahead of derived projections. Binding a replacement replica during active delivery is rejected.
2. **Phase 2 — Observer and availability notification:** Invokes `onChanged` subscribers, advances expected revision, and runs the coordinator completion callback — which updates `Available(R)` and notifies `onAuthoringAvailabilityChanged` synchronously (unless in `Maintenance`, where the outer exit control command emits final `Available`) before waking the worker's settlement event. Task progress pulses and workflow callbacks never trigger a second data refresh.

**Post-commit fatal invariant:** Once native commit succeeds in a live runtime, any revision mismatch, executor-admission failure, or exception escaping the replica, an observer, or completion acknowledgement terminates the process with diagnostic context (database path, revision, delivery phase, pinned replica name) rather than rolling back or reporting a failed command ([Decision 0003](../../decision/0003-terminate-on-library-publication-fault.md), [failure and reporting](../failure-and-reporting.md)). Coordinated `Closing` is the sole exception, retiring an unclaimed pending delivery as `RetiredByClosing` outside locks and surfacing `OperationCancelled` to any surviving waiter without implying rollback ([structure](structure.md)).

## `LibraryJobs` background execution, progress, and cancellation

`LibraryJobs` runs filesystem walks, YAML parsing/serialization, media reads, and payload hashing on the shared worker pool without holding LMDB transactions, resuming `Task<Result<T>>` on the callback executor only after every committed revision has settled ([execution](../execution.md)):

- **Admission and concurrency:** `prepareLibraryImportAsync` and `applyLibraryImportPlanAsync` acquire the background-task lease and enter sequenced `Import` `Maintenance` (`Available -> Import -> Available` via lane control commands). `applyScanPlanAsync` and `backfillAudioIdentityAsync` hold the background-task lease across preparation and write batches while leaving availability `Available`. `exportLibraryAsync` and `buildScanPlanAsync` acquire neither (`buildScanPlanAsync` copies one short manifest snapshot before walking). Audio-identity hashing caps worker concurrency to `max(1, poolSize - 1)` and yields a worker turn between files so even single-worker pools service queued tasks.
- **Coalesced progress conversations:** After initial cancellable callback-executor admission, progress-bearing methods allocate a unique `LibraryTaskProgressId`, keeping at most one queued callback and coalescing same-phase updates while preserving phase transitions (`PreparingImport`, `Importing`, `Exporting`, and scan/fingerprint phases). While the runtime remains live, each admitted conversation emits one status-free `onProgressFinished` pulse carrying that ID after cleanup (even if zero updates fired, and ordered after any queued update), so finishing an overlapping export or scan plan never clears another active task's status. Resource byte reads emit no task progress.
- **Cooperative cancellation:** Pre-admission stop emits no progress or finished pulse; post-admission cancellation finishes any acquired lease or `Maintenance` exit and emits `onProgressFinished` on the callback executor before propagating `OperationCancelled` (and never overrides a completed native commit):

| `LibraryJobs` operation       | Caller `stop_token` checkpoints                                                                                     |
| ----------------------------- | ------------------------------------------------------------------------------------------------------------------- |
| `prepareLibraryImportAsync`   | Admission, worker entry after `Maintenance` entry, and post-cleanup before returning preview                        |
| `applyLibraryImportPlanAsync` | Admission and initial worker resume (before binding revalidation or lane entry; un-polled once apply starts)        |
| `exportLibraryAsync`          | Admission, per-record/descriptor loop, and once after YAML serialization before atomic file replacement             |
| `buildScanPlanAsync`          | Admission, manifest copy, directory walk, progress emission, move matching, and candidate hashing                   |
| `applyScanPlanAsync`          | Admission, between prepared items, and between hash chunks (aborts the plan transaction before commit)              |
| `backfillAudioIdentityAsync`  | Admission and between hash chunks (completed candidates in the active batch still revalidate and commit while live) |
| `verifyAudioFingerprintAsync` | Admission, during payload hashing, and on lane grant before opening the write transaction                           |

## Related documents

- [Library overview](README.md)
- [Structure and storage ownership](structure.md)
- [Scan and audio identity](scan-and-identity.md)
- [YAML transfer](yaml-transfer.md)
- [Sources and projections](sources-and-projections.md)
- [Authoring](../presentation/authoring.md)
- [Execution](../execution.md)
- [Failure and reporting](../failure-and-reporting.md)
- [Decision 0003: terminate on library publication fault](../../decision/0003-terminate-on-library-publication-fault.md)
- [Decision 0015: sequence live-runtime library writes](../../decision/0015-sequence-live-runtime-library-writes.md)
