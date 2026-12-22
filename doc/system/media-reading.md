# Media reading

Core Media (`core/media/include/ao/media/`) is the read-only boundary between encoded audio files on disk and the library-ingestion, audio-identity, and playback-decoding paths that consume them.
Supported file extensions, tag-to-field mappings, cover-picture roles, callback order, and payload byte ranges belong to the [audio file reference](../reference/media/audio-file.md); filesystem reconciliation belongs to [library scan and identity](library/scan-and-identity.md), and sample output belongs to [decoding and PCM](playback/decoding-and-pcm.md).

## Layer boundary and consumers

`//core/media` exposes two cooperating surfaces without depending on audio, library, runtime, UIModel, or frontend targets:

```text
encoded filesystem bytes
          |
          v
//core/media
  |-- media::file::File -> Visitor / PayloadView
  |              |              `-> runtime audio-identity hashing -> //core/library
  |              `-> runtime readMediaTrack -> MediaTrack (File + TrackBuilder)
  |
  `-- MP4 / Ogg / Opus-timeline / WAVE container primitives
                 |                         |
                 +-> media file readers    `-> //core/audio decoders -> PCM
```

- `media::file::File` (`core/media/include/ao/media/file/`) owns a read-only file mapping, dispatches by extension to a private format reader under `core/media/src/file/`, and exposes interpreted visitor callbacks plus the encoded audio payload range.
- Reusable container primitives (`core/media/include/ao/media/`) expose validated MP4, Ogg, Opus-timeline, and RIFF/WAVE structure to both file readers and `//core/audio` decoders. Sharing a parser primitive shares no mapping, cache, cancellation source, or lifetime; FLAC metadata-block traversal stays private to its file reader.
- `//core/library` hashes caller-supplied payload spans without opening media files. Application runtime (`ao::rt::readMediaTrack` in `app/runtime/src/library/MediaTrack.h`) is the lowest layer that combines `//core/media` with `ao::library::TrackBuilder`; UIModel and frontends never parse containers or hold mapped-file views.

## Recognition, lazy caching, and mapped-input lifetime

- `File::isSupported(path)` and `File::open(path)` use the same case-normalized extension dispatch table without content sniffing. `isSupported()` performs no filesystem access; `open()` maps a recognized path read-only without parsing container headers or proving that the bytes match the extension.
- `File` is move-only and non-concurrent. Its `const` accessors advance two lazy caches (`mapped -> required index -> interpreted content -> repeatable visitor delivery`) and must not be called concurrently on one instance.
- `audioPayload()` computes or reuses only the required index and does not trigger optional metadata parsing. Repeated `audioPayload()` and `visit()` calls reuse cached results without remapping the file or invalidating views returned by earlier calls.
- Every `PayloadView`, visitor `std::string_view`, picture byte span, embedded CUE sheet view, and `CreditView` span borrows storage from the mapped file or the `File` instance's interpreted-content cache. Moving `File` transfers that backing; destroying `File` invalidates every borrowed view.
- `ao::rt::MediaTrack` retains the backing `File` beside its `TrackBuilder`, declaring `_file` before `_builder` so reverse member destruction releases borrowed builder views before unmapping the file. `MediaTrack` is move-constructible and non-move-assignable; a `TrackBuilder` copied or moved out of `MediaTrack` must not outlive it while holding media-derived views.

## Payload selection, visitor delivery, and runtime adaptation

`audioPayload()` returns one non-empty `PayloadView` (`bytes` and `offset`) lying wholly within the mapped file, without decoding audio or stripping codec-internal padding. Because audio identity hashes `PayloadView::bytes`, any change to payload selection alters persisted library fingerprints and requires a database compatibility or explicit re-index decision.

`visit(visitor)` requires both payload selection and interpreted-content parsing to succeed before invoking any `Visitor` method; a required-parse failure invokes no callback and leaves visitor consumers untouched. A successful visit delivers:

1. Accepted non-empty `TextField` strings, non-zero `NumberField` scalars, a known `AudioCodec`, non-zero duration/bitrate/sample-rate/channel/bit-depth properties, and optional `exactFrameCount` (omitted when the header declares none, such as zero samples in FLAC `STREAMINFO`).
2. Distinct non-empty textual CUE sheets via `cueSheet()` in first-seen order.
3. Accepted non-empty embedded images via `picture()`.
4. At most one trailing `visitCredits()` call when the accumulated credit list is non-empty, preserving source order, roles, and duplicates across tags and chunks.

`readMediaTrack(path)` maps `media::file::CreditKind` exhaustively into borrowed library credit views without delimiter joining or singleton routing. Neither the media visitor nor `readMediaTrack` repairs malformed UTF-8 or guesses undeclared legacy text encodings: format decoders apply only their specification-defined encodings, leaving invalid UTF-8 for `TrackBuilder` admission to reject cleanly per scan item without inserting `U+FFFD`. No recording date is read or inferred from media tags.

## Format-specific structural and demuxer rules

### FLAC

The first metadata block must be an exact 34-byte `StreamInfo`, all metadata block headers and the final-block flag must be valid, and non-empty encoded frame bytes must follow the final metadata block. A bounded malformed Vorbis-comment or picture block is omitted atomically without pre-allocating unvalidated entry counts. Only non-empty Vorbis `CUESHEET` comments emit `cueSheet()`; binary FLAC `CUESHEET` blocks are ignored.

### MP4 audio

