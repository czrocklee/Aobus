# Library structure and storage ownership

The library pipeline separates Core LMDB storage (`core/library/`, `core/lmdb/`) from runtime command sequencing, change publication, track sources, and interactive projections (`app/runtime/include/ao/rt/`, `app/runtime/src/`).
Persisted table schemas, record encodings, lock files, and compatibility rules belong to the [library database reference](../../reference/library/storage/database.md), [Track model](../../reference/library/model/track.md), and [List model](../../reference/library/model/list.md).

## Layer composition

```text
CoreRuntime
  ao::library::MusicLibrary (LMDB environment + specialized stores)
    -> LibraryOwner: Library (reads/bindings) | LibraryCommands | LibraryJobs | LibraryWriteLane
    -> LibraryChanges -> TrackSourceCache (bound publication replica)

AppRuntimeOwner (interactive sessions only)
  CoreRuntime
    -> ViewService / playback consumers
    -> TrackListProjection / TrackDetailProjection
```

| Stage                                  | Layer                     | Public headers                          | Implementation                |
| -------------------------------------- | ------------------------- | --------------------------------------- | ----------------------------- |
| Physical storage & logical writers     | Core (`//core/library`)   | `core/library/include/ao/library/`      | `core/library/src/`           |
| Runtime reads, commands, jobs, changes | Runtime (`//app/runtime`) | `app/runtime/include/ao/rt/library/`    | `app/runtime/src/library/`    |
| Leased ordered track sources           | Runtime (`//app/runtime`) | `app/runtime/include/ao/rt/source/`     | `app/runtime/src/source/`     |
| Live list and detail projections       | Runtime (`//app/runtime`) | `app/runtime/include/ao/rt/projection/` | `app/runtime/src/projection/` |

`CoreRuntime` constructs storage, library roles, completion, and `TrackSourceCache` without interactive views; CLI commands that open a live library use `CoreRuntime` and may inspect `const MusicLibrary&` for low-level diagnostics without write authority. `AppRuntimeOwner` adds interactive views and projections while keeping `LibraryOwner` and `WritableMusicLibrary` private ([system overview](../overview.md), [session lifecycle](../session-lifecycle.md)).

## Open admission, locking, and live-storage trust

