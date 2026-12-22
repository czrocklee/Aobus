# ALAC test data

The corpus and the fuzz seeds follow [the ALAC bitstream specification](../../../../doc/reference/media/alac-bitstream.md); the performance fixtures are ordinary encoder output.

## Acceptance corpus

`//core/audio:audio_test` (`core/audio/test/AlacDecoderCorpusTest.cpp`) opens every
`corpus/*.m4a` stream through `AlacDecoderSession` with native output. Each
valid stream has its expected PCM next to it, in the native encoding named by
the extension: `.s16le`, `.s24le` (packed; 20-bit samples in the top 20 bits),
or `.s32le`. Each `bad-*.m4a` stream holds one packet that the first read
rejects with `DecodeFailed`. `cut-16-mono-second-packet` decodes its first
packet, then fails the second read with `DecodeFailed`.

The generation tools are not kept. Every expected PCM file is the reference
decoder's output (`macosforge/alac` `c38887c5`), so decoding its stream with that
decoder re-derives it. The two clamp-edge streams record encoder behavior, so
[their recipes](#clamp-edge-recipes) are kept.

| Streams | Source                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| ------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ref-*` | Apple's ALAC reference encoder (`macosforge/alac` `c38887c5`) on synthetic signals, frame length 1024 with a partial last packet. Expected PCM is the reference decoder's output.                                                                                                                                                                                                                                                                                                                  |
| `ff-*`  | FFmpeg 9.0.2's ALAC encoder on deterministic synthetic WAV sources, in FFmpeg's own MP4 container. Expected PCM is the reference decoder's output, which equals the unencoded source except in `ff-16-stereo-clamp-edge`.                                                                                                                                                                                                                                                                          |
| `syn-*` | Random packets built from the specification, cut where each element's consumed bits end. They exercise features no encoder emits. Expected PCM is the reference decoder's output.                                                                                                                                                                                                                                                                                                                  |
| `bad-*` | One packet per condition of the specification's rejected-streams table. `bad-channel-overflow`, `bad-reserved-bits`, `bad-shift-bytes-3`, `bad-shift-in-uncompressed`, and `bad-residual-wrap` are hand-built and differ from a packet that decodes only in the broken field. The others are mutated `syn-*` packets, a `ref-16-mono-walk` packet under a cookie with `kb` 0 or 17, and the `wrapped-history-mono-16.bin` seed packet. The specification's model decoder confirmed each rejection. |
| `cut-*` | `ref-16-mono-walk`'s first packet, then its second packet cut in half. Expected PCM is the first packet.                                                                                                                                                                                                                                                                                                                                                                                           |

Except for `ff-*`, the container is a minimal MP4 (`ftyp`, `mdat`, `moov`) whose `alac` cookie carries no `chan` atom, so the session applies no slot normalization.

| Valid stream               | Configuration                        | Covers                                                                                                                                                                                                       |
| -------------------------- | ------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `ref-16-mono-walk`         | 16-bit, 1 channel                    | Compressed SCE, order 4                                                                                                                                                                                      |
| `ref-16-stereo-corr`       | 16-bit, 2 channels                   | Compressed CPE with unmixing                                                                                                                                                                                 |
| `ref-20-stereo-lowbits`    | 20-bit, 2 channels                   | Orders 4 and 8, 20-bit output placement                                                                                                                                                                      |
| `ref-24-stereo-walk`       | 24-bit, 2 channels                   | `shiftBytes = 1`                                                                                                                                                                                             |
| `ref-24-6ch-walk`          | 24-bit, 6 channels                   | Two SCEs and two CPEs per packet, with shifted bits                                                                                                                                                          |
| `ref-32-stereo-walk`       | 32-bit, 2 channels                   | `shiftBytes = 2`                                                                                                                                                                                             |
| `ref-16-8ch-square-fast`   | 16-bit, 8 channels                   | The encoder's fast mode: two SCEs and three CPEs per packet                                                                                                                                                  |
| `ref-24-stereo-noise`      | 24-bit, 2 channels                   | Uncompressed CPEs                                                                                                                                                                                            |
| `ref-16-stereo-clamp-edge` | 16-bit, 2 channels                   | A zero run followed by `u = 65535`, which the reference does not clamp. FFmpeg's decoder misreads this stream ([encoder differences](../../../../doc/reference/media/alac-bitstream.md#encoder-differences)) |
| `ff-16-stereo-level0`      | 16-bit, 2 channels, `kb = 0`         | Uncompressed-only output                                                                                                                                                                                     |
| `ff-16-stereo-order30`     | 16-bit, 2 channels                   | Order 30                                                                                                                                                                                                     |
| `ff-24-mono-order12`       | 24-bit, 1 channel                    | Order 12 with `shiftBytes = 1`                                                                                                                                                                               |
| `ff-16-stereo-clamp-edge`  | 16-bit, 2 channels                   | The same case from FFmpeg's encoder, which clamps on `v`: the expected PCM differs from the encoder's input in the last frame                                                                                |
| `syn-16-stereo`            | 16-bit, 2 channels, frame length 100 | Nonzero `mode` (also with `coefCount 31`), `coefCount 0`, unmixing, uncompressed SCEs and CPEs, DSE, FIL, LFE, partial frames                                                                                |
| `syn-20-3ch`               | 20-bit, 3 channels, frame length 32  | The same features at 20 bits, odd slot count                                                                                                                                                                 |
| `syn-24-stereo`            | 24-bit, 2 channels, frame length 32  | The same features with shifted SCEs and CPEs                                                                                                                                                                 |
| `syn-32-3ch`               | 32-bit, 3 channels, frame length 32  | The same features with shifted bits at 32 bits                                                                                                                                                               |

### Clamp-edge recipes

Both clamp-edge streams are 16-bit stereo at 44100 Hz and start with four repeats
of the frames `4000`, `0`, `-4000`, `0`, each with equal channels. Rebuilding
either from these inputs reproduces its ALAC cookie and packets byte for
byte; the FFmpeg command also reproduces the whole file.

- `ref-16-stereo-clamp-edge`: then 8 silent frames, the frames `(16384, -16384)`,
  `(-24576, 24576)`, and `(100, -100)`, and 4 silent frames, 31 frames in all.
  Apple's reference `ALACEncoder` at `c38887c5`, with `SetFrameSize(1024)` and
  `SetFastMode(false)`, wrote its single packet into the corpus's minimal MP4.
- `ff-16-stereo-clamp-edge`: then the frames `(16384, -16384)` and
  `(-24576, 24576)`, 18 frames in all. FFmpeg 9.0.2 wrote it from the raw source:

  ```sh
  ffmpeg -f s16le -ar 44100 -ac 2 -i source.s16le \
    -c:a alac -compression_level 1 ff-16-stereo-clamp-edge.m4a
  ```

## Performance fixtures

`//test:ao_perf_baseline` (`test/perf/baseline/AlacDecodeBaselineTest.cpp`)
decodes the `perf/music-*.m4a` streams. Apple's ALAC reference encoder
(`macosforge/alac` `c38887c5`) wrote them from a synthetic music-like signal
(plucked notes with harmonics and decay, a bass line, and a low noise floor) at
frame length 4096, in the same minimal MP4 as the corpus:

| Fixture           | Configuration      | Frames |
| ----------------- | ------------------ | -----: |
| `music-16-stereo` | 16-bit, 2 channels | 176400 |
| `music-24-stereo` | 24-bit, 2 channels |  88200 |
| `music-24-6ch`    | 24-bit, 6 channels |  44100 |

## Fuzz seeds

Each `seeds/*.bin` file is one input for `LLVMFuzzerTestOneInput` in
`core/audio/test/detail/AlacPacketDecoderFuzzEntry.cpp`: a 24-byte
`ALACSpecificConfig` followed by one packet. The seeds reuse the
hand-built bitstreams of the unit tests under `core/audio/test/detail/`;
no encoder produced them. `//core/audio:audio_test` replays every seed through the
fuzz entry, which checks only that each runs cleanly; the unit tests assert the
expected results below.

| Seed                                   | Specification feature                                                                           | Expected result              |
| -------------------------------------- | ----------------------------------------------------------------------------------------------- | ---------------------------- |
| `uncompressed-pair-16.bin`             | Uncompressed CPE interleaved by sample index                                                    | 2 frames: `1 2`, `-3 -4`     |
| `rice-adaptive-mono-16.bin`            | Rice codes: escape, `s ≥ 2` and `s < 2` suffixes, history adaptation                            | 4 frames: `-3 100 -19 15`    |
| `zero-runs-mono-16.bin`                | Zero runs, including a run carried into the next code                                           | 8 frames: `3 0 0 2 -1 0 0 0` |
| `adaptive-filter-mono-16.bin`          | Adaptive filter with coefficient adaptation                                                     | 6 frames: `10 15 12 17 8 16` |
| `shifted-pair-24.bin`                  | Compressed 24-bit CPE: unmixing, then shift restoration                                         | 1 frame: `0x710 0x420`       |
| `skipped-elements-partial-quad-20.bin` | FIL and DSE skipping with byte alignment, partial frame, SCE + CPE + LFE slots at 20 bits       | 2 frames of 4 channels       |
| `wrapped-history-mono-16.bin`          | Rejected: zero run starting with `h ≥ 128` after `h << 2` wraps                                 | `ZeroRunHistoryOutOfRange`   |
| `residual-wrap-mono-32.bin`            | Rejected: escaped 32-bit residual with `u + z ≥ 2³² − 1`; the `bad-residual-wrap` corpus packet | `ResidualOutOfRange`         |

The `fuzz-*.bin` seeds come from exploratory libFuzzer runs under ASan and UBSan: about 2.2 billion executions with no findings, the last 286 million against the decoder as committed. They were chosen by size so that, with the hand-built seeds, they reach every coverage edge of the full fuzz corpus except the fuzz entry's guard for inputs shorter than a configuration: 195 of 196 edges, against 136 for the hand-built seeds alone, as `-runs=0` counts them in the build below. The script below does not produce them.

### Running the fuzzer

The fuzz entry builds outside Bazel with Clang. From the repository root:

```sh
out="$(mktemp -d)"
mkdir -p "$out/include/audio/detail" "$out/include/audio/test/detail"
ln -s "$PWD/core/audio/src/detail/AlacPacketDecoder.h" "$out/include/audio/detail/"
ln -s "$PWD/core/audio/test/detail/AlacPacketDecoderFuzzEntry.h" "$out/include/audio/test/detail/"
clang++ -std=c++26 -O1 -g -fsanitize=fuzzer,address,undefined \
  -fno-sanitize-recover=undefined -iquote "$out/include" \
  core/audio/src/detail/AlacPacketDecoder.cpp \
  core/audio/test/detail/AlacPacketDecoderFuzzEntry.cpp -o "$out/alac-fuzz"
mkdir "$out/corpus"
"$out/alac-fuzz" -artifact_prefix="$out/" -max_total_time=600 \
  "$out/corpus" test/data/audio/alac/seeds
```

libFuzzer adds new inputs only to the first directory, so the committed seeds stay unchanged. A clean run ends with `Done N runs`; a finding stops with a sanitizer report and writes a `crash-*` file to `$out`.

### Regenerating the seeds

Python 3.14.10 wrote the hand-built seeds with this script; run it with the output
directory as its argument.

```python
import struct
import sys
from pathlib import Path


class Bits:
    def __init__(self):
        self.bits = []

    def put(self, value, count):
        self.bits += [(value >> (count - 1 - i)) & 1 for i in range(count)]
        return self

    def bytes(self):
        padded = self.bits + [0] * (-len(self.bits) % 8)
        return bytes(int(''.join(map(str, padded[i:i + 8])), 2) for i in range(0, len(padded), 8))


def config(frame_length, bit_depth=16, pb=40, mb=10, kb=14, channels=1, rate=44100):
    return struct.pack('>IBBBBBBHIII', frame_length, 0, bit_depth, pb, mb, kb, channels, 255, 0, 0, rate)


def header(b, tag, count=None, shift=0, uncompressed=False, instance=0):
    b.put(tag, 3).put(instance, 4).put(0, 12).put(count is not None, 1).put(shift, 2).put(uncompressed, 1)
    if count is not None:
        b.put(count, 32)


def prelude(b, predictors, mix_bits=0, mix_res=0):
    b.put(mix_bits, 8).put(mix_res & 0xFF, 8)
    for mode, den_shift, pb_factor, coefs in predictors:
        b.put(mode, 4).put(den_shift, 4).put(pb_factor, 3).put(len(coefs), 5)
        for coef in coefs:
            b.put(coef & 0xFFFF, 16)


def rice(b, prefix, suffix, suffix_bits):
    b.put((1 << prefix) - 1, prefix).put(0, 1).put(suffix, suffix_bits)


def escape(b, code, bits):
    b.put(0x1FF, 9).put(code, bits)


def unary(b, residual, escape_bits):
    code = 2 * residual if residual >= 0 else -2 * residual - 1
    if code < 9:
        rice(b, code, 0, 0)
    else:
        escape(b, code, escape_bits)


END, SCE, CPE, LFE, DSE, FIL = 7, 0, 1, 3, 4, 6
seeds = {}

b = Bits()
header(b, CPE, uncompressed=True)
for sample in (1, 2, 0xFFFD, 0xFFFC):
    b.put(sample, 16)
b.put(END, 3)
seeds['uncompressed-pair-16.bin'] = config(2, channels=2) + b.bytes()

b = Bits()
header(b, SCE)
prelude(b, [(0, 0, 4, [])])
rice(b, 5, 0, 0)
escape(b, 200, 16)
rice(b, 2, 8, 4)
rice(b, 2, 0, 3)
b.put(END, 3)
seeds['rice-adaptive-mono-16.bin'] = config(4) + b.bytes()

b = Bits()
header(b, SCE)
prelude(b, [(0, 0, 0, [])])
for code in ((6, 0, 0), (0, 3, 8), (3, 0, 0), (0, 0, 7), (0, 0, 0), (0, 4, 8)):
    rice(b, *code)
b.put(END, 3)
seeds['zero-runs-mono-16.bin'] = config(8, mb=0) + b.bytes()

b = Bits()
header(b, SCE)
prelude(b, [(0, 2, 0, [1, 2])])
for residual in (10, 5, -3, 4, -6, 0):
    unary(b, residual, 16)
b.put(END, 3)
seeds['adaptive-filter-mono-16.bin'] = config(6, mb=200, kb=1) + b.bytes()

b = Bits()
header(b, CPE, shift=1)
prelude(b, [(0, 0, 0, []), (0, 0, 0, [])], mix_bits=1, mix_res=1)
b.put(0x10, 8).put(0x20, 8)
unary(b, 5, 17)
unary(b, 3, 17)
b.put(END, 3)
seeds['shifted-pair-24.bin'] = config(1, bit_depth=24, mb=200, kb=1, channels=2) + b.bytes()

b = Bits()
b.put(FIL, 3).put(0, 4)
b.put(DSE, 3).put(0, 4).put(1, 1).put(1, 8).put(0, 1).put(0xFF, 8)
b.put(FIL, 3).put(15, 4).put(0, 8)
for _ in range(14):
    b.put(0xFF, 8)
header(b, SCE, count=2, uncompressed=True)
for sample in (0x80001, 0x7FFFF):
    b.put(sample, 20)
header(b, CPE, uncompressed=True, instance=1)
for sample in (1, 2, 3, 4):
    b.put(sample, 20)
header(b, LFE, uncompressed=True)
for sample in (5, 6):
    b.put(sample, 20)
b.put(END, 3)
seeds['skipped-elements-partial-quad-20.bin'] = config(4, bit_depth=20, channels=4) + b.bytes()

b = Bits()
header(b, SCE)
prelude(b, [(0, 0, 7, [])])
for code in [65535] * 36 + [21485, 53979]:
    escape(b, code, 16)
seeds['wrapped-history-mono-16.bin'] = config(40, pb=255) + b.bytes()

b = Bits()
header(b, SCE, count=1)
prelude(b, [(0, 0, 4, [])])
escape(b, 0xFFFFFFFF, 32)
b.put(END, 3)
seeds['residual-wrap-mono-32.bin'] = config(4096, bit_depth=32) + b.bytes()

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
for name, data in seeds.items():
    (out / name).write_bytes(data)
```
