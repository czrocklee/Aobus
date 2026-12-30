# Library YAML transfer

`LibraryJobs` (`prepareLibraryImportAsync`, `applyLibraryImportPlanAsync`, `exportLibraryAsync`) and the source-private `LibraryYamlExporter` / `LibraryYamlImporter` (`app/runtime/src/library/`) translate between `MusicLibrary` and portable version-1 YAML interchange documents.
Exact document syntax, closed-schema validation rules, and scalar grammars belong to the [library YAML format reference](../../reference/library/format/yaml.md); CLI flags belong to the [CLI command reference](../../reference/cli/command.md).

## Execution model and preview-bound authorization

Live interactive and CLI imports never commit from a bare file path. Every live import runs as two separate sequenced `Import` `Maintenance` intervals on `LibraryWriteLane` ([structure](structure.md), [mutation and publication](mutation-and-publication.md)):

```text
prepareLibraryImportAsync(path, mode)
  -> enter Import Maintenance + read exact source bytes
  -> parse YAML + resolve aliases within budget (65,536 nodes / 8 MiB)
  -> validate closed version-1 schema, supported extensions, dates, credits, and List cycles
  -> capture target libraryId + committed revision + baselines from one ReadTransaction
  -> run full mutation kernel in uncommitted preview turn -> abort
  -> exit Maintenance -> return move-only LibraryImportPlan + ImportReport

applyLibraryImportPlanAsync(plan)
  -> enter new Import Maintenance interval (consumes one-shot plan even on error)
  -> verify same runtime instance, target libraryId, and committed revision (else Conflict)
  -> stream-reread source file through EOF and require byte-for-byte equality (else Conflict)
  -> run prepared mutation in one WriteTransaction -> commit + settle LibraryChanges
  -> exit Maintenance -> return matching ImportReport
```

Any intervening committed library write invalidates `LibraryImportPlan` (`Conflict` at `LibraryJobs` entry, or `InvalidState` if base revision differs at writer entry), regardless of whether `mode` is `Restore` or `Merge` or `list-only`. Dropping or rejecting a plan writes nothing. Offline `LibraryYamlImporter::*Offline` methods acquire an isolated `WritableMusicLibrary` lease without `LibraryChanges` and must never target a library attached to a live runtime.

## Export destinations

YAML and CLI cover exports check the destination against the open library before serializing YAML or looking up cover bytes ([Decision 0025](../../decision/0025-protect-open-library-storage-during-export.md)). An invalid atomic file path (such as `dir/` on POSIX), a missing parent directory, a link loop or an inspection failure returns `IoError`. For valid file paths the check follows links and rejects these targets with `InvalidInput`:

- Any directory, including a link to a directory.
- The current library's [database and lock files](../../reference/library/storage/database.md#environment), including independent hard links and symbolic links to them.
- The four storage names in the database directory. The reservation includes all ASCII case variants of `.aobus-writer.lock`, even before the first writer creates it.