Every traversed box must carry a valid 32-bit or 64-bit extended size header; top-level size `0` extends to EOF, while nested size `0`, truncated headers, and parent overruns fail. Path lookup and audio-track selection stop at the first complete match, whereas required payload indexing validates all top-level boxes and requires one non-empty `mdat`. Bounded malformed metadata atoms or multi-image `covr` boxes are omitted without overwriting earlier accepted fields. `visit()` derives duration from version-0 `mdhd` only, while packet demuxing accepts version-0 and version-1 `mdhd`.

The shared MP4 audio packet demuxer requires `stsd` entry count `1` on the selected track and `sampleDescriptionIndex == 1` across `stsc` (returning `FormatRejected` otherwise), validates sample counts and fixed-size sample-index/payload byte bounds against the mapped file size before allocating sample records, and withholds ALAC's optional borrowed sample-entry view unless the extracted cookie lies wholly inside the selected entry. For AAC, the demuxer exposes an optional single normal-speed presentation edit only when movie-clock duration converts exactly to media ticks within track duration, `stts` has uniform non-final sample durations matching media duration, and neither `ctts` nor `cslg` is present; [decoding and PCM](playback/decoding-and-pcm.md) decides whether to apply that edit, while `visit()` and payload selection ignore it.

### MPEG audio and ID3

Required parsing demands a confirmed MPEG audio frame (confirmed by a compatible adjacent frame or exact EOF alignment; free-format candidates derive frame length and bitrate from compatible neighbors). Valid leading ID3v2 and trailing ID3v1/APEv2 envelopes are excluded from `PayloadView`; a malformed leading ID3v2 envelope is ignored when a confirmed MPEG frame still resolves, and a bounded malformed ID3v2 frame sequence omits ID3 metadata while keeping MPEG stream properties. ID3 Latin-1 and UTF-16 frames decode to UTF-8, whereas ID3v2.4 UTF-8 frames pass through after BOM and terminator stripping.

A trailing `TAG` marker at `EOF - 128` remains part of the audio payload if and only if it falls inside a complete frame of a contiguous, version/layer/sample-rate-consistent frame chain from the first confirmed frame that reaches the APE-trimmed end within `0..3` trailing bytes; otherwise standard ID3v1/APEv2 trimming applies. Media payload selection uses geometry-only APE envelope bounds, independent of the MP3 decoder's stricter APEv2 version-2000 checks.

### Ogg Opus

The first page must carry `BOS` and fixes the sole demuxed bitstream serial number; a repeated `BOS` or page-sequence gap on that serial fails the file, foreign interleaved serials are skipped, and demuxing stops cleanly at trailing non-page bytes or a truncated final page once at least one audio packet follows `OpusHead` and the second packet (a non-`OpusTags` second packet omits metadata without failing). `PayloadView` starts at the first audio page so header-confined tag edits preserve audio identity unless header page count changes.

Duration derives the decode origin by subtracting packet TOC sample lengths on the first audio page from its granule position and adding `preSkip`. A first audio page whose granule position is smaller than its completed packets is treated as an end trim (`origin = 0`) when that page also carries `EOS`, and rejected as `CorruptData` otherwise; streams ending below playback start fail, while streams without a complete `EOS` omit duration.

### RIFF/WAVE

Required parsing demands a supported `fmt` chunk (`byteRate == sampleRate * blockAlign` without overflow; `WAVEFORMATEXTENSIBLE` requires its 40-byte prefix and at least 22 extension bytes inside `fmt`, ignoring RIFF pad bytes) and a non-empty `data` chunk. The reusable RIFF parser retains the raw 32-bit extensible channel-mask integer — distinguishing explicit `0` from legacy unmasked PCM/float without validating popcount against channel stride — for [decoding and PCM](playback/decoding-and-pcm.md); `visit()` does not emit channel masks.

`LIST/INFO` applies only when the entire bounded list validates. Valid embedded ID3 chunks copy converted and unsynchronized credit text into `Content` before temporary chunk builders retire, deferring whole-file Ensemble-over-Orchestra precedence until all chunks have been traversed.

## Failure and cancellation boundaries

| Condition                                                                                           | Result                                                      |
| --------------------------------------------------------------------------------------------------- | ----------------------------------------------------------- |
| Unsupported path extension on `open()`, or valid container with unsupported codec/format parameters | `Error::Code::NotSupported`                                 |
| Filesystem or memory-mapping failure                                                                | `Error::Code::IoError` (with path context)                  |
| Malformed required container/frame structure or missing/empty audio payload                         | `Error::Code::CorruptData` or `Error::Code::FormatRejected` |
| Bounded malformed optional metadata, CUE, or picture subtree                                        | Subtree omitted; `visit()` succeeds                         |
| Allocation failure or broken internal invariant                                                     | Propagates or aborts; never converted to `CorruptData`      |

Format readers return `Result` directly without internal tag-exception hierarchies. `media::file::File` runs synchronously on the calling thread and takes no `std::stop_token`; runtime and audio decoders layer cooperative cancellation around payload hashing and packet decoding without altering cached parser state or extending borrowed view lifetimes.

**Known limitation:** If an external writer truncates an actively mapped media file, reading the mapping can terminate the process instead of returning an `IoError` across tag, fingerprint, embedded-cover, and playback reads ([Decision 0024](../decision/0024-retain-mapped-media-input.md)).

## Related documents

- [System overview](overview.md)
- [Supported audio files](../reference/media/audio-file.md)
- [Library scan and identity](library/scan-and-identity.md)
- [Cover-art delivery](cover-art-delivery.md)
- [Decoding and PCM](playback/decoding-and-pcm.md)
- [Failure and reporting](failure-and-reporting.md)
- [Decision 0024: retain mapped media input](../decision/0024-retain-mapped-media-input.md)
