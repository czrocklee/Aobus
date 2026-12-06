# Supported audio files

This page defines the audio file extensions, `ao::media::file::Visitor` emission order, metadata/credit/cover tag mappings, technical properties, and encoded audio payload boundaries used by library scanning and audio identity.
Container parsing and borrowed-buffer lifetimes belong to [media reading](../../system/media-reading.md); PCM decoding belongs to [decoding and PCM](../../system/playback/decoding-and-pcm.md).

## Supported extensions and codecs

`ao::media::file::File::isSupported()` and `File::open()` share a case-insensitive extension table:

| Extension | Reader / container           | `AudioCodec` emitted                                             |
| --------- | ---------------------------- | ---------------------------------------------------------------- |
| `.flac`   | FLAC                         | `Flac`                                                           |
| `.mp3`    | MPEG audio with optional ID3 | `Mp3`                                                            |
| `.m4a`    | MP4 audio                    | `Alac` for `alac`; `Aac` for `mp4a`; otherwise no codec callback |
| `.wav`    | RIFF/WAVE                    | `Wav`                                                            |
| `.opus`   | Ogg Opus                     | `Opus`                                                           |

All other extensions — including `.mp4`, ADTS `.aac`, `.alac`, `.ogg` (container-ambiguous; Vorbis is unsupported), images, and playlists — are unrecognized by scanning and return `NotSupported` from `File::open()`.

## Visitor surface and order

A successful `File::visit()` emits present values in fixed order; a required container/payload error emits no callbacks at all:

1. `TextField`: `Title`, `Artist`, `Album`, `AlbumArtist`, `Composer`, `Genre`, `Work`, `Movement`.
2. `NumberField`: `Year`, `TrackNumber`, `TrackTotal`, `DiscNumber`, `DiscTotal`, `MovementNumber`, `MovementTotal`.
3. Technical properties: `codec`, `duration`, `bitrate`, `sampleRate`, `channels`, `bitDepth`, then `exactFrameCount` (when exact PCM frame extent is known).
4. `cueSheet`: each distinct non-empty embedded textual CUE sheet in first-seen order (byte-exact comparison, preserving case and whitespace).
5. `picture`: cover images in source order.
6. `visitCredits`: one synchronous span of source-ordered `{name, kind, role}` entries when non-empty.

Empty `TextField` strings, `0` numeric/technical values, `AudioCodec::Unknown`, unknown exact extents, and rejected pictures emit no callback. Borrowed spans and `std::string_view` callbacks remain valid for the lifetime of the backing `File` (preserved across `File` moves). Declared legacy encodings are converted to UTF-8 without replacement-character repair; library admission rejects malformed UTF-8 and normalizes valid text to NFC.

## Source field mapping

FLAC/Vorbis keys, MP4 `mdta`/freeform names, and ID3 `TXXX` keys match ASCII case-insensitively. Opus reads its `OpusTags` Vorbis comment list with the FLAC/Vorbis rules. WAVE embedded `id3 ` / `ID3 ` chunks support the full ID3v2 column (`INFO` carries no credits or covers). `Conductor`, `Ensemble`, `Soloist`, and all `credits` rows emit `visitCredits` entries rather than `TextField` callbacks.

