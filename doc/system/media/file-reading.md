---
id: media.file-reading
---

# Media file reading

## Scope

This specification defines current behavior for recognizing and opening supported encoded audio files, visiting mapped metadata and technical properties, extracting covers, and selecting encoded-audio payload ranges.

The [supported audio files reference](../../reference/media/audio-file.md) owns the exact extension, field, codec, cover-role, callback-order, and payload-range inventories. Library scan reconciliation and identity publication belong to [library scan and audio identity](../library/scan-and-identity.md); PCM behavior belongs to the [decoder session](../playback/decoder-session.md).

## Code boundary

This contract belongs to the `media::file` sub-boundary of the Core `ao_media` target. Its public boundary is `include/ao/media/file/`; format implementations are private under `lib/media/file/` and may consume the target's reusable container parsers. The [encoded media architecture](README.md) owns the target's internal dependency and lifetime model, the [system architecture](../overview.md) owns top-level layering, and [library architecture](../library/structure.md) owns the ingestion endpoint.

The private application-runtime `readMediaTrack` adapter converts visitor calls into a `library::TrackBuilder` and returns a `MediaTrack` that retains the backing file. Parser code does not include that builder or any library, runtime, UIModel, or frontend type.

## Terminology

- **Supported path**: a path whose case-normalized extension occurs in the single `File` dispatch table.
- **Required evidence**: structure necessary to select a usable non-empty encoded payload and safely identify the format.
- **Optional evidence**: metadata, artwork, or technical enrichment whose bounded failure does not make the encoded payload unusable.
- **Payload view**: a non-owning `PayloadView` containing encoded bytes and their offset in the mapped file.
- **Visitor view**: a string or byte view emitted during `visit()` and backed by the mapped file or the file's interpreted-content cache.

## Invariants

- `File::isSupported()` and `File::open()` derive recognition from the same extension dispatch.
- `open()` validates extension and read-only mapping, but parsing remains lazy.
- `visit()` succeeds only when required parsing and non-empty payload selection succeed.
- A failed `visit()` invokes no visitor callback.
- A successful visit emits accepted non-empty text, non-zero numeric and technical values, a known codec, an exact PCM frame count when available, distinct non-empty embedded CUE text, accepted non-empty pictures, and one source-ordered Credits callback when that list is nonempty.
- The visitor boundary does not establish a global scalar-valid UTF-8 invariant; the consuming library builder owns strict validation and NFC admission.
- `audioPayload().offset` and `bytes.size()` describe a range entirely inside the mapped file.
- Required parse success or failure is cached and reused by payload and content operations.
- Returned views remain valid while the backing `File` lives, including after moving that `File`.
- One `File` instance is not safe for concurrent calls.

## State model

`File` owns one mapped file and one selected format reader. It is move-only. Its logical state advances lazily:

```text
mapped
  -> required index cached as success or Error
  -> interpreted content cached as success or Error
  -> visitor delivery (repeatable)
```

Payload-only callers do not force optional metadata decoding. A later visit reuses the required index. Repeated payload calls and visits reuse their cached results; they do not remap the path or clear a string arena.

Const operations mutate these caches. Sequential use is required, and external locking does not make views independent of the owning file lifetime.

## Commands and transitions

### Recognize

`isSupported(path)` case-normalizes only the extension. It performs no filesystem access and no content sniffing.

### Open

`open(path)` rejects an unsupported extension, maps a recognized path read-only, constructs the selected reader over the mapped span, and returns a move-only `File`. It does not parse metadata or prove that the content matches the extension.

### Extract encoded payload

`audioPayload()` computes or reuses the required format index and returns one non-empty `PayloadView`. It does not decode samples, normalize frames, or remove codec-internal padding.

### Visit interpreted fields

`visit(visitor)` first requires successful payload selection, then computes or reuses interpreted content. Only after both operations succeed does it deliver callbacks. Therefore a required failure cannot leave a partially mutated consumer.

Callbacks are synchronous. Their string and byte arguments, including embedded CUE text, the whole Credits span, and its borrowed names and roles, may be retained only while the same backing `File` remains alive. Calling `visit()` again does not invalidate earlier views.
An exact PCM frame count, when available, follows the other technical callbacks. Distinct non-empty CUE texts follow in first-seen order, before pictures.
The whole-list Credits callback comes last, retaining entry order and duplicates; it is never repeated per tag or per WAVE chunk.

