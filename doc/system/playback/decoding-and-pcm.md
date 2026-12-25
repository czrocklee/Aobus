# Decoding and PCM representation

`DecoderSession`, `SignalFormat`, `PcmFormat`, `SampleEncoding`, and `OpenedPcmMode`
(`core/audio/include/ao/audio/` and `core/audio/src/`) govern how Aobus inspects encoded
audio, adapts decoded output into lossless interleaved PCM, establishes source speaker
identities, bounds CUE segments, and classifies recoverable media errors.

## Signal, PCM format, and lossless encodings

`SignalFormat` describes logical audio independently of byte storage: `sampleRate`,
interleaved `channels`, `precisionBits` (meaningful signal bits rather than container
width), `SampleKind` (`Integer` or `FloatingPoint`), and an effective WAVE `speakerMask`
within the 18 assigned positions (`0x0003FFFF`) in ascending bit order. A zero mask assigns
no speakers and is never a wildcard or count-derived default; `channels` always owns frame
geometry. `ChannelLayoutOrigin` (`Unknown`, `Identified`, `Inferred`) records how source
interpretation was established without affecting `PcmFormat` equality or proving native
delivery.

`SampleEncoding` defines exact little-endian sample storage and integer alignment; no
producer, converter, analyzer, or backend may infer container width or alignment from
`SignalFormat::precisionBits`:

| Encoding           | Container | Nominal bits | Byte and scale semantics                                                               |
| ------------------ | --------: | -----------: | -------------------------------------------------------------------------------------- |
| `Unknown`          |         0 |            0 | Unspecified concrete encoding (`frameBytes == 0`).                                     |
| `Signed16Le`       |   16 bits |      16 bits | Two-byte signed integer (`S16_LE`).                                                    |
| `Signed24PackedLe` |   24 bits |      24 bits | Three-byte packed signed integer (`S24_3LE`).                                          |
| `Signed24In32Le`   |   32 bits |      24 bits | Four-byte signed word with sign-extended 24-bit payload in the low 24 bits (`S24_LE`). |
| `Signed32Le`       |   32 bits |      32 bits | Four-byte signed integer scaled across all 32 bits (`S32_LE`).                         |
| `Float32Le`        |   32 bits |      32 bits | Four-byte IEEE 754 binary32 sample (`FLOAT_LE`).                                       |

`Signed24In32Le` and `Signed32Le` are distinct byte layouts: packed positive `56 34 12`
becomes `56 34 12 00` in `Signed24In32Le` (`FF FF FF` → `FF FF FF FF`), whereas scaling to
`Signed32Le` produces `00 56 34 12`.

- **`PcmFormat` and `NodeFormat`:** `PcmFormat` carries `sampleRate`, `channels`,
  `encoding`, and `speakerMask`; converting `PcmFormat` to `SignalFormat` yields
  `encodingNominalBits(encoding)` rather than recovering original source precision. In
  `flow::Graph`, `NodeFormat` uses `SignalFormat` on source nodes and direct hardware
  endpoints (reporting actual DAC converter bits rather than container padding) and
  `PcmFormat` on concrete byte-exchanging decoder, `Engine`, stream, and mixer/server nodes.
- **`OpenedPcmMode` and `ConfirmedEndpoint`:** `Backend::open` returns canonical
  `clientFormat`, optional `ConfirmedEndpoint`, and initial `ChannelDeliveryEvidence`. Both
  `clientFormat` and any `ConfirmedEndpoint` must preserve source rate, channel count,
  domain, and precision; an absent endpoint means only that no direct hardware converter was
  inspectable during that open, never permitting narrower client precision. `clientFormat`
  retains the source mask; when both source and confirmed endpoint masks are nonzero, they
  must match (`0` on either side neither transfers identity nor proves speaker alignment).
- **Optional WASAPI mix observations:** Shared-engine `GetMixFormat` observations trim
  excess highest speaker bits to channel count, clear the role set if reserved or wildcard
  bits remain, withhold concrete format/precision on missing geometry or contradictory PCM
  arithmetic while retaining usable independent facts, treat short extensible descriptors or
  null successful queries as storage-integrity faults, and ignore failed optional query
  HRESULTs.

Every decoder normalizes output through the shared precision-preserving adapter in
preference order:

| Inspected source signal | Ordered lossless `SampleEncoding` candidates                                  |
| ----------------------- | ----------------------------------------------------------------------------- |
| Integer, `1–16` bits    | `Signed16Le`, `Signed24PackedLe`, `Signed24In32Le`, `Signed32Le`, `Float32Le` |
| Integer, `17–24` bits   | `Signed24PackedLe`, `Signed24In32Le`, `Signed32Le`, `Float32Le`               |
| Integer, `25–32` bits   | `Signed32Le`                                                                  |
| 32-bit float            | `Float32Le`                                                                   |