To protect [audio files](../../decision/0010-never-write-to-audio-files.md), both exporters return `InvalidInput` for a [supported audio extension](../../reference/media/audio-file.md#supported-extensions-and-codecs), even for new files and paths outside the music root. They check the extension of the atomic destination path, not the contents or the name of a link's referent. A recording can still be overwritten through a name with an unrecognized extension, such as a Windows short name ending in `.FLA` instead of `.flac`.

A missing file or a dangling final link is eligible for export unless its name is reserved or has a supported audio extension. [Atomic replacement](../persistence/managed-files.md) replaces an allowed final link itself, not its referent. The check does not lock the destination. It assumes stable working and library directories, stable path bindings and consistent link resolution across mount views. Library storage must be independent of [derived caches](../../reference/persistence/location.md#cross-frontend-derived-caches).

**Known limitation:** Before the writer lock exists, the name reservation does not cover non-ASCII spellings that a filesystem may treat as equivalent. `CoreRuntime` acquires the writer lease before exposing exports, so the identity check also covers those aliases in the CLI and interactive frontends.

## Export modes and baselines

`exportLibraryAsync` reads metadata, tracks, lists, cover descriptors, dictionary strings, and manifest rows from a single `ReadTransaction`, serializes literal YAML without anchors or aliases, and checks `stopToken` per record and once immediately before installation:

| `export-mode` | Curated scalar & Credit metadata                                                           | Custom map & Tags              | Covers & `library.resources`                                               | Technical & manifest facts | Lists                                                 |
| ------------- | ------------------------------------------------------------------------------------------ | ------------------------------ | -------------------------------------------------------------------------- | -------------------------- | ----------------------------------------------------- |
| `delta`       | Scalars/Credits differing from readable file baseline (all non-empty if unreadable/absent) | Full collection when non-empty | Omitted                                                                    | Omitted                    | Included                                              |
| `metadata`    | All non-empty scalars + explicit `credits` list (even empty)                               | Full collection when non-empty | Omitted                                                                    | Omitted                    | Included                                              |
| `full`        | All non-empty scalars + explicit `credits` list (even empty)                               | Full collection when non-empty | Ordered track `covers` (even empty) + deduplicated `resources` descriptors | Included (even zeros)      | Included                                              |
| `list-only`   | No track records                                                                           | No track records               | No track records                                                           | No track records           | Included with URI rank refs (`+ ordinal` on segments) |

- **Cover descriptors and segments:** No mode embeds image bytes; `full` exports SHA-256 digests and lengths from the database without opening audio files. Every track-bearing mode (`delta`, `metadata`, `full`) emits `segment` for CUE segment Tracks so duplicate carrier URIs remain distinct and segment durations can be derived.
- **Title clears and Windows unrepresentable URIs:** Explicit title clears always emit `title: {clear: true}`; `delta` emits `title: ""` for an ordinary blank title only when a readable file baseline has a non-empty title. On Windows, a syntactically valid `LibraryUri` whose component is a reserved device name or ends in `.` or space supplies no file baseline (after validating the music root and reachable prefix; Windows metacharacters such as `:` still fail lookup).

## Restore, Merge, and overlay rules

Every track record in a payload must name a supported audio extension (`FormatRejected` otherwise, even when the file is offline), normalize admitted library text to NFC (`FormatRejected` on malformed UTF-8 or post-NFC custom-key collisions), and keep URI bytes and List filter text byte-exact.

### `Restore` vs `Merge` scope and IDs

- **`Restore`:** Preserves `libraryId` and clears tracks, manifest rows, and lists (`list-only` clears only lists, keeping tracks and manifest rows) inside the import transaction, allocating fresh IDs strictly above every ID the database has ever committed (or starting at `1` in a brand-new database). Baselines depend on payload mode: `full` starts from an empty track without touching disk; `delta` starts from the readable audio file baseline (or empty if absent/unreadable); `metadata` keeps readable file technical properties and embedded covers while clearing file-derived curated metadata, tags, and custom fields. Restore never inherits status or audio identity from cleared rows: `file-size` and `mtime` come from payload keys (or disk stats when omitted and present; `full` records supplying both keys never touch disk), while audio identity stays pending and status defaults to `Available`.
- **`Merge`:** Keeps unmentioned target tracks and lists, matching whole-file records by canonical `LibraryUri` and carrier segments by `(uri, ordinal)` (rejecting whole-file vs carrier collisions without converting forms). Unmatched records create new tracks using Restore's no-row manifest baseline. Matched records overlay the existing target track (refreshing whole-file technical properties from readable media in `delta` and `metadata`, and seeding covers from media in `delta` only when the target track has none), keep the target's observed file status, and preserve its audio fingerprint if and only if both `file-size` and `mtime` (to nanosecond and presence precision) remain unchanged — clearing the identity to pending otherwise.
- **Carrier tracks:** `full` restore validates segment ranges against payload `total-frames` and `segment.sample-rate` without opening media, whereas `delta` and `metadata` reject readable carriers whose live extent or sample rate disagrees with the payload. Carrier `Merge` validates the combined carrier: target extent and sample rate must match, matched ordinals must keep identical ranges, and added ordinals must stay non-overlapping within `total-frames`.

### Field, collection, and cover overlays

- **Scalars and collections:** Present scalars replace the baseline; omitted scalars keep it. For `title`, scalar strings replace text and clear any explicit-clear flag, `{clear: true}` sets blank text with an explicit clear, and omission preserves the baseline's text and clear flag. Collections (`tags`, `custom`, `covers`, `credits`) replace the entire baseline collection when present (an explicit `[]` or `{}` clears it) and preserve the baseline when omitted.
- **Dates, credits, and covers:** `recording-date` stores its partial-date precision when non-empty, clears to absent on empty scalar (`""` or bare `recording-date:`; literal `"null"` and `"~"` are rejected as invalid dates), and preserves baseline when omitted. `full` imports derive `ResourceId` from SHA-256 digests and write descriptors only (declared `byteLength` populates new rows without overwriting counted rows); restored covers render immediately from surviving disk-cache entries or readable carrier files without rescanning ([cover-art delivery](../cover-art-delivery.md)).
- **Lists:** Both `Restore` and `Merge` create every payload List with a fresh `ListId` in payload order, validate acyclicity, and remap parent IDs in a second pass (`Merge` never overwrites existing Lists). Saved-order entries deduplicate to first resolved occurrence via payload track IDs or target manifest `(uri[, ordinal])` lookups; unresolved parent/track references increment `danglingReferencesIgnored`. Non-empty List filters that fail current query compilation are kept byte-exactly and counted in `invalidFiltersKept`, exposing standard runtime source expression errors ([sources and projections](sources-and-projections.md)).

## Alias budget, failure rollback, and interactive confirmation

- **Alias expansion budget:** Each prepare call caps YAML alias/merge expansion to `65,536` copied nodes and `8 MiB` of copied key/value scalar bytes (`FormatRejected` before preview if exceeded; [managed files](../persistence/managed-files.md)). Explicit duplicate keys or multi-source merge collisions are non-portable and must pass strict version-1 validation after resolution.
- **Atomicity, `StorageFull`, and publication:** Any pre-commit validation, record-size, or commit failure (including `StorageFull` if LMDB map capacity fills during Restore after preview succeeded) aborts the entire transaction without changing content or revision. Live `Restore` publishes `libraryReset = true` with empty ID vectors; live `Merge` publishes `libraryReset = false` with `tracksInserted`, `tracksUpdated` in `tracksMutated` (including every existing segment of a CUE carrier whose `file-size` or `mtime` changed), and `listsCreated` in `listsUpserted`. Post-commit publication faults follow the live fatal contract ([mutation and publication](mutation-and-publication.md), [failure and reporting](../failure-and-reporting.md)).
- **Interactive and CLI confirmation:** Shared `LibraryTransferPresentation` orders export modes as `delta`, `metadata`, `full` (default), and `list-only`, and formats destructive Restore confirmations from `ImportReport` (`payloadVersion`, stable machine `payloadMode` token, `targetScope`, create/update/delete counts, `danglingReferencesIgnored`, and `invalidFiltersKept`). GTK and WinUI require explicit confirmation before applying a prepared Restore plan (WinUI defaults import to `merge`), while CLI requires `--confirm-destructive-restore` and prepares and applies its plan within the same invocation. The CLI uses `ImportReport::hasNonUtf8TrackUri` to warn on stderr about [legacy non-UTF-8 URIs](../../reference/library/format/yaml.md#library-uri) in imported Tracks and resolved List order references without changing the structured report.

## Related documents

- [Library overview](README.md)
- [Structure and storage ownership](structure.md)
- [Mutation, publication, and task execution](mutation-and-publication.md)
- [Scan and audio identity](scan-and-identity.md)
- [Sources and projections](sources-and-projections.md)
- [Library YAML format](../../reference/library/format/yaml.md)
- [Library database](../../reference/library/storage/database.md)
- [Managed files](../persistence/managed-files.md)
- [Failure and reporting](../failure-and-reporting.md)
- [Decision 0015: sequence live-runtime library writes](../../decision/0015-sequence-live-runtime-library-writes.md)
