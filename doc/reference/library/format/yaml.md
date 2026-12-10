# Library YAML format

Library YAML version `1` (`kYamlFormatVersion = 1`) is the portable interchange format for backing up, restoring, and merging Aobus library metadata, Lists, and cover-art resource descriptors. Transfer modes, overlay baselines, atomicity, and change publication belong to [library YAML transfer](../../../system/library/yaml-transfer.md), and CLI flags belong to the [CLI command reference](../../cli/command.md).

## Document root

Every schema-defined field name and multiword enum token uses lowercase hyphen-separated words (`export-mode`, `list-only`). User-defined keys inside a Track's `custom` map are exempt except for reserved names ([Credits](#credits)).

The root is a closed mapping:

```yaml
version: 1
export-mode: full
library:
  resources: []
  tracks: []
  lists: []
```

| Field         | Required | Emitted    | Accepted values                                               |
| ------------- | -------- | ---------- | ------------------------------------------------------------- |
| `version`     | Yes      | Always `1` | Unsigned 32-bit integer; only `1` is accepted                 |
| `export-mode` | Yes      | Always     | `delta`, `metadata`, `full`, or `list-only`                   |
| `library`     | Yes      | Always     | Closed mapping containing only `resources`, `tracks`, `lists` |

Collection presence is governed by `export-mode` (even when a sequence is empty):

| `export-mode`       | `library.resources` | `library.tracks`  | `library.lists`   |
| ------------------- | ------------------- | ----------------- | ----------------- |
| `full`              | Required sequence   | Required sequence | Required sequence |
| `delta`, `metadata` | Forbidden           | Required sequence | Required sequence |
| `list-only`         | Forbidden           | Forbidden         | Required sequence |

No mode embeds raw image bytes. Unknown root or `library` keys and missing required sequences reject the document.

## Library URI

A `uri` names one file beneath the music root. Parsing replaces backslashes with forward slashes and applies lexical normalization; the normalized string must be non-empty, at most `1,976` bytes (`LibraryUri::kMaxLength`), relative, free of root names, leading or trailing separators, surviving `..` segments, and C0/DEL control characters. Percent signs are literal characters (`%2e%2e` is never decoded).

Canonical URIs use forward slashes without Unicode normalization so path bytes retain filesystem identity. File-access boundaries resolve URIs against the weakly canonical music root, permitting absent non-symlink destination suffixes (for offline metadata restore) while rejecting symlinks that escape the root or dangle.

## Library text scalars

Track text metadata, tag names, custom-metadata keys and values, and List `name`, `description`, and `filter` scalars must be scalar-valid UTF-8 (malformed sequences reject the document and are never replaced with U+FFFD). Import normalizes display text to UTF-8 NFC and checks core byte ceilings after normalization; List `filter` text remains byte-exact because its URI literals carry filesystem identity.

Schema text scalars disable YAML implicit typing: unquoted `null`, `~`, `true`, `yes`, `007`, `0x1F`, and `1e3` are read as literal text unless a specific field defines an empty or null sentinel (`recording-date`, credit `role`, `mtime`). Custom-metadata keys within one Track must be unique both raw and after NFC normalization; canonically equivalent tag spellings collapse into one tag set member.

## Track records

Each element of `library.tracks` is a closed mapping:

| Field            | Required | Type                                                          | Emission summary                                                    |
| ---------------- | -------- | ------------------------------------------------------------- | ------------------------------------------------------------------- |
| `id`             | No       | Unsigned 32-bit integer                                       | Always emitted (nonzero source-local ID for list `order` mapping)   |
| `uri`            | Yes      | Library URI string (supported audio extension required)       | Always emitted                                                      |
| Text metadata    | No       | Scalar string                                                 | Mode-dependent ([Text metadata](#text-metadata))                    |
| `title`          | No       | Scalar string or `{clear: true}`                              | Mode-dependent ([Text metadata](#text-metadata))                    |
| Numeric metadata | No       | Unsigned 16-bit integer                                       | Mode-dependent ([Numeric metadata](#numeric-metadata))              |
| `recording-date` | No       | Partial-date string or empty clear scalar                     | Mode-dependent ([Recording date](#recording-date))                  |
| `credits`        | No       | Sequence of `{name, kind, role?}` maps                        | Always in `full`/`metadata`; diff from baseline in `delta`          |
| `custom`         | No       | Mapping of string keys to string values                       | Emitted when non-empty                                              |
| `segment`        | No       | Closed CUE segment mapping                                    | Emitted on every segment Track in every track-bearing mode          |
| `tags`           | No       | Sequence of scalar strings                                    | Emitted when non-empty                                              |
| `play-count`     | No       | Unsigned 32-bit integer, at least `1`                         | Every track-bearing mode, for a played Track                        |
| `last-played`    | No       | Signed 64-bit integer, at least `1`                           | Every track-bearing mode, for a played Track                        |
| `covers`         | No       | Sequence of `{type, resource}` maps                           | `full` only (empty sequence clears/records no covers)               |
| Technical fields | No       | Typed scalars ([Technical properties](#technical-properties)) | `full` (`duration` also emitted for segments in `delta`/`metadata`) |
| `file-size`      | No       | Unsigned 64-bit integer                                       | `full` (`0` when no manifest row exists)                            |
| `mtime`          | No       | Closed `{seconds, nanoseconds}` map or explicit YAML null     | `full` (explicit null when modification time is unknown)            |

`mtime` encodes a Unix/POSIX instant: signed 64-bit `seconds` from `1970-01-01 00:00:00 UTC` (excluding leap seconds) and `nanoseconds` in `[0, 1,000,000,000)`. Explicit YAML `null` means unknown modification time, distinct from epoch `{seconds: 0, nanoseconds: 0}`.

Duplicate nonzero payload `id` values reject the document (`0` or omitted `id` creates no List-order mapping). Every `uri` must have a supported extension from [supported audio files](../../media/audio-file.md). Multiple Track records may share one canonical `uri` only when all carry `segment` with distinct ordinals and identical file facts and carrier extent.

### Text metadata

Scalar text fields are `artist`, `album`, `album-artist`, `genre`, `composer`, `work`, and `movement` (maximum `65,535` NFC bytes where bounded by core storage).

A `title` scalar (`title: ""`, `title: ''`, `title:`, or nonempty text) sets the title string and clears any explicit-clear flag; `title: true`, `title: null`, and `title: ~` store those literal strings. Only the closed map `title: {clear: true}` (with lowercase scalar text `true`) records a persistent explicit title clear ([library YAML transfer](../../../system/library/yaml-transfer.md)).

### Numeric metadata

Unsigned 16-bit integer fields are `year`, `track-number`, `track-total`, `disc-number`, `disc-total`, `movement-number`, and `movement-total`.

### Recording date

`recording-date` is a scalar partial proleptic Gregorian date formatted canonically as `YYYY`, `YYYY-MM`, or `YYYY-MM-DD` with zero-padded components and years `0001..9999`, preserving exact stored precision without inferring values from `year`. Empty scalar text (`recording-date:`, `''`, or `""`) clears a stored date; literal `null` or `~`, remaining whitespace inside a quoted scalar, year `0000`, and invalid calendar dates (such as `1981-02-30`) reject the document in preflight with `FormatRejected`. Omitting `recording-date` preserves the mode baseline.

### Credits

`credits` is a sequence of closed mappings:

```yaml
credits:
  - name: Example Orchestra
    kind: ensemble
  - name: Anne Example
    kind: soloist
    role: violin
```

`name` and `kind` are required scalars; `role` is optional. Accepted `kind` tokens (and canonical export grouping order) are `conductor`, `ensemble`, `soloist`, `performer`, `lyricist`, `arranger`, `writer`, `producer`, `engineer`, `mixer`, `dj-mixer`, and `remixer`. Within-kind order and duplicate entries are preserved without deduplication.

Leading and trailing ASCII whitespace (` `, `\t`, `\r`, `\n`, `\f`, `\v`, excluding U+00A0 NBSP) is trimmed on `name` and `role` before UTF-8 validation and NFC normalization. Blank names reject the document; omitted or ASCII-blank `role` means absent role (while literal `null` and `~` are preserved as role text). `credits: []` clears all credits, whereas omitting `credits` preserves the mode baseline.

Exact case-sensitive NFC matches to `credits`, `play-count`, `last-played`, or any [runtime TrackField ID](../model/track-field.md) (such as `sample-rate` or `album-artist`, but not `Credits` or `albumArtist`) are reserved and forbidden inside `custom`: import rejects them with `FormatRejected`, and export fails with `InvalidState` rather than emitting an unimportable document if core storage contains one.

### Play statistics

`play-count` is the number of counted plays, and `last-played` is the instant the most recent one counted, in Unix-epoch milliseconds (UTC). A Track that was never played has neither field. A record carries both or neither, each at least `1`; one without the other, a zero, a negative instant, or a value that is not an integer of the field's width rejects the document with `FormatRejected`.

Both fields are emitted together whenever the Track has been played, in `full`, `metadata`, and `delta` alike: no media file can supply them, so `delta` carries the stored values rather than a difference. How Restore and Merge apply them belongs to [library YAML transfer](../../../system/library/yaml-transfer.md).

### Technical properties

| Field         | Type                    | Units and accepted values                                                  |
| ------------- | ----------------------- | -------------------------------------------------------------------------- |
| `duration`    | Unsigned 32-bit integer | Milliseconds, up to `2,147,483,647` (`TrackDuration` signed 32-bit max)    |
| `bitrate`     | Unsigned 32-bit integer | Bits per second                                                            |
| `sample-rate` | Unsigned 32-bit integer | Hertz                                                                      |
| `codec`       | Scalar string           | Case-insensitive `UNKNOWN`, `FLAC`, `ALAC`, `WAV`, `AAC`, `MP3`, or `Opus` |
| `channels`    | Unsigned 8-bit integer  | Channel count                                                              |
| `bit-depth`   | Unsigned 8-bit integer  | Bits per sample                                                            |

Values of `duration` above `2,147,483,647` ms or unknown `codec` tokens reject the document with `FormatRejected`.

### Segment

`segment` is a closed mapping emitted on every CUE segment Track across `full`, `metadata`, and `delta` modes. Only `.flac` and `.wav` URIs (ASCII case-insensitive) may carry `segment`:

| Field          | Required | Type                                                                                       |
| -------------- | -------- | ------------------------------------------------------------------------------------------ |
| `ordinal`      | Yes      | Unsigned 16-bit CUE track number (`1..99`)                                                 |
| `start-frame`  | Yes      | Unsigned 64-bit inclusive PCM start frame                                                  |
| `frame-count`  | Yes      | Unsigned 64-bit nonzero PCM frame count                                                    |
| `total-frames` | Yes      | Unsigned 64-bit carrier frame extent (identical across all segments of one URI)            |
| `sample-rate`  | Yes      | Unsigned 32-bit positive Hertz (identical across all segments and top-level `sample-rate`) |

Present `duration` (always emitted on segment records) must equal `floor(frame-count * 1000 / sample-rate)`. Empty, overflowing, out-of-extent, or overlapping ranges reject the document.

### Resource and cover records

In `full` mode, `library.resources` lists exactly the descriptors referenced by exported Tracks, sorted in ascending `digest` order:

| Surface             | Field      | Type and rules                                                                      |
| ------------------- | ---------- | ----------------------------------------------------------------------------------- |
| `library.resources` | `digest`   | Required 64-character lowercase hexadecimal SHA-256 digest (unique across table)    |
| `library.resources` | `length`   | Required unsigned 32-bit integer byte length                                        |
| Track `covers`      | `type`     | Required unsigned 32-bit APIC/FLAC picture type in `0..20`                          |
| Track `covers`      | `resource` | Required 64-character lowercase hex digest matching an entry in `library.resources` |

The resource graph must close in both directions: dangling `covers[].resource` digests, unreferenced `library.resources` rows, duplicate digests, uppercase hex, out-of-range picture types, or `resources`/`covers` outside `full` mode reject the document.

## List records

Each element of `library.lists` is a closed mapping:

| Field         | Required | Type and rules                                                                  |
| ------------- | -------- | ------------------------------------------------------------------------------- |
| `id`          | Yes      | Unique nonzero unsigned 32-bit payload List ID                                  |
| `parent-id`   | No       | Unsigned 32-bit payload List ID (`0` or omitted = All Tracks root; no cycles)   |
| `name`        | Yes      | Scalar UTF-8 string (`<= 65,535` NFC bytes)                                     |
| `description` | No       | Scalar UTF-8 string (`<= 65,535` NFC bytes; omitted by exporter when empty)     |
| `filter`      | No       | Byte-exact UTF-8 [predicate](../../query/predicate-language.md) (`<= 65,535` B) |
| `order`       | No       | Sequence of rank references (omitted by exporter when empty)                    |

A `filter` that fails query parsing is still imported byte-exactly and counted in `invalidFiltersKept` so backups remain restorable. `order` items accept four shapes:

```yaml
order:
  - 42
  - id: 42
  - uri: music/example.flac
  - uri: music/image.flac
    ordinal: 9
```

Scalar integers and `{id: N}` maps reference Track payload `id` values (`ordinal` is forbidden with `id`); `{uri: ..., ordinal?: 1..99}` maps resolve against the target manifest (used by `list-only` exports; omitting `ordinal` matches whole-file Tracks only). Dangling `parent-id`, `id`, and `uri` references are ignored and counted in the import report; duplicate resolved `TrackId` ranks collapse to their first occurrence.

## Validation rules

Import validates the complete document before mutating storage and returns `FormatRejected` on malformed YAML, unsupported or `0` `version`, forbidden or missing mode collections, unknown or duplicate keys in closed maps, malformed URIs or unsupported audio extensions, invalid UTF-8 or exceeded storage byte limits, invalid `mtime` or `recording-date` or `credits`, an incomplete or invalid `play-count`/`last-played` pair, reserved `custom` keys, invalid or overlapping `segment` definitions, parent cycles, ambiguous `order` maps, or unclosed `resources`/`covers` graphs.

## Compatibility and versioning

Import accepts `version: 1` only. Versions above `1` fail with `FormatRejected` and a message instructing the user to import with the exporting build (warning that media rescanning does not recover tags, Lists, or custom fields); version `0` fails without that upgrade hint.

Version `1` is unreleased (`kLastReleasedYamlFormatVersion = 0`): earlier development schemas (`1..8`) are unsupported without autodetection or dual readers, and version `1` may still be amended before the first public release. Document `version` also governs the [predicate language](../../query/predicate-language.md) meaning of `filter` strings. At the first release, version-1 golden YAML fixtures freeze as import inputs, `kYamlFormatVersion` increments at most once per subsequent release, and every later release imports all released versions without losing curation ([decision 0020](../../../decision/0020-versioning-and-upgrade-policy.md), [library format changes](../../../development/library-format-changes.md)).

## Examples

```yaml
version: 1
export-mode: full
library:
  resources:
    - digest: 3a7bd3e2360a3d29eea436fcfb7e44c735d117c42d1c1835420b6b9942dd4f1b
      length: 174829
  tracks:
    - id: 42
      uri: music/example.flac
      title: Example
      album-artist: Ensemble
      track-number: 1
      recording-date: 1981-05-12
      credits:
        - name: Keith
          kind: performer
          role: Guitar
      tags: [favorite]
      custom:
        mood: focused
      covers:
        - type: 3
          resource: 3a7bd3e2360a3d29eea436fcfb7e44c735d117c42d1c1835420b6b9942dd4f1b
      duration: 180000
      bitrate: 900000
      sample-rate: 96000
      codec: FLAC
      channels: 2
      bit-depth: 24
      file-size: 12345678
      mtime:
        seconds: 1700000000
        nanoseconds: 123456789
  lists:
    - id: 7
      parent-id: 0
      name: Favorites
      filter: "#favorite"
      order: [42]
```

## Related documents

- [Library YAML transfer](../../../system/library/yaml-transfer.md)
- [Managed files and YAML serialization](../../../system/persistence/managed-files.md)
- [Library database](../storage/database.md)
- [Track model](../model/track.md)
- [List model](../model/list.md)
- [Predicate language](../../query/predicate-language.md)