`MusicLibrary::open()` and `MusicLibrary::initialize()` share the same recoverable [storage admission checks](../../reference/library/storage/database.md#validation-rules) ([Decision 0008](../../decision/0008-close-library-admission-and-trust-live-storage.md)).

- **One-shot initialization:** `CoreRuntime::initializeLibrary()` calls `MusicLibrary::initialize(databasePath, mode, options)` and returns a status rather than a live library. `Apply` creates missing storage and initializes only an empty catalog. `Preview` checks writer availability even for [missing storage](../../reference/library/storage/database.md#environment) but reserves nothing after returning. Both modes acquire the shared open lock before opening LMDB, then hold the writer lock (shared for preview, exclusive for apply) through validation, commit and environment close. The open lock is released last.
- **Live sessions:** `open()` checks storage without claiming writer authority or testing writer availability. With `InitializeIfEmpty` it can commit a fresh schema before the caller obtains a writer lease. `CoreRuntime` opens the library first, then acquires its writer session and builds `All Tracks`. A session conflict therefore does not imply that the schema is absent.
- **Shared open lock:** Every reader or writer holds the shared open lock beside the LMDB environment until it closes (releasing it before returning on failure), preventing an exclusive schema upgrade or rollback from running beneath a live handle.
- **Fail-closed schema and invariant validation:** Core validates the schema version and checks current-version local and cross-store invariants before reporting an existing library or exposing a `MusicLibrary`. A version newer than supported returns `NotSupported` before current-schema parsing; version `0` or persisted structural/cross-store corruption returns `CorruptData`.
- **Post-open live trust:** Once admitted, invariants preserved by supported logical writers — paired hot/cold Track rows, valid dictionary and `ResourceId` references, and valid List and manifest records — are trusted. Live invariant breaches abort via `AO_INVARIANT` and non-miss native cursor faults abort via `AO_FATAL` rather than degrading to misses, partial scans, or salvage exports. Because the database combines scan facts with user curation and durable IDs, rescanning media cannot reconstruct a lost database.

## Transactions, dictionary tail publication, and `LibraryUri`

### Read snapshots and append-only dictionary memory

A `ReadTransaction` pins one native LMDB snapshot and is accepted only by stores sharing the originating `MusicLibrary` identity. `TrackView`, `ListView`, and manifest views borrow mapped LMDB pages and must not outlive their transaction (or cross an intervening write inside a `WriteTransaction`).

`DictionaryStore` is the deliberate exception: committed dictionary strings are append-only in stable store-owned memory valid until `DictionaryStore` destruction. Each lookup or batch binding observes either the complete prior mapping or the complete newly committed tail, never a partial transaction delta. Before exposing Track views on a new `ReadTransaction` — and again after acquiring a writer-session lease — `MusicLibrary` refreshes its in-memory dictionary with any committed tail written by another process.

### Writer capabilities and non-nested `WriteTransaction::apply`

`MusicLibrary` has no public write-transaction factory; committing writes require a move-only `WritableMusicLibrary`, which acquires the non-blocking cross-process writer-session lease for the database path. Every `WriteTransaction` retains an anchor to that lease until commit, abort, failure, or destruction, so dropping `WritableMusicLibrary` early never lets another process write while a transaction remains active.

On native begin, `WriteTransaction` reads the snapshot's metadata header, revision, and ID high-water marks and computes its candidate revision (failing fatally after releasing the process writer gate and lease anchor if begin or metadata reads fail). Every logical mutation runs through non-nested `WriteTransaction::apply(LibraryWrite&)`:

- `LibraryWrite` exposes only callback-scoped logical writers — `tracks()` (`TrackWriter`, preserving Track/manifest/dictionary/Resource invariants) and `lists()` (`ListWriter`, preserving parent topology and cascade order) — without `commit()` or `abort()`. Logical writers must not escape the callback.
- Any returned `Error`, caught private `lmdb::detail::TransactionFailure` or `library::detail::LibraryException`, or unexpected exception aborts and terminalizes the entire `WriteTransaction` before returning or rethrowing ([LMDB operation](../persistence/lmdb-operation.md)). Nested transactions, item savepoints, and continuation after a failed `apply()` do not exist.
- `TrackWriter` validates all builder record sides (including every carrier segment) and consumes borrowed input views before staging any dictionary, Resource, Track, or manifest write. Transaction-local dictionary entries remain hidden until `commit()` prepares the tail prior to native commit and publishes it atomically without allocating on success (abort discards the tail so IDs can be reused).
- Inside an active write, callers must use `writer.loadForEdit(id)` (`TrackWriter::EditTier::Hot` for `updateHot()`) rather than committed `TrackView` factories so staged same-transaction dictionary text resolves; borrowed builders and views must be consumed before any subsequent mutation. Numeric-only Track edits copy and patch fixed-width header fields on already-admitted records without re-running full record validation.

### `LibraryUri` containment

`LibraryUri` (`core/library/include/ao/library/LibraryUri.h`) is a canonical, non-empty, `/`‑separated music-root-relative path up to `1,976` bytes, kept byte-exact without Unicode normalization or case folding. Every file-opening boundary (`resolveUnder`, `resolveFileUnder`, `resolveOptionalFileUnder`) resolves the URI beneath the weakly canonical music root, following valid internal symlinks while rejecting targets escaping the root or unresolved symlinks.

## `LibraryWriteLane`, `Maintenance`, and coordinated `Closing`

`CoreRuntime` transfers the sole live `WritableMusicLibrary` into `LibraryOwner`'s private `LibraryWriteLane` (`app/runtime/src/library/LibraryWriteLane.h`), which exposes three separate borrows — `Library` (snapshots, `LibraryChanges`, availability, authoring bindings), `LibraryCommands` (mutations and previews), and `LibraryJobs` (scans, YAML transfer, audio-identity jobs) ([Decision 0015](../../decision/0015-sequence-live-runtime-library-writes.md)):

```text
command / background write / Maintenance control
  -> FIFO LibraryWriteLane turn
  -> synchronous worker WriteTransaction::apply(LibraryWrite&)
  -> Unchanged (abort) or Changed (native commit + dictionary publish)
  -> LibraryChanges: TrackSourceCache replica -> phase-2 observers -> availability
  -> worker settlement event -> release lane turn
```

- **Single-writer sequencing:** One lane turn is active at a time, and no `WriteTransaction` ever spans `co_await`. Only the lane coordinator commits `Changed(value, zeroRevisionChangeSet)`, stamps the candidate revision, submits to `LibraryChanges`, and holds the lane turn until replica application, changed-observer delivery, and availability notifications settle ([mutation and publication](mutation-and-publication.md)).
- **`Maintenance` vs background leases:** YAML import preview and apply enter sequenced `Maintenance` through the lane, setting `LibraryAuthoringAvailability` to `Import` and rejecting concurrent tasks and interactive commands (`Unavailable`) across slow preparation and commit without holding an open LMDB transaction during preparation. Scan apply and audio-identity backfill instead hold a background-task lease during worker preparation while leaving availability `Available`, entering the lane only for write phases (where contending interactive commands receive non-terminal `Busy` / `ResourceBusy`).
- **Coordinated `Closing` and teardown:** `AppRuntimeOwner::shutdown()` quiesces playback callback producers first, then calls `CoreRuntime::shutdown()`. Closing seals command and task admission, retires queued lane entries outside internal locks, signals the lane stop source on active pre-transaction or transaction work (cooperative only at explicit checkpoints; never reinterpreting a durable commit as rolled back), waits for any `SubmittingPublication` call to return, seals `LibraryChanges` (retiring unclaimed pending deliveries as `RetiredByClosing` while letting active deliveries finish as `Published`), and waits for lane quiescence before closing callback resumption, joining worker threads, and destroying projections, `TrackSourceCache`, and `MusicLibrary`. Synchronous publication or availability observers must defer shutdown to a later callback-executor turn.

## Related documents

- [Library overview](README.md)
- [Library database](../../reference/library/storage/database.md)
- [Mutation, publication, and task execution](mutation-and-publication.md)
- [Scan and audio identity](scan-and-identity.md)
- [YAML transfer](yaml-transfer.md)
- [Sources and projections](sources-and-projections.md)
- [LMDB operation](../persistence/lmdb-operation.md)
- [Session lifecycle](../session-lifecycle.md)
- [Decision 0008: close library admission and trust live storage](../../decision/0008-close-library-admission-and-trust-live-storage.md)
- [Decision 0015: sequence live-runtime library writes](../../decision/0015-sequence-live-runtime-library-writes.md)
