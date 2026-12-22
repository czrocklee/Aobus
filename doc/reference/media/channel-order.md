# Channel order and codec slot conventions

This page defines WAVE speaker-bit ordering, canonical channel-role sets, and the per-codec layout declarations and slot permutations across WAV, ALAC, FLAC, MP3, AAC, and Opus.
Runtime source-layout origin (`Identified`, `Inferred`, `Unknown`), stream-inspection rules, and lossless output adaptation belong to [decoding and PCM](../../system/playback/decoding-and-pcm.md).

## WAVE speaker positions

Identified PCM channels use ascending assigned WAVE speaker-bit order: the lowest set bit is interleaved slot `0`.
`ao::audio::kWaveSpeakerMask` (`0x0003FFFF` in `core/audio/include/ao/audio/SignalFormat.h`) comprises the eighteen assigned [WAVEFORMATEXTENSIBLE](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ksmedia/ns-ksmedia-waveformatextensible) speaker bits, excluding reserved high bits and `SPEAKER_ALL`. Channel count always owns frame stride; a zero speaker mask assigns no speaker positions.

Role abbreviations used below: `FL`/`FR` (front left/right), `FC` (front center), `LFE` (low-frequency effects), `BL`/`BR` (back left/right), `FLC`/`FRC` (front left/right of center), `BC` (back center), and `SL`/`SR` (side left/right).

## Canonical role sets

These sets supply Aobus's WAV compatibility masks (`Inferred` for unmasked 3–8 channel WAV), FLAC format defaults for counts `1, 2, 3, 4, 7, 8`, and Opus mapping-family `0` and `1` output roles (`Identified`). They are never applied as defaults to 5/6-channel unmasked FLAC, multichannel untagged ALAC, AAC, MP3 dual-channel, Opus family `255`, or unidentified PCM.

| Channels |    Mask | Canonical roles (slot `0` … `N-1`) |
| -------: | ------: | ---------------------------------- |
|        1 | `0x004` | `FC`                               |
|        2 | `0x003` | `FL FR`                            |
|        3 | `0x007` | `FL FR FC`                         |
|        4 | `0x033` | `FL FR BL BR`                      |
|        5 | `0x037` | `FL FR FC BL BR`                   |
|        6 | `0x03F` | `FL FR FC LFE BL BR`               |
|        7 | `0x70F` | `FL FR FC LFE BC SL SR`            |
|        8 | `0x63F` | `FL FR FC LFE BL BR SL SR`         |

## ALAC

