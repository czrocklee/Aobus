# Track model

A Track is the logical unit of playable audio and curated metadata in an Aobus library, representing either a whole audio file or one segment of a [CUE sheet](../../media/cue-sheet.md) carrier. Physical byte layout belongs to [library database version 1](../storage/database.md), portable field names belong to [library YAML version 1](../format/yaml.md), and application presentation/query bridges belong to the [runtime track field catalog](track-field.md).

Zero numeric scalars and `0` IDs represent unknown or absent values unless noted below.

## Curated metadata

| Field           | Logical type                                  | Storage location                                        |
| --------------- | --------------------------------------------- | ------------------------------------------------------- |
| Title           | UTF-8 NFC text + optional explicit clear flag | Hot inline text (`<= 65,535` B) and `tagLengthAndFlags` |
| Artist          | UTF-8 NFC text                                | Hot `DictionaryId`                                      |
| Album           | UTF-8 NFC text                                | Hot `DictionaryId`                                      |
| Album artist    | UTF-8 NFC text                                | Hot `DictionaryId`                                      |
| Genre           | UTF-8 NFC text                                | Hot `DictionaryId`                                      |
| Composer        | UTF-8 NFC text                                | Hot `DictionaryId`                                      |
| Work            | UTF-8 NFC text                                | Cold work-block `DictionaryId`                          |
| Movement        | UTF-8 NFC text                                | Cold work-block `DictionaryId`                          |
| Recording date  | Optional partial proleptic Gregorian date     | Cold performance-block prefix (`year`, `month`, `day`)  |
| Credits         | Ordered list of `(name, kind, role?)`         | Cold performance-block tail (`DictionaryId`s + `kind`)  |
| Year            | Unsigned 16-bit integer                       | Hot header                                              |
| Disc number     | Unsigned 16-bit integer                       | Cold header                                             |
| Disc total      | Unsigned 16-bit integer                       | Cold header                                             |
| Track number    | Unsigned 16-bit integer                       | Cold header                                             |
| Track total     | Unsigned 16-bit integer                       | Cold header                                             |
| Movement number | Unsigned 16-bit integer                       | Cold work block                                         |
| Movement total  | Unsigned 16-bit integer                       | Cold work block                                         |

Work and performance are independent optional storage blocks (omitted when all fields in that block are empty/zero) rather than relational Work or Performance entities. Credits are the sole stored authority for all twelve participant kinds (`Conductor`, `Ensemble`, `Soloist`, `Performer`, `Lyricist`, `Arranger`, `Writer`, `Producer`, `Engineer`, `Mixer`, `DJ-mixer`, `Remixer`); Conductor, Ensemble, and Soloist table fields are read-only projections ([track browsing](../../../system/presentation/track-browsing.md)), while Composer, Artist, and Album artist remain independent scalar fields.

A title is nonempty, ordinarily empty, or explicitly cleared. The explicit-clear flag instructs [YAML transfer](../../../system/library/yaml-transfer.md) to emit `title: {clear: true}` rather than falling back to media tags; display, sorting, and queries read only the title text. Rescanning, relinking, and missing-file updates preserve both title text and clear state.

## Tags and custom metadata

- **Tags:** Unordered set of UTF-8 NFC `DictionaryId` values in the hot record (up to `16,383` tags) paired with a 32-bit acceleration bloom filter. Canonically equivalent spellings collapse to one dictionary ID; tag mutations use dedicated add/remove commands ([library mutation and publication](../../../system/library/mutation-and-publication.md)).
- **Custom metadata:** Ordered key/value entries in the cold custom block, with UTF-8 NFC `DictionaryId` keys and inline UTF-8 NFC values. Canonically equivalent key spellings share one `DictionaryId`.

## Technical properties

