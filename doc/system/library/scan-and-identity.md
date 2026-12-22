# Library scan and audio identity

`LibraryScan`, `ScanPlan`, and `LibraryJobs` (`app/runtime/include/ao/rt/library/`) reconcile files under the music root against persisted manifest and Track state, binding CUE sheets, relinking case changes and moves, backfilling pending audio identities, and verifying targeted audio fingerprints without ever modifying audio files ([Decision 0010](../../decision/0010-never-write-to-audio-files.md)).
Supported containers, tag mappings, and payload ranges belong to the [audio file reference](../../reference/media/audio-file.md); CUE syntax, encoding, and file-name precedence belong to the [CUE sheet reference](../../reference/media/cue-sheet.md), and manifest record encodings belong to the [library database reference](../../reference/library/storage/database.md).

## Core invariants

- **Curated metadata vs scan facts:** After initial import, library-curated metadata (including `RecordingDate`, `Credits` with kind/role/order/duplicates, tags, and custom fields) remains authoritative; rescans refresh technical properties, file facts, and embedded cover-reference sets without overwriting curated metadata or inferring dates/credits. Scans never delete Tracks, rewrite stored segment ranges, or convert whole-file Tracks into CUE carriers (or vice versa; re-splitting requires deleting the file's Tracks and rescanning).
- **Transaction-free I/O and portable timestamps:** `LibraryScan` copies the library ID, revision, and manifest rows from one brief `ReadTransaction` before walking the filesystem; preparation and payload hashing likewise hold no LMDB transaction. Modification times cross all filesystem, manifest, plan, and backfill boundaries as portable Unix/POSIX `FileTimestamp` instants (keeping `std::nullopt` absence distinct from epoch zero; unrepresentable native timestamps fail only that item).
- **Strict text and oversize-cover boundaries:** Library admission never repairs malformed declared UTF-8 or inserts `U+FFFD`; invalid metadata on a new file fails only that item. Embedded pictures exceeding `UINT32_MAX` fail scan preparation before acquiring a writer rather than truncating.

## Scan planning and classification

`LibraryJobs::buildScanPlanAsync` recursively walks the music root, skips unsupported extensions and non-regular files, normalizes root-relative `LibraryUri`s (reporting `Error` items with byte counts when a supported file or directory exceeds `1,976` bytes or cannot be safely resolved, without marking unreadable present files `Missing`), and produces a move-only `ScanPlan` bound to the library's `libraryId` and planner revision:

| `ScanClassification` | Condition                                                                                                                                                           |
| -------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `New`                | Supported unbound URI that is neither a spelling alias nor an unambiguous move                                                                                      |
| `Changed`            | Existing URI whose size or mtime changed, or a present file restoring a `Missing` manifest row                                                                      |
| `SpellingChanged`    | Filename or single parent-directory component differs only in ASCII letter case, proven by cross-phase native file/directory IDs without symlinks or reparse points |
| `Moved`              | Unbound URI uniquely matched to one `Missing` row by non-pending audio identity (payload length + XXH3-128 signature)                                               |
| `Missing`            | Manifest URI with no present supported file and no move/spelling match                                                                                              |
| `MissingSegments`    | Unchanged CUE carrier whose deciding sheet adds ordinals while all existing segment ranges still match                                                              |
| `Unchanged`          | File size and mtime match an available manifest row with no missing ordinals to add                                                                                 |
| `Error`              | Entry or directory CUE sheets could not be inspected, CUE binding is undetermined for a new file, or carrier extent/sample rate changed                             |
| `Notice`             | Report-only diagnostic (such as a multi-track CUE sheet matching no audio file or a proven historical spelling alias of an already bound URI); never applied        |

### Case-spelling reconciliation vs audio-identity moves

Exact URIs and ASCII-case spelling groups are evaluated before general audio-identity moves, keeping stored URIs byte-exact (Unicode case and normalization variants are never coalesced):

- **Filename and single-parent spelling (`SpellingChanged`):** Applies when byte-identical parents have filenames differing only in ASCII case, or when paths differ in ASCII case in at most one parent component. The raw directory listing must expose only the observed spelling, no component below the resolved root may be a symlink or Windows reparse point, and reliable native IDs (for both parent and file on directory changes) must prove the paths alias the same current disk object. If the observed spelling already owns a manifest row, a proven alias emits a non-blocking `Notice`.
- **Constrained spelling fallback (`Moved`):** Only when direct, non-redirected lookups in a singleton ASCII-case group lack cross-phase native IDs (including Windows `FileIdInfo` `ERROR_INVALID_PARAMETER` fallback to `GetFileInformationByHandle` legacy volume/index checks) may planning fall back to a globally unique non-pending audio-identity match, classifying the pair as `Moved` rather than `SpellingChanged` (or `Error` if the destination already owns a row; unresolved fallback pairs never import as speculative `New` tracks).
- **General audio-identity moves (`Moved`):** Remaining `Missing` rows with non-pending identities group by `(audioPayloadLength, audioSignature)`; `New` candidates whose payload length matches at least one missing group are hashed, and unique `1:1` matches become `Moved` (even if CUE binding at the destination would block a fresh import). Ambiguous `N:M` groups remain `Missing` + `New` for explicit relinking. Following a symlink at the exact old filename to a moved target inside the root can match as `Moved`, whereas redirects inside case-spelling probes fail closed.

## CUE binding

Every external `.cue` lookup (any ASCII case) resolves beneath the music root via `LibraryUri::resolveUnder`, rejecting escaping/unresolved symlinks, non-regular files, and files exceeding `4 MiB` (`4,194,304` bytes, verified on the open stream). Same-name external candidates take precedence over embedded FLAC `CUESHEET` Vorbis comments (blocking embedded fallback and whole-file import even when the external candidate is unreadable, empty, or over 4 MiB; Opus comments and binary FLAC cue blocks never bind; multiple candidates at the winning precedence are `Undetermined`):

| Library state             | Bound (`>= 2` audio tracks on FLAC/WAV with exact frames)                                  | Unbound (`0` or `1` audio track)         | Undetermined (unreadable/malformed/ambiguous sheet, or ineligible codec) |
| ------------------------- | ------------------------------------------------------------------------------------------ | ---------------------------------------- | ------------------------------------------------------------------------ |
| New file                  | Create segment Tracks (`createCarrier`)                                                    | Create whole-file Track                  | `Error` (not imported)                                                   |
| Existing whole-file Track | Keep whole; emit notice                                                                    | Keep whole                               | Keep whole; emit sheet notice                                            |
| Existing carrier          | Add missing ordinals (`MissingSegments`) if stored segments match; else keep & emit notice | Keep segments; emit missing-sheet notice | Keep segments; emit sheet notice                                         |

Carrier scans always open the physical audio file via `media::file::File` to verify live codec, exact frame count, and sample rate without trusting stored member properties or decoding PCM (full YAML restore is the sole path that trusts payload carrier metadata offline; [YAML transfer](yaml-transfer.md)). A carrier whose live extent or sample rate disagrees with the manifest — including on `Changed`, `Moved`, or `SpellingChanged` — becomes `Error` and stays untouched. `Moved` and `SpellingChanged` preserve whole-file vs carrier form across relinks, reporting all member `TrackId`s in `relinkedIds` while incrementing `relinkedFileCount` once; files newly marked `Missing` likewise record every affected Track (including every carrier segment) in `statusChangedIds`, and live publication appends both `relinkedIds` and `statusChangedIds` to `tracksMutated`.

New segment Tracks resolve `title` from track `TITLE`, `artist` from track → sheet → file `PERFORMER`, `album` / `albumArtist` from sheet `TITLE` / `PERFORMER` → file, `composer` from track → sheet → file `SONGWRITER`, and `genre` / `year` / `disc` from track → sheet `REM` → file (empty `""` sheet strings count as absent), setting `trackNumber = ordinal`, `trackTotal = audioTrackCount`, and inheriting work, movement, Credits, custom metadata, and covers from the carrier file.

## Two-phase scan application and explicit relink

`ScanApplyOperation` enforces `Created -> Prepared -> Revalidated -> Applied/Terminal` ([Decision 0014](../../decision/0014-admit-scan-plans-by-item-evidence.md)):

1. **Worker preparation (`Prepared`):** Under the `ScanApply` background-task lease (or before acquiring the offline writer lease in `ScanApplyOperation::run()`), validates `libraryId`, parses media for actionable items, hashes embedded pictures into counted `ObservedResourceDescriptor`s, and fingerprints payloads according to `AudioIdentityPolicy` (`Eager` hashes all new/changed/moved items; `DeferNew` leaves newly created available rows pending while still hashing changed/moved items).
2. **Pre-transaction filesystem revalidation (`Revalidated`):** After `LibraryWriteLane` grants the active background turn (leaving interactive authoring `Available` during preparation and returning `Busy`/`ResourceBusy` only once queued/active), re-resolves canonical paths against planned provenance, re-stats size/mtime on `New`/`Changed`/`Moved`, confirms `Missing` absence, re-hashes `Moved` destinations, re-reads directory `.cue` sets and XXH3 sheet digests, and re-verifies `SpellingChanged` / fallback native IDs.
3. **Transaction-internal database admission (`Applied`):** Inside one all-or-nothing `WriteTransaction`, verifies `libraryId`, checks spelling-group conflicts if the revision advanced, and validates every actionable item's live manifest and Track/carrier evidence _before_ the first write:
   - Stale filesystem or database evidence on `New`, `Changed`, `MissingSegments`, or `Missing` increments the stale count and skips that item cleanly while committing valid siblings.
   - Stale filesystem, sheet, destination-conflict, or database evidence on `Moved` or `SpellingChanged` reports failure and aborts the entire scan transaction so relinks never partially apply.

Explicit relink (`ScanPlan` relink derivation) consumes an unresolved plan to produce a single-item `Moved` plan only when the selected `Missing` source and `New` (or CUE-blocked `Error`) destination share the same non-pending audio identity and compatible carrier extent/sample rate, requiring fresh destination hashing during apply. UIModel's `runLibraryScanAsync` classifies plans as up-to-date, errors-only, or actionable (`MissingSegments` counted with new files, `SpellingChanged` with relinks, `Notice` logged once as warnings without failing the scan); committed changes reach views solely through `LibraryChanges` ([mutation and publication](mutation-and-publication.md)).

## Audio-identity backfill and targeted verification

Identity signatures pair payload byte length with streaming `utility::Xxh3Accumulator128` (`XXH3-128`). Pending rows (`0` length and all-zero signature) cannot participate in `Moved` matching until populated:

- **Concurrent backfill (`AudioIdentityIndexer` / `backfillAudioIdentityAsync`):** Under one `AudioIdentityBackfill` background-task lease, snapshots pending available rows in bounded batches, hashes payloads concurrently outside LMDB (`clamp(hardware_concurrency / 2, 2, 4)` capped to `max(1, poolSize - 1)`), and in each batch's lane turn re-verifies resolved regular-file path, size, and mtime before opening a `WriteTransaction` to update rows that remain available, pending, and stat-equal (one hash/write per CUE carrier). Caller cancellation stops between hash chunks while still submitting completed candidates in the current batch while the lane remains live, publishing manifest-only revisions without Track/List mutations.
- **Targeted verification (`verifyAudioFingerprintAsync`):** Normalizes one manifest URI, verifies an available row with a recorded mtime (and matching carrier extent/rate), hashes the live payload while checking stat stability before and after hashing, and compares against stored identity without mutating storage ([CLI reference](../../reference/cli/command.md)). When they differ (or stored identity is pending), preview returns a confirmation token bound to `(libraryId, revision, uri, manifestRow, observedIdentity)`. Confirming with that token re-hashes on the active lane turn and updates only the manifest's audio identity if both file and database evidence still match (`Stale`/mismatch writes nothing; technical Track properties are not refreshed).

## Related documents

- [Library overview](README.md)
- [Structure and storage ownership](structure.md)
- [Mutation, publication, and task execution](mutation-and-publication.md)
- [YAML transfer](yaml-transfer.md)
- [Media reading](../media-reading.md)
- [Cover-art delivery](../cover-art-delivery.md)
- [Supported audio files](../../reference/media/audio-file.md)
- [CUE sheet](../../reference/media/cue-sheet.md)
- [Library database](../../reference/library/storage/database.md)
- [Decision 0010: never write to audio files](../../decision/0010-never-write-to-audio-files.md)
- [Decision 0014: admit scan plans by item evidence](../../decision/0014-admit-scan-plans-by-item-evidence.md)
