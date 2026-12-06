# Decision 0008: close library admission and trust live storage

`MusicLibrary::open()` validates the complete persisted database closure before exposing any store, and post-open breaches of those proved storage invariants abort via the fatal facility.

## Context

Partial or lazy database validation let malformed persisted records surface mid-session depending on read order, while attempting to continue with corrupt row variants, hidden damaged Tracks, or recoverable read-iterator exceptions forced projections, scans, and frontends to invent degraded-library semantics that Aobus does not support.
Opening a write transaction with `MDB_CREATE` before inspecting the main LMDB catalog also mutated unvalidated environments, and unguarded post-open storage exceptions could be caught at generic boundaries after live snapshot assumptions had already failed.

## Decision

`MusicLibrary::open()` is the sole recoverable admission gate for the version-1 native LMDB database (defined for 64-bit little-endian hosts).
It inspects the main LMDB catalog before creating any named database, initializes only a genuinely empty environment, rejects newer versions from the stable metadata prefix as `NotSupported`, and verifies the exact catalog, database flags, metadata records, Track-pair and Track-to-manifest bijection, dictionary and Resource references, List parent acyclicity, and nonzero unique saved-order IDs before exposing `MusicLibrary` (returning `CorruptData` on any schema violation while treating List filter text as opaque data and permitting orphan dictionary or Resource rows).

Once admitted, live read snapshots and iterators trust those invariants: absence and cursor end remain normal values, whereas a later native read fault or malformed row/broken cross-store binding aborts through the Core fatal facility ([Decision 0007](0007-unify-fatal-diagnostics-and-abort.md)).
Reads inside an active write transaction unwind only to the transaction owner via a private carrier so staged mutations abort cleanly before returning a typed error.
Write transactions hold the next library revision (`1`..`UINT64_MAX - 1`) as an in-memory candidate written immediately before native commit; physical metadata access stays private, and each environment's `libraryId` is fixed at creation and preserved across YAML restore.

## Alternatives considered

- **Expose corrupt row variants or hide damaged Tracks:** requires degraded membership, projection, selection, and scan-repair semantics across the entire application rather than containing invalid input at open.
- **Return `Result` from every live Store read and iterator step:** forces partial-traversal and rollback handling onto every consumer after open already proved the snapshot valid.
- **Validate records lazily on first read:** makes access order decide whether identical persisted corruption is a recoverable open error or a mid-session crash after partial state was published.
- **Unwind post-open read faults via general exceptions:** lets leaf `catch` handlers log and continue against storage whose proved invariants no longer hold.
- **Persist the incremented revision when opening a write transaction:** dirties metadata early instead of keeping abort side-effect-free until commit.

## Consequences

- Opening an existing library performs a linear full-schema validation pass bounded by constant per-Track and O(List count) auxiliary memory, rejecting damaged databases completely unless restored from a prior YAML backup.
- Incompatible external database mutation or physical corruption after open terminates the process immediately.
- Failed write transactions never consume a library revision, and YAML restore never overwrites the target database's `libraryId`.

## Related documents

- [Library database](../reference/library/storage/database.md)
- [Library structure](../system/library/structure.md)
- [LMDB operation](../system/persistence/lmdb-operation.md)
- [Failure and reporting](../system/failure-and-reporting.md)
- [Decision 0007: unify fatal diagnostics and abort](0007-unify-fatal-diagnostics-and-abort.md)