ALAC identifies layouts only from trustworthy mono/stereo absence defaults (per the [ALAC magic-cookie specification](https://raw.githubusercontent.com/macosforge/alac/c38887c5c5e64a4b31108733bd79ca9b2496d987/ALACMagicCookieDescription.txt), which leaves untagged layouts above two channels unassigned) or complete supported big-endian declarations from [ALACAudioTypes.h](https://raw.githubusercontent.com/macosforge/alac/c38887c5c5e64a4b31108733bd79ca9b2496d987/codec/ALACAudioTypes.h), Apple's [CAF specification](https://developer.apple.com/library/archive/documentation/MusicAudio/Reference/CAFSpec/CAF_spec/CAF_spec.html), and the [QuickTime `chan` atom](https://developer.apple.com/documentation/quicktime-file-format/audio_channel_layout_atom).

### Accepted named layout tags and slot permutations

Each accepted full tag (`(identifier << 16) | channels`) maps provider-arrival slots to ascending WAVE destination slots:

| Full tag (`id/count`)  | Accepted in      | Arrival roles                | Effective mask | Destination-to-source slots |
| ---------------------- | ---------------- | ---------------------------- | -------------: | --------------------------- |
| `0x00640001` (`100/1`) | Cookie + sibling | `FC`                         |        `0x004` | `[0]`                       |
| `0x00650002` (`101/2`) | Cookie + sibling | `FL FR`                      |        `0x003` | `[0,1]`                     |
| `0x00720003` (`114/3`) | Sibling only     | `FC FL FR`                   |        `0x007` | `[1,2,0]`                   |
| `0x006C0004` (`108/4`) | Sibling only     | `FL FR BL BR`                |        `0x033` | `[0,1,2,3]`                 |
| `0x00730004` (`115/4`) | Sibling only     | `FL FR FC BC`                |        `0x107` | `[0,1,2,3]`                 |
| `0x00740004` (`116/4`) | Cookie + sibling | `FC FL FR BC`                |        `0x107` | `[1,2,0,3]`                 |
| `0x00750005` (`117/5`) | Sibling only     | `FL FR FC BL BR`             |        `0x037` | `[0,1,2,3,4]`               |
| `0x00760005` (`118/5`) | Sibling only     | `FL FR BL BR FC`             |        `0x037` | `[0,1,4,2,3]`               |
| `0x00780005` (`120/5`) | Cookie + sibling | `FC FL FR BL BR`             |        `0x037` | `[1,2,0,3,4]`               |
| `0x00790006` (`121/6`) | Sibling only     | `FL FR FC LFE BL BR`         |        `0x03F` | `[0,1,2,3,4,5]`             |
| `0x007A0006` (`122/6`) | Sibling only     | `FL FR BL BR FC LFE`         |        `0x03F` | `[0,1,4,5,2,3]`             |
| `0x007B0006` (`123/6`) | Sibling only     | `FL FC FR BL BR LFE`         |        `0x03F` | `[0,2,1,5,3,4]`             |
| `0x007C0006` (`124/6`) | Cookie + sibling | `FC FL FR BL BR LFE`         |        `0x03F` | `[1,2,0,5,3,4]`             |
| `0x008E0007` (`142/7`) | Cookie + sibling | `FC FL FR BL BR BC LFE`      |        `0x13F` | `[1,2,0,6,3,4,5]`           |
| `0x007E0008` (`126/8`) | Sibling only     | `FL FR FC LFE BL BR FLC FRC` |        `0x0FF` | `[0,1,2,3,4,5,6,7]`         |
| `0x007F0008` (`127/8`) | Cookie + sibling | `FC FLC FRC FL FR BL BR LFE` |        `0x0FF` | `[3,4,0,7,5,6,1,2]`         |

Full tag `0x00710003` (`113/3`) collides (`FC FL FR` in ALAC vs `FL FR FC` in generic Core Audio) and is rejected as `Unknown` in both cookie and sibling `chan` atoms without packet or producer heuristics.

### Sibling vs cookie `chan` grammars and agreement

- **Cookie-contained `chan`:** Must be a compact 24-byte big-endian atom with `version/flags == 0`, `bitmap == 0`, `descriptionCount == 0`, and a `Cookie + sibling` tag above (byte-swapped host-endian cookies are rejected).
- **Sample-entry sibling `chan`:** Uses a compact or extended big-endian atom header with `version/flags == 0` and exact payload length, accepting any named tag in the table above (`bitmap == 0`, `descriptionCount == 0`) or:
  - **Bitmap tag `0x00010000`:** 16-byte payload, `descriptionCount == 0`, and a complete nonzero WAVE `bitmap` within `0x0003FFFF` whose popcount equals `channels` (identity slot order).
  - **Description tag `0`:** `bitmap == 0` and `channels` 20-byte channel descriptions in arrival order, each carrying a distinct Core Audio label `1..18` (`5`/`6` = `BL`/`BR`, `10`/`11` = `SL`/`SR`) and `flags == 0` (coordinates are ignored; label `0`, rear-surround `33`/`34`, coordinate-only `100`, discrete, flagged, or duplicate labels are rejected).
- **Completeness:** Every inspected cookie suffix and sibling `chan` must succeed and produce the exact same mask and `sourceSlots`; any bad, conflicting, ambiguous, or uninspectable optional tail (or unassociated/unsupported sample entry or duplicate cookie) makes identity terminally `Unknown`, even for mono/stereo. Identified layouts permute whole native sample bytes before output adaptation; `Unknown` preserves ordinal decoder output.

## FLAC

When metadata scanning is complete and no exact `WAVEFORMATEXTENSIBLE_CHANNEL_MASK` Vorbis comment is present, FLAC publishes the [canonical role sets](#canonical-role-sets) as `Identified` for channel counts `1, 2, 3, 4, 7, 8`. Counts `5` and `6` remain `0` / `Unknown` because [RFC 9639 §9.1.3](https://www.rfc-editor.org/rfc/rfc9639.html#section-9.1.3) does not distinguish `BL`/`BR` from `SL`/`SR`.
Complete agreeing `WAVEFORMATEXTENSIBLE_CHANNEL_MASK` comments identify ascending assigned-bit WAVE roles (such as back `0x37`/`0x3F` vs side `0x607`/`0x60F`); libFLAC already emits logical channel order, so no PCM permutation is applied. Malformed, conflicting, zero, partial, excess, reserved-bit, wildcard, or uninspectable comments leave masks `0` / `Unknown`.

## MP3

The [mpg123 frame-mode surface](https://www.mpg123.de/api/group__mpg123__status.shtml) distinguishes single-channel (`1` channel) from standard stereo, joint stereo, and dual-channel (`2` channels each). When complete stream header coverage establishes uniform roles ([decoding and PCM](../../system/playback/decoding-and-pcm.md)):

- Uniform single-channel streams publish `FC` (`0x004`).
- Uniform standard/joint stereo streams (including alternating standard and joint stereo frames) publish `FL FR` (`0x003`) with no slot permutation.
- Dual-channel streams carry two independent programs and remain `0` / `Unknown` in mpg123 output order.

Missing initial native frame information fails decoder initialization rather than falling back to stereo or `Unknown`.

## AAC

AAC resolves speaker roles from FDK-AAC's actual decoded output (`CStreamInfo::numChannels`, [`pChannelType`](https://github.com/mstorsjo/fdk-aac/blob/v2.0.3/libAACdec/include/aacdecoder_lib.h), and `pChannelIndices` over [`AUDIO_CHANNEL_TYPE`](https://github.com/mstorsjo/fdk-aac/blob/v2.0.3/libSYS/include/FDK_audio.h)), with downmixing and channel extension disabled:

| FDK `AUDIO_CHANNEL_TYPE` | Allowed group population | Group-index to WAVE assignment                       |
| ------------------------ | -----------------------: | ---------------------------------------------------- |
| `ACT_FRONT`              |                        1 | `0 → FC (0x004)`                                     |
| `ACT_FRONT`              |                        2 | `0 → FL (0x001)`, `1 → FR (0x002)`                   |
| `ACT_FRONT`              |                        3 | `0 → FC (0x004)`, `1 → FL (0x001)`, `2 → FR (0x002)` |
| `ACT_BACK`               |                        1 | `0 → BC (0x100)`                                     |
| `ACT_BACK`               |                        2 | `0 → BL (0x010)`, `1 → BR (0x020)`                   |
| `ACT_SIDE`               |                        2 | `0 → SL (0x200)`, `1 → SR (0x400)`                   |
| `ACT_LFE`                |                        1 | `0 → LFE (0x008)`                                    |

Every present group must populate its exact contiguous indices (`0 .. population - 1`) without duplicates or gaps, and every output slot (`0 .. numChannels - 1`) must map to a distinct WAVE bit. Valid plans publish the bit union as `Identified` (for example, `FRONT3+BACK2+LFE1` → `0x03F`, `FRONT3+SIDE2+LFE1` → `0x60F`, `FRONT2+BACK1` → `0x103`) and permute 16-bit native samples into ascending WAVE-bit order when noncanonical. Unsupported populations (`FRONT ≥ 4`, `BACK ≥ 3`, `SIDE ≠ 2`, `LFE > 1`, `ACT_NONE`, top/bottom height channels, or missing arrays, such as 8-channel `FRONT3+BACK4+LFE1` or `FRONT5+BACK2+LFE1`) leave the entire layout `0` / `Unknown` in FDK slot order.

## Opus

[RFC 7845](https://www.rfc-editor.org/rfc/rfc7845.txt) defines three channel-mapping families supported by Aobus:

- **Family `0` (`1`–`2` channels):** Already in WAVE speaker order; publishes row `1` or `2` of the [canonical role sets](#canonical-role-sets) as `Identified`.
- **Family `1` (`1`–`8` channels):** Uses Vorbis channel order in `OpusHead`; `OpusDecoderSession` permutes the mapping array passed to `opus_multistream_decoder_create()` using destination-to-Vorbis indices `1:[0]`, `2:[0,1]`, `3:[0,2,1]`, `4:[0,1,2,3]`, `5:[0,2,1,3,4]`, `6:[0,2,1,5,3,4]`, `7:[0,2,1,6,5,3,4]`, and `8:[0,2,1,7,5,6,3,4]`, then publishes the matching canonical WAVE mask as `Identified` (repeated or silent `255` stream entries in `channelMapping` preserve output-slot identity).
- **Family `255` (`1`–`255` channels):** Unassigned discrete channels in header order; keeps mask `0` and `Unknown` origin.

## Related documents

- [Decoding and PCM](../../system/playback/decoding-and-pcm.md)