| Visitor target           | FLAC / Vorbis / Opus                                                   | MP4 (`ilst` / `mdta` / `com.apple.iTunes` freeform)                       | ID3v2                                                     | WAVE `INFO`              |
| ------------------------ | ---------------------------------------------------------------------- | ------------------------------------------------------------------------- | --------------------------------------------------------- | ------------------------ |
| `Title`                  | `TITLE`                                                                | `©nam`; `mdta` `title`                                                    | `TIT2`                                                    | `INAM`                   |
| `Artist`                 | `ARTIST`                                                               | `©ART`; `mdta` `artist`                                                   | `TPE1`                                                    | `IART`                   |
| `Album`                  | `ALBUM`                                                                | `©alb`; `mdta` `album`                                                    | `TALB`                                                    | `IPRD`                   |
| `AlbumArtist`            | `ALBUMARTIST`, `ALBUM ARTIST`, `ALBUM_ARTIST`                          | `aART`; `mdta` `album_artist`, `albumartist`                              | `TPE2`                                                    | —                        |
| `Composer`               | `COMPOSER`                                                             | `©wrt`; `mdta` `composer`                                                 | `TCOM`                                                    | —                        |
| `Genre`                  | `GENRE`                                                                | `©gen`; `mdta` `genre`                                                    | `TCON`                                                    | `IGNR`                   |
| `Work`                   | `WORK` > `GROUPING`                                                    | `©wrk` > `mdta` `work` > `©grp` > `mdta` `grouping`                       | `TXXX:work` > `TIT1` > `TXXX:grouping`                    | —                        |
| `Movement`               | `MOVEMENTNAME`                                                         | `©mvn`; `mdta` `movementname`, `movement_name`, `mvnm`                    | `MVNM`; `TXXX` `movementname`, `movement_name`, `mvnm`    | —                        |
| `Conductor` credit       | `CONDUCTOR`                                                            | Freeform / `mdta` `conductor`                                             | `TPE3`; `TXXX:conductor`                                  | —                        |
| `Ensemble` credit        | `ENSEMBLE`; fallback `ORCHESTRA`                                       | Freeform / `mdta` `ensemble`; fallback `orchestra`                        | `TXXX:ensemble`; fallback `TXXX:orchestra`                | —                        |
| `Soloist` credit         | `SOLOIST`                                                              | Freeform / `mdta` `soloist`                                               | `TXXX:soloist`                                            | —                        |
| `Performer` credit       | `PERFORMER`                                                            | —                                                                         | ID3v2.4 `TMCL`                                            | —                        |
| `Lyricist` credit        | `LYRICIST`                                                             | Freeform / `mdta` `lyricist`                                              | `TEXT`                                                    | —                        |
| `Arranger` credit        | `ARRANGER`                                                             | Freeform / `mdta` `arranger`                                              | `TIPL` / `IPLS` `arranger`                                | —                        |
| `Writer` credit          | `WRITER`                                                               | Freeform / `mdta` `writer`                                                | `TXXX:writer`                                             | —                        |
| `Producer` credit        | `PRODUCER`                                                             | Freeform / `mdta` `producer`                                              | `TIPL` / `IPLS` `producer`                                | —                        |
| `Engineer` credit        | `ENGINEER`                                                             | Freeform / `mdta` `engineer`                                              | `TIPL` / `IPLS` `engineer`                                | —                        |
| `Mixer` credit           | `MIXER`                                                                | Freeform / `mdta` `mixer`                                                 | `TIPL` / `IPLS` `mix`                                     | —                        |
| `DjMixer` credit         | `DJMIXER`                                                              | Freeform / `mdta` `djmixer`                                               | `TIPL` / `IPLS` `DJ-mix`                                  | —                        |
| `Remixer` credit         | `REMIXER`                                                              | Freeform / `mdta` `remixer`                                               | `TPE4`                                                    | —                        |
| `Year`                   | `DATE`, `YEAR`                                                         | `©day`; `mdta` `date`, `year`                                             | `TYER`, `TDRC`                                            | First 4 digits of `ICRD` |
| `TrackNumber`/`Total`    | `TRACKNUMBER`, `TRACK` (`n` or `n/total`); `TRACKTOTAL`, `TOTALTRACKS` | `trkn`; `mdta` `track`, `tracknumber` (`n/total`)                         | `TRCK` (`n/total`)                                        | —                        |
| `DiscNumber`/`Total`     | `DISCNUMBER`, `DISC` (`n/total`); `DISCTOTAL`, `TOTALDISCS`            | `disk`; `mdta` `disc`, `disk`, `discnumber` (`n/total`)                   | `TPOS` (`n/total`)                                        | —                        |
| `MovementNumber`/`Total` | `MOVEMENT` (`n/total`); `MOVEMENTTOTAL`                                | `©mvi`, `©mvc` big-endian int; `mdta` `movement`, `mvin`, `movementtotal` | `MVIN` (`n/total`); `TXXX` `movement`, `mvin` (`n/total`) | —                        |

Scalar folding and format-specific rules:

- **Unmapped tags:** Unlisted tags (such as ISRC, MusicBrainz IDs, or label tags) never enter the library database or YAML backups, and `customMetadata` is never populated from file tags. Files themselves remain untouched ([decision 0010](../../decision/0010-never-write-to-audio-files.md)).
- **Repeated scalar values** (repeated Vorbis comments/aliases, repeated ID3 frames, ID3v2.4 NUL-separated values, or multiple UTF-8 `data` children of one MP4 item):
  - `Artist`, `AlbumArtist`, and `Composer` ignore ASCII-blank values and join nonblank values in traversal order with `; `, skipping exact case-sensitive whole-value duplicates already joined (`A; B` followed by `A` yields `A; B; A`; source strings are never split on `;` or `/`).
  - `Genre` keeps the first nonblank value.
  - `Title`, `Album`, and `Movement` keep the last value.
  - `Work` selects the highest-priority nonblank source in the rank chain above (ignoring ASCII-blank values so they cannot shadow lower-ranked sources) and keeps the last nonblank value within the winning rank. Freeform `work`/`grouping` and ID3 `GRP1` are not mapped. Ordinary changed-file rescans preserve stored curated `Work` ([scan and identity](../../system/library/scan-and-identity.md)).
- **WAVE alternative tag chunks:** Later `INFO` or embedded `id3 ` / `ID3 ` chunks in RIFF order replace present scalar fields from earlier chunks rather than joining onto them (absent or blank `IART`/`IGNR` fields keep earlier values; `Work` retains source-rank precedence across chunks).
- **Year:** FLAC/Vorbis, MP4, and ID3 year strings must start with four decimal digits followed immediately by end-of-string or `-` (`2024` or `2024-05-17`; `2024/05/17` and `2024 ` are ignored). `RecordingDate` is never imported from file tags.
- **MP4 payload types:** Textual `ilst`, `mdta`, and `com.apple.iTunes` freeform `data` children require declared UTF-8 (`type = 1`, `version = 0`); UTF-16, binary, implicit `type = 0`, and nonzero-version payloads are omitted, and a `data` child shorter than 8 bytes (type + locale) drops the entire item. Binary `©mvi`/`©mvc` require `version = 0`, `type = 0` or `21`, payload width 1, 2, 3, 4, or 8 bytes, and signed non-negative value `0..65535`.

## Credit import

Credit tags accumulate in traversal order without deduplication; core library admission applies [credit normalization](../library/model/track.md) (`Media` skips blank source names, whereas malformed UTF-8 rejects the scan item). Ordinary rescans preserve curated credits.

- **Ensemble vs Orchestra:** Precedence is whole-file. Any nonblank explicit `Ensemble` entry retains all nonblank `Ensemble` entries and discards all `Orchestra` entries regardless of order; otherwise all nonblank `Orchestra` entries emit as `Ensemble`.
- **ID3v2 text credit frames (`TPE3`, `TPE4`, `TEXT`, `TXXX`):** Split NUL-separated values in ID3v2.4 (end at first NUL in v2.2/v2.3); never split on commas or slashes.
- **ID3v2.4 `TMCL`:** Read in v2.4 only as alternating NUL-separated `instrument` and `musician` strings (preserving interior empty strings before pairing; an unpaired trailing instrument is ignored). Only the `musician` string splits on `,`; each nonblank ASCII-trimmed name emits `Performer` with the trimmed `instrument` as `role` (empty instrument = no role).
- **ID3v2.4 `TIPL` and ID3v2.3 `IPLS`:** Read only in their respective ID3 versions as alternating NUL-separated `involvement` and single `name` strings (no comma splitting). Trimmed ASCII case-insensitive `arranger`, `producer`, `engineer`, `mix`, and `DJ-mix` emit roleless `Arranger`, `Producer`, `Engineer`, `Mixer`, and `DjMixer` entries; all other involvements are ignored.
- **Vorbis `PERFORMER`:** Trims ASCII whitespace (skipping blanks) and splits `name (role)` into `Performer` + `role` only when a nonblank name and one final non-nested `(role)` suffix are separated by ASCII whitespace and both trimmed parts are nonblank; otherwise emits the whole trimmed text as a roleless `Performer` (`PERFORMER` never implies `Soloist`). Other Vorbis credit keys never split parenthesized suffixes.
- **WAVE embedded ID3:** Accumulates credits across all valid `id3 ` / `ID3 ` chunks in RIFF order before resolving whole-file `Ensemble` > `Orchestra` precedence; malformed optional chunks are ignored without discarding earlier chunks.

