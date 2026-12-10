# ALAC bitstream

This page defines the Apple Lossless (ALAC) configuration and packet syntax that Aobus decodes, the exact decoding arithmetic, and the streams Aobus rejects.
MP4 sample extraction and cookie location belong to [media reading](../../system/media-reading.md#mp4-audio); channel roles and slot order to [channel order](channel-order.md#alac); session errors and PCM output representation to [decoding and PCM](../../system/playback/decoding-and-pcm.md#alac).

Apple published ALAC as an Apache-2.0 [reference codec](https://github.com/macosforge/alac/tree/c38887c5c5e64a4b31108733bd79ca9b2496d987) with a [magic-cookie description](https://github.com/macosforge/alac/blob/c38887c5c5e64a4b31108733bd79ca9b2496d987/ALACMagicCookieDescription.txt) and a header summary in `codec/ALACEncoder.cpp`; no separate bitstream specification exists.
Every stream Aobus accepts decodes bit-identically to that reference decoder wherever the reference defines its output, taking its signed arithmetic as wrapping two's complement ([conventions](#conventions)). Aobus rejects exactly the streams listed under [rejected streams](#rejected-streams): ones the reference also rejects, and ones on which it reads or writes outside its buffers, shifts by an undefined amount, or garbles a stream that the reference encoder never writes. Streams from other encoders decode losslessly where those encoders agree with the reference encoder ([encoder differences](#encoder-differences)).

## Configuration

The cookie is an `alac` atom: a 4-byte size, the type `alac`, 4 bytes of version and flags, then the 24-byte big-endian `ALACSpecificConfig` at byte offset 12.
A field outside its accepted range fails session open with `InitFailed`.

| Field               | Bits | Accepted         | Meaning                                                        |
| ------------------- | ---: | ---------------- | -------------------------------------------------------------- |
| `frameLength`       |   32 | `1`–`16384`      | Samples per channel in a packet without a partial-frame count. |
| `compatibleVersion` |    8 | `0`              | Bitstream version.                                             |
| `bitDepth`          |    8 | `16, 20, 24, 32` | Decoded sample width.                                          |
| `pb`                |    8 | any              | Rice history adaptation base.                                  |
| `mb`                |    8 | any              | Initial Rice history.                                          |
| `kb`                |    8 | any              | Rice parameter limit; compressed elements require `1`–`16`.    |
| `numChannels`       |    8 | `1`–`8`          | Output channel count.                                          |
| `maxRun`            |   16 | ignored          |                                                                |
| `maxFrameBytes`     |   32 | ignored          |                                                                |
| `avgBitRate`        |   32 | ignored          |                                                                |
| `sampleRate`        |   32 | `1`–`384000`     | Frames per second.                                             |

The reference encoder writes `pb = 40`, `mb = 10`, and `kb = 14`. Encoders that emit only uncompressed elements may write `0` for all three.

## Conventions

- **Bit order:** packets are read most-significant bit first; every field is an unsigned big-endian bit string unless marked signed (two's complement).
- **Packet bounds:** consuming any bit past the packet's last byte makes the packet malformed. Bits that are examined but not consumed (the Rice suffix below) may extend past the end and read as zero.
- **Sample arithmetic:** predictor, unmixing, and shift restoration use 32-bit two's-complement arithmetic that wraps modulo 2³², and `>>` on signed values is an arithmetic (flooring) shift. Implementations must produce these wrapped results without relying on C++ signed-overflow or shift undefined behavior.
- **Rice arithmetic** (codes, history, and run parameters) is unsigned 32-bit and wraps modulo 2³²; a residual converts to signed 32-bit by the same wrap.
- **Coefficients** are signed 16-bit values; adaptation wraps them modulo 2¹⁶.
- **Sign extension:** `sx(v, n)` reinterprets the low `n` bits of `v` as an `n`-bit two's-complement value. `sign(v)` is `1`, `0`, or `-1`.

## Packet structure

A packet is a sequence of elements, each introduced by a 3-bit tag:

| Tag | Element                | Handling                                     |
| --: | ---------------------- | -------------------------------------------- |
|   0 | SCE (single channel)   | Decodes one channel.                         |
|   1 | CPE (channel pair)     | Decodes two channels.                        |
|   2 | CCE (coupling channel) | Malformed.                                   |
|   3 | LFE                    | Decodes one channel; every SCE rule applies. |
|   4 | DSE (data stream)      | Skipped.                                     |
|   5 | PCE (program config)   | Malformed.                                   |
|   6 | FIL (fill)             | Skipped.                                     |
|   7 | END                    | Malformed before completion.                 |

Channel elements fill output slots `0` to `numChannels - 1` in arrival order.
Decoding completes when a channel element fills the last slot; any bits after it (normally `END` and byte padding) are ignored.
A CPE that would exceed `numChannels`, or an `END`, CCE, or PCE before every slot is filled, makes the packet malformed.

Skipped elements have the following layouts. Byte alignment advances to the next byte boundary measured from the packet start.

```text
DSE: instanceTag(4) byteAlign(1) count(8)   ; count == 255: count += next 8 bits
     [align to byte if byteAlign == 1]
     data(count × 8)

FIL: count(4)                               ; count == 15: count += next 8 bits − 1
     data(count × 8)
```

Skipped data bits are consumed bits: a count that reaches past the packet end makes the packet malformed.

### Channel element header

```text
instanceTag(4)    ignored
reserved(12)      must be 0
partialFrame(1)
shiftBytes(2)     0, 1, or 2; 3 is malformed
escape(1)         1 = uncompressed element
[sampleCount(32)] present when partialFrame == 1
```

The packet sample count `N` starts at `frameLength`. A `sampleCount` replaces `N` for its own element and every later element in the packet; it must lie in `1`–`frameLength`, and must equal the `N` already decoded by an earlier channel element of the same packet.

`shift = 8 × shiftBytes`. The residual width is `w = bitDepth − shift` for an SCE and `w = bitDepth − shift + 1` for a CPE.
Accepted `shiftBytes` values depend on the element:

| Element            | `bitDepth 16` | `bitDepth 20` | `bitDepth 24` | `bitDepth 32` |
| ------------------ | ------------- | ------------- | ------------- | ------------- |
| Uncompressed (any) | `0`           | `0`           | `0`           | `0`           |
| Compressed SCE     | `0`           | `0`           | `0`, `1`, `2` | `0`, `1`, `2` |
| Compressed CPE     | `0`           | `0`           | `0`, `1`, `2` | `1`, `2`      |

The reference encoder writes `shiftBytes = 1` for 24-bit and `2` for 32-bit compressed elements, and `0` otherwise.

### Uncompressed elements

After the header, an SCE stores `N` samples. A CPE stores `2N` samples interleaved by sample index: first slot of sample 0, second slot of sample 0, first slot of sample 1, and so on.
Each sample is a signed `bitDepth`-bit value. These values are the decoded samples; no prediction, unmixing, or shift restoration applies.

### Compressed elements

```text
mixBits(8)
mixRes(8, signed)
per channel — once for an SCE; for a CPE first U, then V:
    mode(4) denShift(4) pbFactor(3) coefCount(5)
    coef[coefCount](16, signed)
shiftedBits                                  ; shift bits per value; absent when shift == 0
    SCE: low[0], low[1], …, low[N−1]
    CPE: first[0], second[0], first[1], second[1], …, second[N−1]
residuals U(N)                               ; Rice-coded, width w
residuals V(N)                               ; CPE only, begins at the next bit after U
```

In the CPE order, `first[i]` and `second[i]` are the low bits of the first and second output slot of sample `i`.
An SCE reads and ignores `mixBits` and `mixRes`.
Each channel decodes its residuals, then applies prediction; a CPE then unmixes U and V; finally [shift restoration](#shift-restoration-and-output) produces the output samples.

## Rice-coded residuals

Each channel decodes `N` residuals `e[0..N−1]` with history multiplier `p = ⌊pb × pbFactor / 4⌋`; a `kb` outside `1`–`16` makes the packet malformed.
`readValue(k, m, escapeBits)` reads one unsigned code:

```text
prefix ← number of consecutive 1 bits, at most 9
         (consumes them, plus the terminating 0 bit when prefix < 9)
if prefix == 9:
    value ← next escapeBits bits
else:
    s ← the next k bits, examined without consuming
    if s ≥ 2: value ← prefix × m + s − 1; consume k bits
    else:     value ← prefix × m;         consume k − 1 bits
```

The residual loop, where `clz32(0) = 32`:

```text
h ← mb; z ← 0; i ← 0
while i < N:
    k ← min(⌊log2((h >> 9) + 3)⌋, kb)
    u ← readValue(k, 2^k − 1, w)
    v ← u + z                                ; without wrapping
    v must be < 2³² − 1, otherwise the packet is malformed
    r ← (v + 1) >> 1
    e[i] ← (v odd) ? −r : r
    i ← i + 1
    h ← p × v + h − ((p × h) >> 9)          ; both products modulo 2³²
    if u > 65535: h ← 65535
    z ← 0
    if (h << 2) < 512 and i < N:            ; zero run
        h must be < 128, otherwise the packet is malformed
        k ← clz32(h) − 24 + ((h + 16) >> 6)
        run ← readValue(k, (2^k − 1) & (2^kb − 1), 16)
        i + run must be ≤ N, otherwise the packet is malformed
        e[i .. i + run − 1] ← 0; i ← i + run
        z ← (run < 65535) ? 1 : 0
        h ← 0
```

Only `w = 32` can reach `v ≥ 2³² − 1`; below it, `v` and `r` fit in 32 bits without wrapping.
The zero-run test computes `h << 2` modulo 2³². The `h < 128` check is reachable: with `p > 128`, `p × h` can wrap, `h` can then take any 32-bit value, and `h << 2` drops below 512 for some `h ≥ 2³⁰`.

## Prediction

Prediction turns residuals `e` into channel values `x` using the channel's `mode`, `coefCount` `c`, `denShift` `d`, coefficients `a`, and width `w`.
A nonzero `mode` first integrates the residuals in place (`e[j] ← sx(e[j] + e[j − 1], w)` for `j ≥ 1`, in ascending order), then applies the `coefCount` rule below to the integrated values.

| `coefCount` | Rule                                                                               |
| ----------- | ---------------------------------------------------------------------------------- |
| `0`         | `x[j] = e[j]` for every `j`, without sign extension.                               |
| `31`        | `x[0] = e[0]`; `x[j] = sx(e[j] + x[j − 1], w)`. Coefficients are read and ignored. |
| `1`–`30`    | Adaptive filter below; `denShift = 0` is malformed.                                |

The adaptive filter keeps `x[0] = e[0]` and sets `x[j] = sx(e[j] + x[j − 1], w)` for `1 ≤ j ≤ min(c, N − 1)`. Each later sample `j` (from `c + 1` to `N − 1`) is predicted and then adapts `a`:

```text
t ← x[j − c − 1]
b[k] ← t − x[j − 1 − k]                      for k in 0 .. c − 1
x[j] ← sx(e[j] + t + ((2^(d−1) − Σ a[k] × b[k]) >> d), w)
if e[j] > 0:
    r ← e[j]
    for k from c − 1 down to 0:
        g ← sign(b[k]); a[k] ← a[k] − g
        r ← r − (c − k) × ((g × b[k]) >> d)
        stop when r ≤ 0
else if e[j] < 0:
    r ← e[j]
    for k from c − 1 down to 0:
        g ← sign(b[k]); a[k] ← a[k] + g
        r ← r − (c − k) × ((−g × b[k]) >> d)
        stop when r ≥ 0
```

Coefficients start from the element's `coef` values for every element; no decoder state carries across elements or packets.

## Unmixing

A compressed CPE with `mixRes ≠ 0` requires `mixBits ≤ 31` and reconstructs its slots from U and V:

```text
L ← U + V − ((mixRes × V) >> mixBits)
R ← L − V
```

Otherwise the first slot is U and the second is V.

## Shift restoration and output

With `shift > 0`, each slot value `y` of sample `i` becomes `(y << shift) | low`, where `low` is that slot's unsigned `shiftedBits` value for sample `i`.
The decoded sample is `sx(value, bitDepth)`.

## Encoder differences

FFmpeg's ALAC encoder and decoder apply the Rice history clamp when `v > 65535`; the reference encoder and decoder apply it when `u > 65535`.
The two rules disagree only when a zero run is followed by `u = 65535`, that is `v = 65536`: the history then differs, so a later residual of the same channel can be read with a different `k` or zero-run decision.
If one is, the stream decodes losslessly only in a decoder that follows its encoder's rule, and nothing in the stream records which rule it used.
Aobus follows the reference, so an FFmpeg-encoded stream that reaches this case decodes as it does in the reference decoder, and can differ from the encoder's input.

## Rejected streams

Configuration faults fail session open with `InitFailed`; packet faults fail the read with `DecodeFailed`.
Deviation rows are streams the reference decoder does not reliably reject; the reference encoder never produces them.
A packet that meets several conditions is rejected; which one an implementation detects first is unspecified.

| Condition                                                                    | Reference decoder behavior                                                  | Deviation |
| ---------------------------------------------------------------------------- | --------------------------------------------------------------------------- | :-------: |
| A consumed bit lies past the packet end                                      | Reads adjacent memory                                                       |    Yes    |
| `sampleCount` is `0` or exceeds `frameLength`                                | Returns no samples for `0`; writes past its sample buffers when too large   |    Yes    |
| A `sampleCount` that differs from the `N` an earlier channel element decoded | Interleaves channels of different lengths                                   |    Yes    |
| `END` before every slot is filled                                            | Leaves the remaining slots unwritten                                        |    Yes    |
| A CPE that would exceed `numChannels`                                        | Fills the remaining slots with silence, but leaves them unwritten at 20-bit |    Yes    |
| `shiftBytes ≠ 0` at `bitDepth` 16 or 20                                      | Discards the shifted-out bits                                               |    Yes    |
| `shiftBytes ≠ 0` in an uncompressed element                                  | Reads SCE and CPE samples at different widths                               |    Yes    |
| Compressed 32-bit CPE with `shiftBytes = 0` (`w = 33`)                       | Undefined shifts; with `mixRes ≠ 0`, also mixes in stale shift-buffer data  |    Yes    |
| A CPE with `mixRes ≠ 0` and `mixBits ≥ 32`                                   | Undefined shift                                                             |    Yes    |
| A residual with `u + z ≥ 2³² − 1` (`w = 32` only)                            | Decodes the residual as `0`                                                 |    Yes    |
| `coefCount` `1`–`30` with `denShift = 0`                                     | Undefined shift                                                             |    Yes    |
| Zero run starting with `h ≥ 128`                                             | Undefined shift                                                             |    Yes    |
| Compressed element with `kb = 0`                                             | Undefined shift                                                             |    Yes    |
| Compressed element with `kb > 16`                                            | Reads zeros in place of stream bits at some bit offsets                     |    Yes    |
| Reserved bits nonzero, `shiftBytes = 3`, a zero run past `N`, CCE, or PCE    | Rejects the packet                                                          |    No     |

## Related documents

- [Media reading](../../system/media-reading.md)
- [Channel order and codec slot conventions](channel-order.md)
- [Decoding and PCM representation](../../system/playback/decoding-and-pcm.md)