### Runtime adaptation

`readMediaTrack(path)` opens one `File`, creates an empty `TrackBuilder`, and maps callbacks into its metadata, property, and cover builders.
It exhaustively maps the media layer's independent kind enum into borrowed library credit views and replaces the whole builder list without unchecked casts, singleton routing, or delimiter joining. The returned `MediaTrack` retains the `File` for the lifetime of its member builder. A copied or moved-out builder that still contains media-derived views must not outlive that `MediaTrack`. Runtime callers may mutate URI, tags, or custom metadata after reading, but those values have independent owners, are library concerns, and are never parsed as a generic public media aggregate.
This adaptation deliberately performs no repair: malformed text remains detectable by the later library admission step, which can report the scan item without guessing an encoding.

## Required and optional format behavior

### FLAC

The first metadata block must be one exact 34-byte `StreamInfo`; all block boundaries and the final-block transition are required. Bytes must remain after the final metadata block. A bounded malformed Vorbis-comment or picture block is omitted atomically; other valid blocks and required technical properties remain available. Declared optional-entry counts do not cause allocation before the corresponding bounded entries are validated.

### MP4 audio

Every traversed atom must have a complete compact or 64-bit extended header. Recognized semantic boxes read their fields relative to the actual payload and therefore accept either header form. A top-level size `0` atom consumes the remainder of the file; size `0` inside a container, truncated headers, undersized declarations, and boundary overruns are rejected. Path lookup and audio-track selection validate only through the first complete match, while required payload indexing traverses every top-level atom and requires exactly one non-empty `mdat`. Metadata atoms, `mdta` key tables, freeform fields, cover children, and optional timing/property evidence are accepted only within their validated bounds. A malformed optional entry does not overwrite an earlier accepted value, and a malformed multi-image `covr` contributes no image.

Packet demuxing accepts both version-0 and version-1 `mdhd` timing; the file visitor only uses version 0 for duration.
The audio packet demuxer requires a declared `stsd` entry count of one in the selected track; every `stsc` mapping must use `sampleDescriptionIndex == 1`.
Other declared counts and mappings to other descriptions are unsupported and return `FormatRejected`, even when the container is otherwise valid.
This does not exhaust physical entries: the existing first-match cookie lookup can still reach a later physical entry or `stsd` whose declared count was not selected.
ALAC's optional borrowed sample-entry view is withheld unless the actual extracted cookie lies wholly inside the selected entry; a later cookie cannot lend another entry's channel declaration to playback.
This association check does not alter required cookie lookup or AAC extradata.
The demuxer admits the selected track's compact sample count against its chunk mappings and any supplied timing entries before allocating per-sample records.
Variable sample sizes require a complete bounded entry table; fixed sample sizes additionally require both their aggregate payload bytes and their expanded sample-index bytes to fit within the mapped file size, and their chunk extents not to overflow.
The fixed-size index budget can reject otherwise valid containers with unusually small packets. It bounds the sample-index allocation, not total demuxer memory or allocation success; variable-size tables still incur per-entry expansion.
Admission does not traverse other tracks or trailing atoms: admitted packets whose individual bytes are missing still return an empty payload.
An infeasible declared count returns `FormatRejected`; genuine allocation failures remain outside the corruption channel.

