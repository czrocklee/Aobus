# CUE sheet

This page defines the UTF-8 CUE sheet grammar accepted by `ao::media::cue::parseSheet()`, PCM segment resolution, sibling filename matching, and carrier eligibility.
Aobus reads CUE sheets without ever writing or modifying them; scan binding, persisted segment layouts, and portable interchange belong to [library scan and audio identity](../../system/library/scan-and-identity.md), the [library database](../library/storage/database.md), and [library YAML](../library/format/yaml.md).

## Encoding

Sheets must be scalar-valid UTF-8 (an optional leading UTF-8 BOM is stripped before parsing). Any NUL byte or non-UTF-8 byte sequence rejects the sheet and prompts saving as UTF-8; Aobus performs no legacy charset guessing.

## Grammar

Lines end at `LF`, `CRLF`, or lone `CR`; command and keyword tokens are ASCII case-insensitive. Quoted tokens terminate at the next `"` with literal backslashes (no escape sequences). Unknown directives reject the sheet with a UTF-8-aligned diagnostic excerpt capped at 128 bytes in which ASCII control bytes (`0x00`–`0x1F`, `0x7F`) render as `\xNN`.

- **`FILE <filename> <type>`:** Required exactly once, before all `TRACK` commands. `<filename>` is syntax-only (never retained or resolved); `<type>` must be `BINARY`, `MOTOROLA`, `AIFF`, `WAVE`, `MP3`, or `FLAC`.
- **`TRACK <01..99> <mode>`:** Ordinals must strictly increase within `1..99`. `<mode>` is `AUDIO` or a data mode (`CDG`, `MODE1/2048`, `MODE1/2352`, `MODE2/2048`, `MODE2/2324`, `MODE2/2336`, `MODE2/2352`, `CDI/2336`, `CDI/2352`). A sheet must contain at least one `AUDIO` track; a single `AUDIO` track is valid and leaves the file undivided.
- **`INDEX <00..99> <mm:ss:ff>`:** Index numbers strictly increase within `00..99` per `TRACK`, and positions must not decrease within a `TRACK`. Every `AUDIO` track requires `INDEX 01`, and `INDEX 01` positions must strictly increase across `TRACK`s. Times require two-digit `ss < 60` and `ff < 75` with overflow-checked arithmetic.
- **`PREGAP` and `POSTGAP`:** Allowed at most once each per `TRACK` with `<mm:ss:ff>`; they describe virtual silence outside the audio file and move no frame boundary.
- **Imported metadata (`TITLE`, `PERFORMER`, `SONGWRITER`, `REM GENRE`, `REM DATE`, `REM DISCNUMBER`, `REM TOTALDISCS`):** Scoped either to the sheet (before the first `TRACK`) or to the current `TRACK`. Identical repeated values in one scope are accepted; conflicting values reject the sheet; explicit `""` is accepted and treated as absent at import.
- **Accepted non-imported directives:** `CATALOG` and `CDTEXTFILE` are accepted only before `TRACK` with one nonempty token; `ISRC` is accepted only on a `TRACK` with one nonempty token; `FLAGS` is accepted only on a `TRACK` with one or more `DCP`, `4CH`, `PRE`, or `SCMS` tokens; unrecognized `REM` keys are ignored as comments without tokenizing their remainder.

## Segments

CUE positions are CD frames (`1/75` s) converted to PCM frames at the carrier's sample rate (`44100`, `48000`, `88200`, `96000`, `176400`, and `192000` Hz convert exactly; other positive rates floor).

- Each `AUDIO` track produces one segment starting at its `INDEX 01` (pre-`INDEX 01` hidden track-one audio is excluded) with `ordinal` equal to the CUE `TRACK` number (used for rescan identity, distinct from curated track number).
- Segment end (exclusive):
  - **Immediate `AUDIO` successor:** that successor's `INDEX 01` (its pregap plays at the end of the preceding segment).
  - **Immediate `Data` successor:** that successor's `INDEX 00` when present, otherwise `INDEX 01`, clamped to `totalFrames` (a data successor with neither `00` nor `01` rejects the layout; data regions produce no segments and non-adjacent data tracks do not move earlier audio ends).
  - **Final track:** the carrier's exact `totalFrames`.
- Any segment with `startFrame >= endFrame`, overlap, or out-of-extent start rejects resolution.

## Which file a sheet names

Candidate matching compares URI-normalized sibling filenames with exact stem equality and ASCII case-insensitive extensions (`cue` and audio extension), ignoring the `FILE` directive:

1. Extension-specific `X.<ext>.cue` matches only `X.<ext>` and overrides general `X.cue` for that file.
2. General `X.cue` matches every supported sibling `X.<ext>` that has no extension-specific candidate.

If the higher-precedence candidate set contains more than one distinct filename (such as `X.flac.cue` and `X.FLAC.cue` on a case-sensitive filesystem), binding is ambiguous and resolves no sheet.

## Embedded text

FLAC and Opus emit distinct non-empty Vorbis `CUESHEET` comments through [`Visitor::cueSheet`](audio-file.md#visitor-surface-and-order); the binary FLAC `CUESHEET` metadata block is ignored.
Only a single distinct non-empty FLAC `CUESHEET` comment can bind as an embedded sheet (Opus comments never bind), and only when no same-name external `.cue` candidate exists: any external candidate — even unreadable, empty, outside the library root, or exceeding the external size cap — blocks both the embedded fallback and whole-file import ([library scan and audio identity](../../system/library/scan-and-identity.md)). Multiple distinct non-empty FLAC comments are ambiguous; multiple `FILE` directives inside an embedded sheet are malformed.

## Carrier files

Only FLAC (with nonzero `STREAMINFO` total samples) and WAV (`dataSize / blockAlign`) reporting an exact PCM frame count can act as divided carriers. Dividing sheets on other codecs or files without an exact frame count are reported during scanning so the sheet can be removed or renamed.
Scans verify carrier eligibility from the physical media reader rather than stored member codecs; database open and full [YAML transfer](../../system/library/yaml-transfer.md) trust persisted structural records without re-decoding files.

## Related documents

- [Supported audio files](audio-file.md)
- [Library scan and audio identity](../../system/library/scan-and-identity.md)
- [Track model](../library/model/track.md)
- [Manage a music library](../../user/manage-library.md)
