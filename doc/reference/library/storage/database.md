# Library database

Physical library format version `1` (`kLibraryVersion = 1`) stores a music library in one LMDB 1.0 environment on a little-endian 64-bit host. Entity semantics belong to the [track](../model/track.md) and [list](../model/list.md) references, and media scanning and audio identity belong to [library scan and audio identity](../../../system/library/scan-and-identity.md).

## Environment

Normal application composition opens `<music-root>/.aobus/library`. LMDB 1.0 and 0.9 environments are mutually incompatible; opening an LMDB 0.9 environment fails with LMDB's version-mismatch error before the library version gate runs, and Aobus provides no migration.

The database combines regenerable scan metadata with user-authored Lists, rank overlays, curated metadata, tags, custom metadata, cover references, and persistent Track and List identities; it cannot be reconstructed from audio files alone. Its directory must reside on a locally attached, writable filesystem that supports byte-range locking (each platform's native filesystem, plus exFAT on macOS and Windows):

- Network filesystems and shares (including UNC paths and mapped network drives) are unsupported because neither the lock files nor LMDB's mapped-file locking provides cross-host safety.
- FAT32 is unsupported because its 4 GiB file limit caps `data.mdb` growth; open does not probe the filesystem type in advance.

Integer keys and record fields use little-endian native word order on 64-bit hosts, and every persisted struct has static assertions for size, field offsets, and zero padding. A closed version-1 database moves across Linux x86-64, Windows x64, and macOS when opened by builds using the same layout: LMDB preserves the page size of the host that created `data.mdb` (such as 16 KiB on Apple Silicon and 4 KiB on x86-64), and reinitializes host-specific `lock.mdb` state on the first exclusive open. Because a file copy shares `libraryId` and ID allocation history, a copy and its original must never diverge in active use (see [Metadata records](#metadata-records)); [library YAML](../format/yaml.md) is the portable interchange format across versions and independent databases.

Each process must hold at most one open environment per database path; independent processes may open the same environment concurrently under LMDB locking rules:

- **Database location:** `open()` and `initialize()` reject an empty database path, an embedded NUL or an unpaired Windows UTF-16 surrogate with `InvalidInput` before accessing storage. POSIX paths need not be valid UTF-8. A `..` component in the missing part of a directory path also returns `InvalidInput`: creating a missing directory before `..` could make an existing database reachable only during initialization.
- **Directory aliases:** Link the database directory as a unit. Never share `data.mdb` across active directories through a hard link or symbolic link: the directories would use separate LMDB and Aobus locks for the same data. Admission compares the four storage entries with one another, but does not detect a `data.mdb` shared with another directory.
- **LMDB lock table:** Reserve `lock.mdb` for LMDB. Opening nonempty data can overwrite it even during a preview or if the open fails. If `lock.mdb` exists, admission opens LMDB only after verifying that the entry is a regular file, not a symbolic link, with a hard link count of one. A failed check returns `IoError`, but an exclusive open-lock holder can cause `ResourceBusy` first. To recover a library whose `lock.mdb` is linked:
  1. Close every process using the library or any other directory that shares its `data.mdb` or `lock.mdb`.
  2. If `data.mdb` is also linked to another directory, keep one directory that holds it as a regular file, and reach that library from other locations only by linking the directory as a unit.
  3. In the directory you keep, remove only the linked `lock.mdb` entry, not its target or `data.mdb`. LMDB recreates `lock.mdb` on the next open.
- **Existence gate:** `open(RequireExisting)` returns `NotFound` for missing data, a readable zero-length `data.mdb` or an empty main catalog. `initialize(Preview)` reports `WouldInitialize` in those cases if no writer holds the lease. For missing or zero-length data, both operations leave the directory, data file and lock files uncreated or unchanged. Neither initializes an empty catalog, though opening nonempty data can create or update lock files. An unreadable data file, invalid directory ancestor, dangling link, non-regular storage file or alias between any two of the four storage files returns `IoError`.
- **Open lock (`<database-path>/.aobus-open.lock`):** Every reader and writer acquires a non-blocking whole-file shared lock (`flock` on POSIX, full-range `LockFileEx` on Windows) before opening LMDB and holds it until close. An exclusive holder — reserved for offline upgrade and rollback ([decision 0020](../../../decision/0020-versioning-and-upgrade-policy.md)) — causes `ResourceBusy` even if `data.mdb` is temporarily absent. Admission uses the files protected by the lock, not a stale result from before replacement. Failure to create a required lock file returns `IoError`.
- **Writer lease (`<database-path>/.aobus-writer.lock`):** Write sessions, active write transactions and `initialize(Apply)` hold an exclusive lock. Previews share the lock and report `WouldInitialize` only if the schema is absent while no writer holds the lease. Ordinary `open()` does not compete for the writer lease, including when it finds no schema. Writer-lock contention returns `Conflict` without waiting ([library structure](../../../system/library/structure.md)). Neither Aobus lock file carries a payload or may be moved or deleted while the library is open.
- **Reader slots and durability:** Open configures `MDB_NOTLS`, allows eight named databases, requests `512` reader slots by default (growing smaller persistent lock tables without shrinking larger ones, and reclaiming slots from confirmed exited processes), and flushes every commit to stable storage unless disposable test mode disables `flushCommits`.
- **Map capacity:** Managed capacity reserves at least a 2 GiB virtual map floor and doubles the map on open whenever the recorded peak page extent is within one doubling of filling it, up to a 64 GiB ceiling; it never shrinks a recorded map or resizes a live environment. Pinned map sizes override managed growth for bounded tests while still fitting committed pages. `data.mdb` grows only with pages used by transactions ([LMDB operation](../../../system/persistence/lmdb-operation.md)), returning `StorageFull` when the map fills; rolled-back page extensions remain allocated for reuse on non-sparse volumes such as Windows exFAT.

## Named databases

LMDB 1.0 keys each named database in the main byte-key catalog by its ASCII name plus a terminating NUL byte. Version `1` requires exactly seven named databases (leaving one configured DBI slot spare):

| Database        | Key mode                  | Key                                               | Value                                                                                            |
| --------------- | ------------------------- | ------------------------------------------------- | ------------------------------------------------------------------------------------------------ |
| `meta`          | `MDB_INTEGERKEY` (32-bit) | Fixed record ID (`1`, `2`, `3`)                   | Record `1`: `MetadataHeader`; record `2`: `uint64` revision; record `3`: `IdSpace`               |
| `tracks_hot`    | `MDB_INTEGERKEY` (32-bit) | `TrackId`                                         | `TrackHotHeader`, tag `DictionaryId` array, UTF-8 NFC title, `0..3` zero padding bytes           |
| `tracks_cold`   | `MDB_INTEGERKEY` (32-bit) | `TrackId`                                         | `TrackColdHeader`, optional 4-byte-aligned cold blocks, raw URI bytes, `0..3` zero padding bytes |
| `lists`         | `MDB_INTEGERKEY` (32-bit) | `ListId`                                          | `ListHeader`, `orderTrackIds` array, `name`, `description`, `filter`, `0..3` zero padding bytes  |
| `resources`     | `MDB_INTEGERKEY` (32-bit) | Digest-derived `ResourceId`                       | 36-byte `ResourceDescriptor`                                                                     |
| `dictionary`    | `MDB_INTEGERKEY` (32-bit) | `DictionaryId`                                    | Scalar-valid UTF-8 NFC bytes without a terminator                                                |
| `file_manifest` | Byte key                  | Canonical `LibraryUri` zero-padded to 4-byte unit | `FileManifestHeader`, plus optional CUE carrier `totalFrames` and member `TrackId` array         |

## Keys and identifiers

All integer identifiers are unsigned 32-bit values and reserve `0` as invalid:

- **`TrackId` and `ListId`:** Monotonically allocated above `max(tableLastKey, IdSpace.last*Id)`, starting at `1` and never reused after row deletion or table clear. Exhaustion returns `ResourceExhausted` permanently for that database (exporting to YAML and restoring into a new database starts a fresh ID space). `ListId` allocation stops at `UINT32_MAX - 1` so `UINT32_MAX` remains reserved for virtual All Tracks. `tracks_hot` and `tracks_cold` must have identical nonzero key sets.
- **`ResourceId`:** Derived from the first four bytes of the content's SHA-256 digest read as a big-endian unsigned 32-bit integer, remapping `0` to `1`. Collision resolution probes `(id == UINT32_MAX) ? 1 : (id + 1)` linearly, reusing an occupied slot iff its stored 32-byte digest matches and allocating the first empty slot otherwise. `ResourceId` is local to one database; SHA-256 digests carry identity across [YAML transfer](../format/yaml.md).
- **`DictionaryId`:** Dense committed keys `1..N`. Input text is normalized to UTF-8 NFC before lookup; canonically equivalent text reuses its existing ID, new text appends the next ID, and committed IDs are never deleted or rebound. Aborted transaction-local allocations have no durable identity and may be reused by a later write transaction.
- **Manifest URI key:** Canonical root-relative `LibraryUri` bytes (`1..1,976` bytes), zero-padded to the minimal 4-byte multiple (`4..1,976` bytes). A longer URI returns `ValueTooLarge`. LMDB 1.0 caps keys at `1,978` bytes on 4 KiB pages (the smallest supported host page size); opening a database created with a smaller LMDB key limit returns `NotSupported`.

## Metadata records

`MetadataHeader` (`meta` record `1`) is immutable after environment creation and is exactly 40 bytes:

| Offset | Field            |  Size | Representation                                         |
| -----: | ---------------- | ----: | ------------------------------------------------------ |
|    `0` | `magic`          |  `4B` | `0x42534C52`                                           |
|    `4` | `libraryVersion` |  `4B` | Unsigned 32-bit format version (`1`)                   |
|    `8` | `flags`          |  `4B` | Unsigned 32-bit flags; must be `0`                     |
|   `12` | `reserved`       |  `4B` | Unsigned 32-bit word; must be `0`                      |
|   `16` | `createdTime`    |  `8B` | Signed 64-bit Unix-epoch millisecond timestamp         |
|   `24` | `libraryId`      | `16B` | Random UUID bytes; must not be all zero (the nil UUID) |

`libraryId` identifies this physical database and its ID allocation history; YAML restore into a new database keeps the target database's own `libraryId`.

The library revision (`meta` record `2`) is an unsigned 64-bit integer. Absence represents initial revision `0`; a present record must be 8 bytes in `1..UINT64_MAX - 1` (`0` and `UINT64_MAX` are invalid). Every committed logical write transaction increments the revision atomically; schema initialization and aborted or failed transactions leave it unchanged. Playback statistics must never advance the library revision ([decision 0019](../../../decision/0019-keep-play-statistics-off-the-library-revision.md)).

`IdSpace` (`meta` record `3`) is required and is exactly 8 bytes:

| Offset | Field         | Size | Representation                                                        |
| -----: | ------------- | ---: | --------------------------------------------------------------------- |
|    `0` | `lastTrackId` | `4B` | Unsigned 32-bit highest `TrackId` ever committed (`0` initially)      |
|    `4` | `lastListId`  | `4B` | Unsigned 32-bit highest `ListId` ever committed (`0..UINT32_MAX - 1`) |

Every committed `TrackId` and `ListId` (including IDs allocated and deleted within the same transaction) updates `IdSpace` before commit, and clearing a table preserves both marks. Restoring an older filesystem copy of `data.mdb` rolls `IdSpace` back while keeping the same `libraryId`, allowing re-allocation of previously used IDs; replacing `data.mdb` with an older copy therefore requires deleting `libraryId`-bound playback, workspace, and per-library presentation files ([application managed state](../../persistence/application-config.md)).

## Track records

### Hot record (`tracks_hot`)

`TrackHotHeader` is 36 bytes, 4-byte aligned, with no padding:

| Offset | Field               | Size | Representation                                                           |
| -----: | ------------------- | ---: | ------------------------------------------------------------------------ |
|    `0` | `tagBloom`          | `4B` | Unsigned 32-bit tag bloom filter                                         |
|    `4` | `artistId`          | `4B` | `DictionaryId` (`0` = absent)                                            |
|    `8` | `albumId`           | `4B` | `DictionaryId` (`0` = absent)                                            |
|   `12` | `genreId`           | `4B` | `DictionaryId` (`0` = absent)                                            |
|   `16` | `albumArtistId`     | `4B` | `DictionaryId` (`0` = absent)                                            |
|   `20` | `composerId`        | `4B` | `DictionaryId` (`0` = absent)                                            |
|   `24` | `sampleRate`        | `4B` | Unsigned 32-bit Hertz                                                    |
|   `28` | `year`              | `2B` | Unsigned 16-bit release year                                             |
|   `30` | `titleLength`       | `2B` | Unsigned 16-bit inline UTF-8 NFC title byte length                       |
|   `32` | `tagLengthAndFlags` | `2B` | Bits `15:2`: tag count (`0..16,383`); bit `1`: `0`; bit `0`: title clear |
|   `34` | `bitDepth`          | `1B` | Unsigned 8-bit bits per sample                                           |
|   `35` | `codec`             | `1B` | Unsigned 8-bit `AudioCodec` raw value ([track model](../model/track.md)) |

Bit `0` of `tagLengthAndFlags` marks an explicit title clear and requires `titleLength == 0`; bit `1` must be `0`. Immediately after byte `36` follow `(tagLengthAndFlags >> 2)` 4-byte `DictionaryId` values, `titleLength` scalar-valid UTF-8 NFC title bytes (no terminator), and `0..3` zero padding bytes to a 4-byte multiple.

### Cold record (`tracks_cold`)

`TrackColdHeader` is 32 bytes, 4-byte aligned, with no padding:

| Offset | Field             |  Size | Representation                                                     |
| -----: | ----------------- | ----: | ------------------------------------------------------------------ |
|    `0` | `duration`        |  `4B` | Signed 32-bit milliseconds (`0..2,147,483,647`)                    |
|    `4` | `bitrate`         |  `4B` | Unsigned 32-bit bits per second                                    |
|    `8` | `trackNumber`     |  `2B` | Unsigned 16-bit track number                                       |
|   `10` | `trackTotal`      |  `2B` | Unsigned 16-bit track total                                        |
|   `12` | `discNumber`      |  `2B` | Unsigned 16-bit disc number                                        |
|   `14` | `discTotal`       |  `2B` | Unsigned 16-bit disc total                                         |
|   `16` | `blockOffsets[5]` | `10B` | Five unsigned 16-bit byte offsets from record start (`0` = absent) |
|   `26` | `uriOffset`       |  `2B` | Unsigned 16-bit byte offset from record start to URI bytes         |
|   `28` | `uriLength`       |  `2B` | Unsigned 16-bit canonical `LibraryUri` byte length (`1..1,976`)    |
|   `30` | `channels`        |  `1B` | Unsigned 8-bit channel count                                       |
|   `31` | `reserved8`       |  `1B` | Must be `0`                                                        |

Present extension blocks appear in strictly increasing slot order on 4-byte boundaries before `uriOffset`, followed by `uriLength` raw URI bytes and `0..3` zero padding bytes to a 4-byte multiple. The complete cold record is at most `65,535` bytes (`65,532` bytes after 4-byte alignment), shared across header, blocks, URI, and padding:

| Slot | Domain          | Binary payload                                                                                                                                                                                               |
| ---: | --------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
|  `0` | Cover art       | `N` 8-byte `CoverArtEntry` items: `ResourceId` (`4B`, nonzero), `PictureType` (`1B`, `0..20`), `reserved` (`3B`, zero).                                                                                      |
|  `1` | Work            | 12-byte `TrackWorkBlock`: `workId` (`4B`), `movementId` (`4B`), `movementNumber` (`2B`), `movementTotal` (`2B`). Must be omitted when all four fields are `0`.                                               |
|  `2` | Custom metadata | 8-byte `CustomMetadataBlockHeader` (`entryCount`, `valueOffset`, `payloadLength`, `reserved=0` as `uint16`), `entryCount` 8-byte entries (`keyId` `4B`, `valueOffset` `2B`, `valueLength` `2B`), NFC values. |
|  `3` | Performance     | 4-byte `TrackPerformanceBlock` date prefix + `N` 12-byte `TrackCreditEntry` items (`4 + 12 * N` bytes, no tail padding). Must be omitted when both date and credits are absent.                              |
|  `4` | Segment         | 20-byte `TrackSegmentBlock` for a CUE carrier segment; omitted for a whole-file Track.                                                                                                                       |

`TrackPerformanceBlock` begins with a 4-byte partial proleptic Gregorian recording date (`year` `uint16` at offset `0`, `month` `uint8` at offset `2`, `day` `uint8` at offset `3`; `0000-00-00` when absent, otherwise `year` in `1..9999` with `0` for unspecified month/day and valid calendar bounds), followed by `TrackCreditEntry` items in nondecreasing `CreditKind` order:

| Offset | Field      | Size | Representation                                                                       |
| -----: | ---------- | ---: | ------------------------------------------------------------------------------------ |
|    `0` | `nameId`   | `4B` | Nonzero `DictionaryId` resolving to nonempty, ASCII-trimmed UTF-8 NFC text           |
|    `4` | `roleId`   | `4B` | `0` for absent role, or `DictionaryId` resolving to nonempty, ASCII-trimmed NFC text |
|    `8` | `kind`     | `1B` | `CreditKind` ordinal (`0..11`)                                                       |
|    `9` | `reserved` | `3B` | Must be `0`                                                                          |

Inline title and custom-metadata value bytes must be scalar-valid UTF-8 in NFC; the URI preserves raw canonical path bytes without Unicode normalization. Logical Track mutations maintain hot/cold key parity, dictionary and resource reference existence, and `file_manifest` closure within one root write transaction; numeric-only header updates (`year`, `trackNumber`, `trackTotal`, `discNumber`, `discTotal`) copy and rewrite only modified sides while preserving all other bytes.

## List records

`ListHeader` is 20 bytes, 4-byte aligned, with no padding:

| Offset | Field               | Size | Meaning                                                    |
| -----: | ------------------- | ---: | ---------------------------------------------------------- |
|    `0` | `orderTrackIdCount` | `4B` | Count of 4-byte `TrackId` values in the saved rank overlay |
|    `4` | `nameLength`        | `4B` | UTF-8 NFC name byte length (`<= 65,535`)                   |
|    `8` | `descLength`        | `4B` | UTF-8 NFC description byte length (`<= 65,535`)            |
|   `12` | `filterLength`      | `4B` | Byte-exact scalar-valid UTF-8 filter length (`<= 65,535`)  |
|   `16` | `parentId`          | `4B` | Parent `ListId` (`0` = All Tracks root; `< UINT32_MAX`)    |

Variable regions pack contiguously after byte `20` with `0..3` trailing zero padding bytes:

```text
orderBytes   = orderTrackIdCount * 4
nameOffset   = orderBytes
descOffset   = nameOffset + nameLength
filterOffset = descOffset + descLength
logicalSize  = 20 + filterOffset + filterLength
recordSize   = alignUp4(logicalSize)
```

Saved-order `TrackId` entries must be nonzero, unique, and at most `IdSpace.lastTrackId` (including IDs allocated in the same transaction); stale IDs for deleted Tracks remain valid stored ranks. Non-root `parentId` values must reference an existing List without forming a cycle, and ordinary single-List deletion returns `Conflict` while children exist (explicit subtree deletion removes children before parents). Stored `filter` bytes are syntactically opaque to LMDB admission.

## Resource and dictionary records

Each `resources` value is a 36-byte `ResourceDescriptor` (4-byte aligned, no padding, written in native little-endian layout):

| Offset | Field        |  Size | Representation                                                  |
| -----: | ------------ | ----: | --------------------------------------------------------------- |
|    `0` | `digest`     | `32B` | Raw SHA-256 digest of the encoded image payload (sole identity) |
|   `32` | `byteLength` |  `4B` | Unsigned 32-bit payload byte length                             |

The database stores no image bytes, MIME type, dimensions, or reference count; encoded bytes remain in media files and derived caches ([cover-art delivery](../../../system/cover-art-delivery.md)). Content exceeding `UINT32_MAX` bytes returns `ValueTooLarge`, and exhausting all nonzero `ResourceId` keys returns `ResourceExhausted`. `byteLength` is descriptive metadata and never gates whether content is read; how an existing row's `byteLength` updates depends on writer evidence:

| Evidence | Source                                     | Effect on an existing digest row                       |
| -------- | ------------------------------------------ | ------------------------------------------------------ |
| Counted  | Writer hashed and counted the actual bytes | Updates `byteLength` when the stored value disagrees   |
| Declared | Imported from a `full` YAML resource table | Preserves the existing `byteLength`; creates if absent |

`resources` is append-only in production: unreferenced descriptors remain valid, every stored digest must be unique, and every row must remain reachable from its digest's initial `ResourceId` along an unbroken run of occupied keys (wrapping `UINT32_MAX` to `1`). Deleting a row from the middle of a probe chain creates a hole that open rejects as `CorruptData`.

`dictionary` values are raw scalar-valid UTF-8 NFC bytes with no header or NUL terminator, written in the same LMDB transaction as any record that interns them.

## Manifest records

`FileManifestHeader` is 52 bytes, 4-byte aligned, with no padding:

| Offset | Field                |  Size | Representation                                                              |
| -----: | -------------------- | ----: | --------------------------------------------------------------------------- |
|    `0` | `trackId`            |  `4B` | Owning `TrackId` for a whole-file row; `0` for a carrier row                |
|    `4` | `fileSize`           |  `8B` | Low/high `uint32` halves of unsigned 64-bit byte size                       |
|   `12` | `mtimeSeconds`       |  `8B` | Low/high `uint32` halves of signed 64-bit Unix-epoch seconds (no leap secs) |
|   `20` | `mtimeNanoseconds`   |  `4B` | Unsigned 32-bit sub-second nanoseconds in `[0, 1,000,000,000)`              |
|   `24` | `audioPayloadLength` |  `8B` | Low/high `uint32` halves of unsigned 64-bit audio payload byte length       |
|   `32` | `audioSignature`     | `16B` | Canonical big-endian 128-bit XXH128 digest                                  |
|   `48` | `status`             |  `1B` | `Available = 0`, `Missing = 1`, or `Error = 2`                              |
|   `49` | `hasMtime`           |  `1B` | `1` when modification time is present; `0` when absent                      |
|   `50` | `segmentCount`       |  `2B` | `0` for a whole-file row; `1..99` for a CUE carrier row                     |

`hasMtime = 0` requires `mtimeSeconds == 0` and `mtimeNanoseconds == 0`, keeping absence distinct from the Unix epoch instant (`seconds = 0, nanoseconds = 0, hasMtime = 1`). `audioPayloadLength == 0` paired with an all-zero `audioSignature` denotes pending audio identity; partial identity (only one nonzero) is invalid.

- **Whole-file row (`segmentCount == 0`):** Exactly 52 bytes with nonzero `trackId`.
- **Carrier row (`segmentCount` in `1..99`):** `52 + 8 + 4 * segmentCount` bytes with `trackId == 0`, followed by nonzero little-endian unsigned 64-bit `totalFrames` (exact carrier PCM frame count) and `segmentCount` nonzero member `TrackId` values sorted by strictly increasing CUE ordinal ([CUE sheet](../../media/cue-sheet.md)).

Each carrier member's cold slot `4` holds a 20-byte `TrackSegmentBlock`:

| Offset | Field          | Size | Representation                            |
| -----: | -------------- | ---: | ----------------------------------------- |
|    `0` | `startFrameLo` | `4B` | Low 32 bits of inclusive PCM start frame  |
|    `4` | `startFrameHi` | `4B` | High 32 bits of inclusive PCM start frame |
|    `8` | `frameCountLo` | `4B` | Low 32 bits of nonzero PCM frame count    |
|   `12` | `frameCountHi` | `4B` | High 32 bits of nonzero PCM frame count   |
|   `16` | `ordinal`      | `2B` | CUE `TRACK` number (`1..99`)              |
|   `18` | `reserved`     | `2B` | Must be `0`                               |

Every segment's cold `duration` must equal `floor(frameCount * 1000 / sampleRate)` milliseconds using its hot `sampleRate` (positive and identical across all members of one carrier), and its `[startFrame, startFrame + frameCount)` range must not overflow, exceed `totalFrames`, or overlap another member.

### Carrier mutation

Stored segment ranges, ordinals, shared sample rates, and carrier `totalFrames` are immutable once created. Ordinary Track updates and manifest-fact refreshes preserve segment blocks, member lists, and `totalFrames`; single-Track create and relink reject segment Tracks. Carrier relink moves all remaining members atomically to a new URI, and deleting a segment Track removes its ID from the carrier's member list (retaining a valid 1-member carrier until the final member is deleted, which removes the manifest row).

## Validation rules

Both `open()` and `initialize()` (preview or apply) validate an existing non-empty database in one coherent initialization transaction before reporting success or exposing any store:

1. **Main catalog and version gate:** Validates byte-key flags on the main database, reads the 8-byte `meta` magic/version prefix, and returns `NotSupported` for `libraryVersion > 1` or `CorruptData` for invalid magic or `libraryVersion == 0` before checking version-1 catalog closure or named-DBI flags.
2. **Schema and metadata closure:** Requires exact 40-byte `MetadataHeader` (`flags == 0`, `reserved == 0`, non-nil `libraryId`), the exact seven named databases with their required key flags, optional 8-byte revision in `1..UINT64_MAX - 1`, and 8-byte `IdSpace` with `lastListId <= UINT32_MAX - 1`.
3. **Store and cross-store invariants:** Validates `resources` (4-byte nonzero keys, 36-byte rows, unique digests, unbroken probe chains), `dictionary` (dense `1..N` keys, unique scalar-valid UTF-8 NFC), `tracks_hot` and `tracks_cold` (identical nonzero keys `<= lastTrackId`, canonical alignment/padding, valid blocks, UTF-8 NFC text, resolved `DictionaryId` and `ResourceId` references), bidirectional Track-to-manifest closure (`sum(max(1, segmentCount)) == trackCount`, valid carrier ordinals/extents/sample rates), and `lists` (nonzero keys `<= lastListId`, canonical layout, UTF-8 text limits, unique nonzero `orderTrackIds <= lastTrackId`, existing cycle-free parents).

Any violation returns `CorruptData` with no partial library exposure. Validation runs in linear time relative to row counts and total byte size.

### View safety

Directly constructed raw `TrackView` and `ListView` instances run a constant-time structural bounds gate (`isHotValid()`, `isColdValid()`, `isValid()`) without scanning variable-length entries. On an open `MusicLibrary`, point-read `nullopt` means key absence only; encountering a structurally invalid row after open violates the admitted storage invariant and aborts immediately ([library structure](../../../system/library/structure.md)). Mapped record views borrow bytes from the active LMDB transaction and must not outlive it, and any write within a write transaction may invalidate previously borrowed views ([LMDB operation](../../../system/persistence/lmdb-operation.md)).

## Compatibility and versioning

Open accepts only version `1` and never relabels, migrates, or deletes an unsupported database automatically. A `NotSupported` newer-version error instructs the user to open the database with the build that wrote or upgraded it and warns that rescanning from media files loses database-only tags, Lists, and custom metadata.

Version `1` is unreleased (`kLastReleasedLibraryVersion = 0`): pre-release development builds used earlier layouts under versions `1..10` and may still amend version `1` before the first public release without a version bump or dual reader. Move pre-release data across incompatible development builds via [library YAML](../format/yaml.md) exported by the writing build. Stored List `filter` bytes carry no separate version, so incompatible changes to accepted [predicate language](../../query/predicate-language.md) semantics ([query evaluation](../../../system/query-evaluation.md)) also constitute storage format changes. After the first release, `kLibraryVersion` advances at most once per release and later releases upgrade every released version through an explicit confirmed offline upgrade ([decision 0020](../../../decision/0020-versioning-and-upgrade-policy.md), [library format changes](../../../development/library-format-changes.md)).

## Related documents

- [Track model](../model/track.md)
- [List model](../model/list.md)
- [Library YAML format](../format/yaml.md)
- [Predicate language](../../query/predicate-language.md)
- [Cover-art resource delivery](../../../system/cover-art-delivery.md)
- [Library structure](../../../system/library/structure.md)
- [Library mutation and publication](../../../system/library/mutation-and-publication.md)
- [Library scan and audio identity](../../../system/library/scan-and-identity.md)
- [LMDB operation](../../../system/persistence/lmdb-operation.md)
- [Persistence and managed state](../../../system/persistence/README.md)