## Cover import

`PictureType` uses the ID3v2/FLAC range `0x00`–`0x14` (`Other` through `PublisherLogo`; out-of-range bytes map to `Other`). FLAC picture blocks, ID3v2 `APIC` frames, and WAVE embedded-ID3 `APIC` frames preserve source role and order; MP4 `covr` `data` boxes emit `FrontCover` in source order; Opus decodes Base64 `METADATA_BLOCK_PICTURE` Vorbis comments using the FLAC picture-block layout (ignoring invalid Base64/layouts and legacy `COVERART`). Library persistence deduplicates cover descriptors by SHA-256 + byte length without storing image bytes in LMDB.

## Technical properties and encoded audio payload

| Format | Technical property sources                                                                                                                                                                           | `File::audioPayload()` byte range                                                                                                                                        |
| ------ | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| FLAC   | `STREAMINFO` rate, channels, bit depth, duration, and nonzero `exactFrameCount` (`0` = unknown); bitrate from file size and duration                                                                 | All bytes after the final metadata block                                                                                                                                 |
| MP3    | First confirmed MPEG frame; table or free-format bitrate; Xing duration/frames when valid, else bitrate + payload extent; bit depth `16`                                                             | First confirmed MPEG frame through APE/ID3v1 trailing-tag boundary (`TAG` inside a complete frame chain is retained; see [media reading](../../system/media-reading.md)) |
| MP4    | Selected audio track's version-0 `mdhd` duration and first `stsd` `alac`/`mp4a` entry (malformed optional timing leaves duration absent)                                                             | Payload of the single non-empty top-level `mdat` after its compact/extended header (`size = 0` runs to EOF; multiple `mdat` atoms fail)                                  |
| WAV    | Validated `fmt ` and `data` chunks; duration from frames and sample rate; bitrate from file size and duration; `exactFrameCount = dataSize / blockAlign`                                             | RIFF `data` chunk payload                                                                                                                                                |
| Opus   | `OpusHead` channels; fixed `48000` Hz decode rate (no bit depth); complete-stream audible frames (`origin + preSkip` to last completed packet granule) yield whole-ms duration and file-size bitrate | Start of first audio page to EOF (excluding `OpusHead`/`OpusTags` pages; header-page count changes renumber audio pages and alter identity)                              |

FLAC and Opus emit each distinct non-empty Vorbis `CUESHEET` comment via `cueSheet` (the binary FLAC `CUESHEET` metadata block is ignored); only non-empty FLAC comments participate in [embedded CUE binding](cue-sheet.md#embedded-text).

## Errors and compatibility

| Condition                                                                                                          | Error code                                    |
| ------------------------------------------------------------------------------------------------------------------ | --------------------------------------------- |
| Unsupported file extension                                                                                         | `NotSupported` (`File::open()`)               |
| File open or memory-map failure                                                                                    | `IoError`                                     |
| WAV with unsupported format tag, extensible subformat, channel count, container/valid-bit pair, or sample encoding | `NotSupported` (`visit()` / `audioPayload()`) |
| Malformed required container or empty/ambiguous audio payload                                                      | `CorruptData` or `FormatRejected`             |
| Bounded malformed optional metadata subtree                                                                        | Omitted without failing `visit()`             |

Changing an `audioPayload()` boundary alters persisted audio identities and requires either a database version bump or an explicit re-indexing rule in [media reading](../../system/media-reading.md).

## Related documents

- [Media reading](../../system/media-reading.md)
- [Decoding and PCM](../../system/playback/decoding-and-pcm.md)
- [Library scan and audio identity](../../system/library/scan-and-identity.md)
- [Track model](../library/model/track.md)
- [CUE sheet](cue-sheet.md)