| Field           | Logical type                   | Units or domain                                                             | Storage location |
| --------------- | ------------------------------ | --------------------------------------------------------------------------- | ---------------- |
| `duration`      | Signed 32-bit millisecond span | `0..2,147,483,647` ms (negative values rejected with `InvalidInput`)        | Cold header      |
| `bitrate`       | Unsigned 32-bit integer        | Bits per second                                                             | Cold header      |
| `sample-rate`   | Unsigned 32-bit integer        | Hertz                                                                       | Hot header       |
| `codec`         | `AudioCodec`                   | Audio encoding ([Codec values](#codec-values))                              | Hot header       |
| `channels`      | Unsigned 8-bit integer         | Channel count                                                               | Cold header      |
| `bit-depth`     | Unsigned 8-bit integer         | Bits per sample                                                             | Hot header       |
| `file-path`     | Canonical `LibraryUri`         | Music-root-relative path (`1..1,976` raw UTF-8 bytes, never NFC-normalized) | Cold URI         |
| `file-size`     | Unsigned 64-bit integer        | Bytes                                                                       | Manifest         |
| `modified-time` | Optional `FileTimestamp`       | Signed 64-bit Unix seconds + nanoseconds `< 10^9` (rendered in local/UTC)   | Manifest         |

## Segment

Whole-file Tracks have no segment block. A CUE segment Track carries:

| Field         | Logical type              | Meaning                                                                  |
| ------------- | ------------------------- | ------------------------------------------------------------------------ |
| `ordinal`     | Unsigned 16-bit (`1..99`) | CUE `TRACK` number (stable across rescans; distinct from `track-number`) |
| `start-frame` | Unsigned 64-bit           | Inclusive PCM start frame in the carrier                                 |
| `frame-count` | Unsigned 64-bit (`> 0`)   | Exclusive-end length in PCM frames                                       |

Carrier `totalFrames` lives on the shared manifest row, and cold `duration` is deterministically derived as `floor(frame-count * 1000 / sample-rate)` milliseconds from the hot `sample-rate`.

## Codec values

`AudioCodec` names the audio encoding rather than container or file extension:

| Enumerator | Raw byte | Canonical / YAML token |
| ---------- | -------: | ---------------------- |
| `Unknown`  |      `0` | `UNKNOWN`              |
| `Flac`     |      `1` | `FLAC`                 |
| `Alac`     |      `2` | `ALAC`                 |
| `Wav`      |      `3` | `WAV`                  |
| `Aac`      |    `128` | `AAC`                  |
| `Mp3`      |    `129` | `MP3`                  |
| `Opus`     |    `130` | `Opus`                 |

Formatting emits the canonical token, parsing is ASCII case-insensitive, and unknown raw storage bytes decode as `Unknown`.

## Cover art

Each Track holds an ordered sequence of `(ResourceId, PictureType)` entries referencing SHA-256 descriptors in `resources` ([library database](../storage/database.md)). `PictureType` uses the APIC/FLAC numeric vocabulary `0` (`Other`) through `20` (`PublisherLogo`), normalizing unknown imported media picture types to `Other`. Primary cover selection picks the first `FrontCover` (`3`), falling back to the first entry if present. Only media scans and `full` YAML imports write Track cover sequences.

## Validation rules

### Metadata input values

- **`RecordingDate`:** Stores `year`, `month`, and `day` with `0` for unspecified trailing components (`0000-00-00` = absent; present years `0001..9999` must form valid proleptic Gregorian dates). Canonical parsing accepts only `YYYY`, `YYYY-MM`, and `YYYY-MM-DD` without trimming or empty-input clear; exact equality includes precision (`1981` != `1981-01`), whereas query predicates define separate literal-precision operators ([predicate language](../../query/predicate-language.md)). Never inferred from `Year`, `DATE`, `YEAR`, or ID3 `TDRC`.
- **`Credits`:** Normalization trims only ASCII whitespace (` `, `\t`, `\r`, `\n`, `\f`, `\v`; U+00A0 NBSP is preserved) from `name` and `role`, validates scalar UTF-8, normalizes to NFC, rejects blank `name` or invalid `CreditKind`, converts blank `role` to absent, and stably groups entries in `CreditKind` order (`Conductor`, `Ensemble`, `Soloist`, `Performer`, `Lyricist`, `Arranger`, `Writer`, `Producer`, `Engineer`, `Mixer`, `DJ-mixer`, `Remixer`). Duplicate entries and within-kind ordering are preserved and participate in edit/undo/interchange equality ([authoring](../../../system/presentation/authoring.md)). Roles are descriptive text and are not independently queryable, sortable, or groupable.
- **Record bounds:** Builder preflight validates UTF-8, canonical URI rules, duration bounds (`0..2,147,483,647` ms; `ValueTooLarge` above), post-NFC inline text sizes, and the `65,535`-byte cold-record limit before interning dictionary strings or creating resource descriptors.

## Compatibility and versioning

Changing a persisted field width, `AudioCodec` raw value, `CreditKind` ordinal, or cold-block layout after the first release requires a library format version increment ([library database](../storage/database.md), [decision 0020](../../../decision/0020-versioning-and-upgrade-policy.md)).

## Related documents

- [Library database](../storage/database.md)
- [Library YAML format](../format/yaml.md)
- [Runtime track field catalog](track-field.md)
- [Supported audio files](../../media/audio-file.md)
- [CUE sheet](../../media/cue-sheet.md)
- [Predicate language](../../query/predicate-language.md)
- [Library sources and projections](../../../system/library/sources-and-projections.md)
