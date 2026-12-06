# Decision 0014: admit scan plans by item evidence

Scan preparation runs outside `Maintenance` on a short-lived manifest snapshot, and commit admits prepared items by per-item filesystem and live-database evidence inside one atomic write transaction.

## Context

Entering `Maintenance` before media parsing kept a scan plan's library revision exact through commit, but blocked all interactive metadata and List authoring during slow filesystem walks, tag reads, cover hashing, and audio fingerprinting.
Moving preparation outside `Maintenance` created two hazards: an exact revision check at commit would discard minutes of valid preparation after any unrelated tag edit, while omitting revision checks without pre-validating item bindings could let a concurrent Track deletion trigger a fatal post-open storage invariant ([Decision 0008](0008-close-library-admission-and-trust-live-storage.md)).

## Decision

Scan planning copies a short-lived manifest snapshot, records the planner revision as diagnostic provenance only, and releases its LMDB read transaction before filesystem I/O or media parsing.
Long-running scan preparation, identity backfill, and YAML import preparation serialize against each other through a non-presentational background lease while leaving interactive authoring open except during YAML import `Maintenance`.

Plan application rechecks planned filesystem size, modification time, absence, and moved-file audio identity before acquiring the write lane ([Decision 0015](0015-sequence-live-runtime-library-writes.md)), then validates every actionable item's live manifest and Track bindings in a pre-mutation pass inside one root LMDB write transaction.
Changed files merge fresh technical and cover facts into current curated Track metadata; stale `New`, `Changed`, and `Missing` items are counted and skipped for a later scan, whereas stale `Moved` evidence fails and aborts the entire scan so identity-preserving relinks never apply partially.

## Alternatives considered

- **Hold `Maintenance` across full media preparation:** disables unrelated metadata and List editing for the entire duration of large scans and backfills.
- **Prepare outside `Maintenance` with an exact revision gate:** discards an entire prepared scan plan whenever a user edits an unrelated Track or List.
- **Commit per item or in bounded batches:** exposes partial scan states, multiplies revisions and observer churn, and breaks atomic source-to-destination move semantics.
- **Skip stale `Moved` items alongside ordinary items:** splits an identity-preserving move or explicit relink into inconsistent delete/create state.

## Consequences

- Interactive edits proceed during scan preparation without invalidating unaffected scan items, and concurrent edits to a scanned URI become clean stale-item skips while preserving curated metadata on changed files.
- Planner memory scales with manifest row count so the LMDB read snapshot can close before I/O.
- Admitted items still commit or roll back together in one atomic LMDB write transaction rather than streaming incremental commits.

## Related documents

- [Scan and identity](../system/library/scan-and-identity.md)
- [Library mutation and publication](../system/library/mutation-and-publication.md)
- [Library structure](../system/library/structure.md)
- [Decision 0008: close library admission and trust live storage](0008-close-library-admission-and-trust-live-storage.md)
- [Decision 0015: sequence live-runtime library writes](0015-sequence-live-runtime-library-writes.md)