The decoder adapter offers `Float32Le` for integer sources only up to 24 bits. This
selection policy differs from the
[exactness limit for observed conversions](quality.md#format-transitions-and-integer-round-trip-proof).
Float-to-integer conversions, precision reductions, zero precision, `> 32`-bit integers,
and non-32-bit floats produce no candidates.

## DecoderSession lifecycle, inspection, and seeking

Concrete decoders have private constructors and one-shot initialization with no public
unopened, closed, or reopen state. Every published `DecoderSession` has complete, immutable
`streamInfo()`.

- **Factory routing:** `openDecoderSession(path, optOutputEncoding)` matches `.flac`,
  `.mp3`, `.opus`, `.wav`, and `.m4a` ASCII case-insensitively (`.mp4` is rejected with
  `NotSupported`). For `.m4a`, routing stops at the first usable audio track (`alac` or
  `mp4a`) without validating unrelated later tracks
  ([audio file reference](../../reference/media/audio-file.md)).
- **Inspection vs PCM open:** Opening with `std::nullopt` inspects the stream and selects
  its first lossless `SampleEncoding` without a public `readNextBlock()` call (AAC privately
  decodes and caches its first packet during open). Opening with a concrete `SampleEncoding`
  either produces that exact interleaved representation without resampling, channel count
  changes, or precision loss, or fails before publication. Final open validates stability of
  the inspected effective `sourceFormat` including `speakerMask` (`FormatRejected` on drift;
  a change limited to `ChannelLayoutOrigin` is accepted).
- **Block lifetime and seeking:** `PcmBlock` borrows whole interleaved frames owned by the
  session until the next `readNextBlock()` or session destruction (`firstFrameIndex` names
  the exact first frame); exhausted sessions return stable empty `endOfStream = true`
  blocks. When `needsSeekWorker(offset)` is `true`, `StreamingSource` runs stop-token-aware
  `seekAfterDiscard(offset, stopToken)` on its decode worker after retiring active borrows
  ([audio execution](audio-execution.md)); after cancellation or failure of
  `seekAfterDiscard`, the caller must seek again successfully before reading or destroy the
  session.

## Segment playback

When `PlaybackInput` specifies a CUE half-open PCM frame range, carrier exact total frame
count, and stored positive sample rate, `SegmentDecoderSession` wraps both the inspection
and final decoders:

- Only decoders with an authoritative frame extent and exact frame seeking (`FLAC` via
  nonzero `STREAMINFO` total samples and `WAV` via `data` frame count) are supported
  (`NotSupported` otherwise). Carrier rate and exact total frame count must match stored
  values before any PCM is exposed (`FormatRejected` on mismatch).
- All coordinates (`firstFrameIndex`, duration, frame and millisecond seeks) are
  segment-relative. Millisecond seeks compute relative frames with integer math, add the
  exact stored frame start without millisecond rounding, and discard decoder lead-in by
  frame index.
- Blocks crossing the exclusive frame end are truncated and followed by stable EOF; carrier
  EOF before the declared segment end fails with `DecodeFailed`. Displayed duration uses
  floored milliseconds, so sub-millisecond segments (`0 ms`) and fractional-millisecond
  tails still deliver every frame at the decoder boundary.

## Per-codec PCM and channel-identity guarantees

FLAC, ALAC, and integer WAV expose encoded integer precision; float WAV exposes `Float32Le`;
AAC, MP3, and Opus expose 16-bit integer signals with `isLossy = true` (Opus decodes to
16-bit integer rather than float so exclusive integer outputs remain admissible). Any
decoder publishing `Identified` roles permutes noncanonical codec slots into ascending WAVE
bit order before encoding adaptation; `Unknown` layouts keep codec/provider slot order
([channel-order reference](../../reference/media/channel-order.md)). Only lossless FLAC,
ALAC, and WAV are eligible for `Engine` gapless splicing
([audio execution](audio-execution.md#staged-starts-and-gapless-lookahead)).

### WAV

Construction validates RIFF chunks only through the first complete supported `fmt` and
non-empty `data` pair. Layout policy runs before output adaptation while keeping PCM slot
order unchanged:

- Absent mask yields `Identified` `0x4` / `0x3` for 1/2 channels and `Inferred` WAV
  compatibility sets for 3–8 channels; extensible explicit `0` yields `Inferred`
  compatibility sets for 1–8 channels.
- Complete supported nonzero masks (including 9–18 channels) are `Identified`; excess
  highest set bits are trimmed to channel count before validation.
- `SPEAKER_ALL` (checked before trimming), surviving reserved bits, partial masks, and
  absent/zero masks above 8 channels fail before backend open with recoverable
  `NotSupported`.

### FLAC

Initialization executes one `FLAC__stream_decoder_process_single` step before bulk metadata
processing:

- **Source identity:** Optional mapped `VorbisComment` scanning (allocation-free, outside C
  callbacks, with no comment-count cap) runs only when that first step delivered first-block
  `STREAMINFO` cross-checked against the mapped header and metadata-end bound. With complete
  trustworthy metadata and no `WAVEFORMATEXTENSIBLE_CHANNEL_MASK`, counts `1, 2, 3, 4, 7, 8`
  publish `Identified` canonical masks while `5, 6` stay `0` / `Unknown` (unresolved back vs
  side). Readable exact-name `0x`/`0X` uint32 hex declarations whose duplicates all agree on
  a complete 18-bit WAVE set (within FLAC's 8-channel limit) publish `Identified`;
  malformed, conflicting, zero, partial, excess, reserved, or `SPEAKER_ALL` values — as well
  as nonfirst `STREAMINFO` or truncated/uninspectable comments — absorb permanently into
  `0` / `Unknown` (never `Inferred`) without rejecting valid audio.
- **Timeline, frame checks, and buffering:** Delivered frames must maintain continuous
  sample indices and match inspected `STREAMINFO` rate, channels, and bit depth
  (`DecodeFailed` otherwise, latched across repeated reads and `flush()`; a seek attempted
  while aborted or in seek-error state returns any recorded `DecodeFailed` cause rather than
  generic `SeekFailed` until a clean `flush()` + `seek()` or at-EOF exact seek recovers).
  Seeking or flushing preserves last-read native and adapted `PcmBlock` bytes. A failed scan
  of a final 128-byte `TAG` ID3v1 suffix ending at an exact frame boundary finishes cleanly
  when no callback error or sample-count shortfall occurred.

### ALAC

Validated compact `alac` cookie configuration owns rate, channels, and precision
(`InitFailed` on a bad cookie or configuration). Aobus decodes packets itself; the
[ALAC bitstream](../../reference/media/alac-bitstream.md) page defines the accepted
configuration and packet rules, and a malformed packet fails the read with `DecodeFailed`.
Optional layout inspection reads a borrowed version-0 sample entry's `chan` atom only when
the MP4 demuxer proves that entry owns the selected cookie:

- Proven `chan` absence publishes `Identified` `0x4` (mono) or `0x3` (stereo) and `0`/
  `Unknown` above two channels.
- Complete supported named, bitmap, or ordered-label declarations whose duplicates agree in
  both set and slot order publish `Identified` and permute whole 2-, 3-, or 4-byte native
  samples into ascending WAVE slots before adaptation.
- Colliding tag `0x00710003`, conflicting order, unassociated/non-v0 entries, and malformed
  optional atoms yield `0` / `Unknown` in provider slot order without failing `open()`.

### MP3

Open allocates a growing `mpg123` frame index (16,384-entry / 128 KiB quanta), verifies
initial frame info against native PCM rate and channels, scans the file, and seeks back to
sample `0`.

- **Complete-coverage identity:** Publishes `Identified` `0x4` (mono) or `0x3`
  (standard/joint stereo) only when step-1 native index fill equals frame count, contiguous
  bounds-valid known-bitrate frames match initial geometry with no dual-channel frames
  (initial prefix/Xing header exempt), and the final frame ends at EOF or a witnessed
  boundary of `[Lyrics3v2] [APEv2] [ID3v1]` (`<= 32 MiB`; ID3v1-only reuses the scan with a
  shortened read bound, while APEv2/Lyrics3v2 reopens and rescans the audio extent; APEv1 or
  malformed tails keep full input and `0` / `Unknown`).
- **Frame-by-frame decode:** Decodes one MPEG frame per step, copying `Signed16Le`
  pass-through into session storage so native seek buffer reallocation never invalidates a
  borrowed `PcmBlock`. Consumes zero-PCM gapless headers; midstream rate/channel/precision
  changes or role contradictions against a published mask fail with `NotSupported` (`seek`
  clears and revalidates; `flush` does not; unknown stereo/dual streams are never promoted
  midstream).

### AAC

Open validates MP4 track/tables/ASC, preflights requested `SampleEncoding` (`NotSupported`
before payload reads), disables FDK downmix/extension
(`AAC_PCM_MAX/MIN_OUTPUT_CHANNELS = 0`) and concealment, and privately decodes and caches
the first packet (`DecodeFailed` if empty or corrupt).

- **Actual-output identity and fixed signature:** Positive first-frame geometry (`<= 8` ch,
  `<= 2048` frames) and bounded FDK `(pChannelType, pChannelIndices)` slots resolve either a
  normalized `Identified` WAVE mask or `0` / `Unknown` (leaving unsupported 8-channel groups
  as 8-channel unknown PCM rather than a 6-channel downmix). The initial geometry and
  `(type, index)` arrays form an immutable signature checked on every decoded frame
  (`NotSupported` on drift).
- **Seeking and rolling history:** Plain AAC-LC without active DRC seeks via stride-based
  packet backup (**Known limitation:** seeking before any sparse in-band DRC declaration is
  seen can miss earlier gain state). SBR streams and streams with observed DRC retain up to
  three rolling native `Signed16Le` windows (active, saved checkpoint, fresh scan candidate;
  each capped at `12 s`, `20 MiB`, or `2048` blocks) for exact rewinds and interruptible
  forward history scans (`DecodeFailed` if a required access unit fails). Handle creation or
  configuration failure during positioning returns `InitFailed` in `open()` (including
  initial edit positioning) and `SeekFailed` during public `seek()` without disturbing the
  active decoder; seeking to `offset >= duration > 0` yields EOF on read without moving the
  native cursor or evicting rewind windows.
- **MP4 edit presentation:** Admits one normal-speed MP4 edit
  ([media reading](../media-reading.md)) when priming reports tool-free core AAC-LC with
  explicit SBR absence or FDK implicit-SBR confirmation and exact PCM-frame edit
  endpoints/strides; shifts native coordinates by FDK output delay, drains tail frames at
  physical EOF via `AACDEC_FLUSH`, and fails with `DecodeFailed` if SBR/PS or stride/delay
  changes midstream.

### Opus

Opus decodes at fixed `48 kHz` (never publishing the header's input sample rate) with RFC
7845 header gain, shares container timeline derivation with media reading to discard header
pre-skip and stop at declared end trim (zero declared total yields immediate EOF; untotaled
streams decode until packet exhaustion), resets `80 ms` before target granules (clamping
early restarts to the decode origin rather than header granule `0`), and publishes
`Identified` WAVE masks for mapping families `0` and `1` (permuting Vorbis family-1 slots
into WAVE order) while keeping family `255` as `0` / `Unknown`.

## Recoverable decoder error model

Callers branch on `Error::Code` and operation rather than message text; `openDecoderSession`
never returns `nullptr` on success:

| Boundary                                        | Recoverable error codes and rules                                                                                                                                                                                                                                                                                                                                                                                                                                                |
| ----------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `openDecoderSession(path, optOutputEncoding)`   | `IoError` (unmappable input), `NotSupported` (unsupported extension, `.mp4`, MP4 without usable audio, precision-losing/unsupported encoding, WAV layout refusal), propagated `CorruptData` / `FormatRejected` (pre-selection container faults; Ogg without a complete audio packet maps to `FormatRejected`), `InitFailed` (codec/provider init, or MP4 packet-source `FormatRejected` after track selection), `DecodeFailed` (missing `STREAMINFO`, bad first AAC/MP3 decode). |
| `seek`, `seekInterruptibly`, `seekAfterDiscard` | `SeekFailed`, propagated packet/decode errors (`DecodeFailed` / `NotSupported`), or `Conflict` when stop-token cancellation interrupts an AAC scan (discarded by `StreamingSource`).                                                                                                                                                                                                                                                                                             |
| `readNextBlock()`                               | `DecodeFailed`, `NotSupported` (midstream geometry/signature drift), or propagated lower `IoError` / `CorruptData`. End of stream is `PcmBlock{.endOfStream = true}`.                                                                                                                                                                                                                                                                                                            |
| `flush()` and `streamInfo()`                    | Infallible (`noexcept`).                                                                                                                                                                                                                                                                                                                                                                                                                                                         |

Public `DecoderSession` methods are `noexcept`: translating entry points catch only private
`detail::DecoderException` leaves (preserving source location on rethrown `Error`s), so
`std::bad_alloc` and logic or invariant faults terminate through fatal handling rather than
masquerading as media corruption ([failure and reporting](../failure-and-reporting.md)).
FLAC C callbacks are likewise `noexcept`: metadata, read, and error callbacks record inline
state without allocating diagnostics (raw-frame errors before `STREAMINFO` abort at the next
read callback and take precedence over generic metadata failure), while the allocating write
callback contains unexpected exceptions via fatal handling.

## Related documents

- [Playback](README.md)
- [Audio execution](audio-execution.md)
- [Quality and Soul](quality.md)
- [Media reading](../media-reading.md)
- [Failure and reporting](../failure-and-reporting.md)
- [Supported audio files](../../reference/media/audio-file.md)
- [Channel order reference](../../reference/media/channel-order.md)
- [Track model reference](../../reference/library/model/track.md)