For AAC, the packet demuxer can supply one optional presentation interval from the selected audio track and its containing movie.
It accepts a single nonempty, normal-speed version-0 or version-1 edit when its movie-clock duration converts exactly to media ticks and the declared interval fits the track's media duration.
The media duration must agree with the selected sample table's unambiguous decode timing, with a uniform non-final sample duration. The presence of a `ctts` or `cslg` box withholds the edit, even if the box declares no offsets or shifts.
Missing, ambiguous, or inadmissible optional timing withholds the interval without changing required packet admission.
The [AAC decoder](../playback/decoder-session.md#aac-presentation-frames) separately decides whether to apply it to PCM; the file visitor does not use it for metadata or payload selection.

### MPEG audio and ID3

A confirmed MPEG audio frame is required. A table-rate candidate is confirmed by a compatible adjacent frame when enough trailing bytes remain; an exact terminal frame is also accepted. A free-format candidate derives its frame length and bitrate from compatible adjacent frame boundaries. A valid leading ID3v2 envelope and valid trailing ID3v1/APEv2 regions are excluded from the payload. A malformed or oversized leading ID3 envelope may be ignored when a confirmed MPEG frame can still be located. A bounded but malformed ID3 frame sequence contributes no ID3 metadata; MPEG technical properties remain available. Unknown frames and unsupported `TXXX` keys are ignored.
ID3 Latin-1, UCS-2/UTF-16, and UTF-16BE text is decoded to UTF-8 according to the frame encoding. ID3v2.4 text declared as UTF-8 is passed through after BOM and trailing-terminator handling; scalar validation belongs to library admission, so malformed declared UTF-8 can still be observed by a media visitor and then rejected as one scan-item failure.

A trailing `TAG` marker at physical end of file minus 128 bytes is preserved as audio payload only when it lies inside a declared complete frame of the contiguous chain anchored at the first confirmed MPEG frame, and that chain continues to the independently APE-trimmed end without first trimming ID3v1, tolerating zero to three terminal bytes.
A resolved free-format chain with per-frame padding follows the same rule. Otherwise the existing ID3v1/APEv2 trimming and error behavior applies: tag bytes that merely complete the overlapping frame do not justify retaining an unaccounted-for tail.
This overlap check uses a linear, constant-space frame-header walk without decoding samples; adjacent frames must match MPEG version, layer, and sampling-rate index, while table bitrates may vary.
It does not resynchronize after a broken chain or change APEv2 recognition. A parameter mismatch defeats this overlap exemption rather than adding a general media-file or decoder rejection.
The rule is a restricted compatibility heuristic, not authenticated writer provenance and not an invariance over arbitrary metadata edits. From bytes alone it cannot distinguish a complete frame whose ancillary region carries an ID3v1-shaped marker, followed by zero to three terminal bytes, from a stream truncated by 125–128 bytes before an appended tag.
Compatible MPEG-shaped frame headers inside a tag can also complete the chain, so genuine-tag retention is not limited to those four deficits; frame-chain priority over the marker is deliberate.
Encoded identity hashes the selected payload bytes, so this boundary choice is observable in fingerprints; decoder channel-role evidence such as `Unknown` does not gate payload selection, and the decoder's stricter APE-tag admission is unchanged.

### Ogg Opus

The first page must begin a logical bitstream, and its serial number selects the only demuxed stream, so a multiplexed or chained file exposes only its first logical bitstream. A later page of that selected stream that repeats the begin-of-stream flag is corrupt. Page checksums are not verified, but page sequence numbers are: a gap in the selected stream rejects the file rather than reassembling a packet from fragments on either side of it or displacing every later seek, while pages of an interleaved foreign serial pass through without disturbing that count. The first packet must be a usable `OpusHead`, and at least one audio packet must follow the two header packets. Demuxing stops cleanly at the first position that does not begin a page and at a page cut short by the end of the file, so an appended tag does not reject the file and a truncated download keeps the audio its complete pages carry. Because a page is atomic, a truncation that reaches into the first audio page leaves no audio packet and rejects the file. A second packet that is not `OpusTags` contributes no metadata and does not reject the file. The selected payload begins at the first audio page rather than the file start, so retagging leaves the recorded audio identity unchanged unless the tag edit changes how many pages the header occupies.

RFC 7845 lets the first audio page declare a granule position larger than the audio it carries, which crops the front of a stream or joins a live one without renumbering later pages.
The reader derives the decode origin by subtracting the decoded length of the packets completing on that page, using their tables of contents rather than a decoder. Audible duration is measured from the playback start: the decode origin plus pre-skip.
When the first audio page is also the end-of-stream page and declares fewer samples than its completed packets decode, the smaller granule position is an end trim and the decode origin remains zero.
The same declaration on a non-final first audio page is corrupt because it can name neither a valid origin nor a permitted end trim.
A stream that reached a complete end of stream at a granule position below its own playback start is rejected; one that never reached a complete end of stream reports no duration instead.

### RIFF/WAVE

A valid supported WAVE format and non-empty `data` chunk are required. `LIST/INFO` fields are applied only after the entire bounded list validates. A malformed embedded ID3 chunk contributes no ID3 fields. WAVE technical properties and other valid optional evidence remain available.

The reusable [RIFF parser](../../../include/ao/media/wav/Riff.h) retains the unnormalized channel-mask integer decoded from an extensible format's little-endian field, distinguishing explicit zero from a legacy PCM or IEEE-float format with no declaration.
Channel count remains the byte-stride authority: preserving a mask neither infers missing speakers nor rejects partial, excess, reserved, or wildcard bits by population count.
The media visitor does not report a channel mask. Playback separately [interprets the raw declaration](../playback/pcm-format.md#wav-source-interpretation) for decoder admission and the effective PCM mask. Neither parsing nor decoding verifies native routing.
For a file both extents accept, complete and required-audio parsing select the same declaration and borrowed data range.
An extensible format requires its full 40-byte prefix and a declared extension of at least 22 bytes that fits inside the `fmt` payload; RIFF alignment padding is not extension data. Complete additional format bytes beyond the known prefix are accepted and ignored.
The declared byte rate must equal sample rate times block alignment without arithmetic wraparound; an inconsistent byte layout is `CorruptData`, not a device-capability decision.

## Internal credit extraction

Private interpreted `Content` owns credit name/role text and retains source-ordered views, each with one of the fixed media credit kinds, for `Visitor::visitCredits`.
Repeated supported values and different source forms for one kind contribute separate entries without deduplication.
The [credit import reference](../../reference/media/audio-file.md#credit-import) owns existing source mappings, whole-file nonblank Ensemble-over-Orchestra precedence, version-aware ID3 values, TMCL pairing, and the conservative Vorbis PERFORMER suffix parser.
Blank source names are omitted; malformed nonblank text remains subject to strict library UTF-8/NFC admission rather than source-parser repair.
The list represents supplied credits, not a complete roster or musical-entity identity.

WAVE accumulates all kinds from each valid embedded-ID3 chunk in traversal order, retaining cross-chunk duplicates.
It copies each entry's name/role into its content owner before the temporary chunk builder dies, so converted and unsynchronised text remains valid for delivery.
Ensemble and Orchestra candidates remain unresolved across chunk boundaries until whole-file precedence is applied, preserving candidate positions in either source order.
All formats emit one nonempty accumulated list after all other visitor callbacks, synchronously and at most once per content visit.

Vorbis `PERFORMER` selects Performer, never Soloist; explicit source tags select the other initial kinds.
Normal rescans preserve curated Credits rather than applying new media candidates to an existing track.
No recording date is inferred from `DATE`, `YEAR`, `TDRC`, or the stored Year; there is no recording-date file callback or automatic metadata backfill.
Work precedence, chunk traversal, and non-credit media behavior remain independent.

[`CreditReaderTest.cpp`](../../../test/media/file/id3v2/CreditReaderTest.cpp) and [`VorbisCreditTest.cpp`](../../../test/media/file/VorbisCreditTest.cpp) pin positional and conservative-suffix rules.
[`ContentCreditTest.cpp`](../../../test/media/file/ContentCreditTest.cpp) and [`WavCreditContentTest.cpp`](../../../test/media/file/WavCreditContentTest.cpp) pin source order, whole-file precedence, duplicates, and backing lifetime.

## Failure and cancellation

- Unsupported extension: `Error::Code::NotSupported` from `open()`.
- Mapping failure: `Error::Code::IoError` with path context.
- Recognized container with a valid but unsupported codec, sample representation, channel count, or bit-depth combination: `Error::Code::NotSupported` from required parsing.
- Malformed required bytes or absent/empty payload: a recoverable `CorruptData` or `FormatRejected` result according to the rejected structure.
- Safely bounded malformed optional evidence: successful operation with that subtree omitted.
- Unknown or absent optional evidence: ordinary omission.

Malformed declared text encoding is not repaired at this boundary. A format-specific decoder may produce U+FFFD as part of its documented decoding algorithm, but the media/library adapter never inserts a replacement character merely to make arbitrary bytes pass admission.

Format readers return `Result` directly and contain expected external-data failures without a public or private tag-exception hierarchy. Allocation failure and invariant faults are not converted to corruption.

File reading is synchronous and has no cancellation argument. Callers add cancellation around longer work such as payload hashing. Cancellation never changes a cached parser result and never publishes a partial identity.

## Persistence and versioning

This boundary writes no persistent state and never modifies source media.

Changing a normalized field mapping changes future import behavior and requires reference and fixture updates. Changing an encoded payload boundary changes persisted identity meaning and requires a database version change or an explicitly specified compatible re-index policy.

Development-era MPEG payload-boundary defects can have cached two kinds of wrong identity: shortened identities that mistook frame bytes for an ID3v1 tag and trimmed genuine audio, and tag-contaminated identities that retained a genuine appended tag as payload.
Regenerate affected cached identities by rebuilding the unsupported development library under [decision 0020](../../decision/0020-versioning-and-upgrade-policy.md); this correction does not rewrite manifest rows or add a database upgrade or migration.
Ordinary unchanged-file scans and pending-only identity backfill do not refresh an existing cached identity, so matching a moved file against an affected old identity can fail.
New imports and later changed-file scans use the corrected payload range; the [scan specification](../library/scan-and-identity.md) owns those refresh boundaries.

## Frontend observations

There is no direct frontend observation. Runtime library workflows translate read outcomes into their own mutation, scan, progress, and reporting contracts. Frontends neither invoke visitors nor hold mapped-file views.

## Implementation map

- [`File.h`](../../../include/ao/media/file/File.h), [`Visitor.h`](../../../include/ao/media/file/Visitor.h), and [`File.cpp`](../../../lib/media/file/File.cpp) own the public commands and shared state.
- Format readers under [`lib/media/file/`](../../../lib/media/file) own format-specific required indexes, optional parsing, and payload selection.
- [`ApeTag.h`](../../../lib/media/file/mpeg/ApeTag.h) shares only APE envelope size geometry with the MP3 decoder. Media admission retains its existing geometry-only APE payload policy, including footer-shaped legacy versions; decoder identity separately requires version 2000 and its stricter descriptor/item/chain checks. The helper neither proves an audio boundary nor unifies failure policy.
- Container primitives under [`include/ao/media/`](../../../include/ao/media) and [`lib/media/`](../../../lib/media) own reusable byte layouts and lower parsing.
- [`readMediaTrack` and `MediaTrack`](../../../app/runtime/library/MediaTrack.h) own runtime adaptation to `TrackBuilder` and its backing lifetime.

## Test map

- [`DemuxerTest.cpp`](../../../test/media/mp4/DemuxerTest.cpp) protects selected-track MP4 sample admission, fixed-size allocation feasibility, timing, and missing packet payloads. It checks when the selected movie and track supply a usable AAC edit and when optional presentation timing is withheld.
- [`FileTest.cpp`](../../../test/media/file/FileTest.cpp) protects dispatch, mapping, failure atomicity, and move lifetime.
- [`ExactExtentTest.cpp`](../../../test/media/ExactExtentTest.cpp) protects exact FLAC and WAVE frame counts and textual rather than binary FLAC CUE extraction; [`ContentTextTest.cpp`](../../../test/media/file/ContentTextTest.cpp) protects first-seen CUE order and exact deduplication.
- [`DemuxerTest.cpp`](../../../test/media/ogg/DemuxerTest.cpp) protects Ogg page scanning, packet reassembly, stream selection, and incomplete endings.
- Format tests under [`test/media/file/`](../../../test/media/file) protect mappings, properties, covers, payloads, caches, and malformed input.
- [`MpegFileTrailingTagTest.cpp`](../../../test/media/file/MpegFileTrailingTagTest.cpp) pins suffix-aware frame-chain selection, retagging of truncated inputs, APE/terminal-byte boundaries, and the deliberate byte-only ambiguity limits.
- [`MediaFileFixtureTest.cpp`](../../../test/runtime/library/MediaFileFixtureTest.cpp) protects real encoded fixtures across all supported formats.
- [`MediaTrackTest.cpp`](../../../test/runtime/library/MediaTrackTest.cpp) protects the runtime retention contract.

## Related documents

- [System architecture](../overview.md)
- [Encoded media architecture](README.md)
- [Library architecture](../library/structure.md)
- [Supported audio files](../../reference/media/audio-file.md)
- [Library scan and audio identity](../library/scan-and-identity.md)
- [Decoder session](../playback/decoder-session.md)
- [Outcome channels](../failure/outcome-channel.md)
