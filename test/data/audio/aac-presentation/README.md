# AAC presentation fixtures

- `signal.m4a` isolates MP4 edit timing over identical AAC-LC access units. `source-windows.s16le` provides the unencoded waveform reference (recipe below).
- [`drain-44100.m4a`](drain-44100-recipe.md) exercises seeks into delayed PCM at EOF and rewinds outside the decoder's history window. `drain-44100-windows.s16le` provides the unencoded waveform reference.
- [`single-au-44100.m4a`](drain-44100-recipe.md) contrasts cached raw EOF with edited playback that needs drain output. The test also checks a temporary variant whose media clock cannot represent a full access unit in whole ticks.
- [`implicit-sbr.m4a`](implicit-sbr-recipe.md) contains genuine dual-rate HE-AAC with no SBR declaration in the AudioSpecificConfig. A direct FDK decode of the first access unit distinguishes full SBR decoding from core-only output. The tests compare the edited variants with an edit-disabled Aobus session on the same provider.
- [`late-sbr.m4a`](implicit-sbr-recipe.md#regenerating-the-late-sbr-fixture) starts with core-only AAC; SBR first appears in zero-based access unit 10.

## 48 kHz AAC-LC edit timing

`signal.m4a` is a synthetic mono AAC-LC encode of 50,640 frames at 48 kHz.
The signal is active from the first through the last sample. A sweep mixed with
seeded filtered noise distinguishes nearby offsets, and a different terminal
sweep makes the final program frames identifiable.

The movie and media timescales are both 48,000. A single rate-1 edit presents
media interval `[1024, 51664)` as program frames `[0, 50640)`. The 51 access
units have media deltas of 1,024 ticks for the first 50 and 464 for the final
one. This makes the coded PCM extent (52,224 frames), media extent (51,664
frames), and presentation extent (50,640 frames) different. The test also
makes a temporary copy with `elst.media_time` advanced by 512 and the edit,
track, and movie durations shortened by 512. The resulting program is the
original source's `[512, 50640)`. A second temporary edit selects just
`[24000, 24032)` of that source: it starts well into the track and has a
zero whole-millisecond duration despite containing 32 playable frames.
Neither variant changes any access unit or media timing field.

`source-windows.s16le` contains just three concatenated windows of the original
**unencoded** signal: `[0, 1280)`, `[24000, 25280)`, and `[50128, 50640)`.
The first two cover both edit variants. Both late seeks land in program PCM
that requires draining buffered output on the measured FDK builds, even on the
shorter-delay build. Assertions don't use a fixed native delay or expected
native block boundaries. The waveform check compares at the declared frame,
without searching for a matching offset: its relative RMS error bound allows
lossy coding but rejects even a one-frame shift in the measured reference.

## Regenerate offline

Run in a scratch directory. The checked-in fixture was produced with Python
3.14.10 and FFmpeg 9.0.2's native AAC encoder. Neither tool runs in the test.

```python
from math import cos, tau
from pathlib import Path
from random import Random
from struct import pack

n = 50640
rng = Random(20261110)
u = [rng.uniform(-1, 1) for _ in range(n + 4)]
samples = []
for i in range(n):
    t = i / 48000
    phase = 510*t + 1790*t*t if i < n - 4096 else 2500*t + 2100*t*t
    noise = sum(a*b for a, b in zip(u[i:i+5], (1, 4, 6, 4, 1))) / 16
    samples.append(round(7600*cos(tau*phase) + 11800*noise))

Path('source.s16').write_bytes(pack(f'<{n}h', *samples))
windows = samples[:1280] + samples[24000:25280] + samples[50128:]
Path('source-windows.s16le').write_bytes(pack(f'<{len(windows)}h', *windows))
```

```sh
ffmpeg -hide_banner -loglevel warning -f s16le -ar 48000 -ac 1 -i source.s16 \
  -map_metadata -1 -c:a aac -profile:a aac_low -b:a 160k -threads 1 \
  -use_editlist 1 -movie_timescale 48000 signal.m4a
```

If re-encoding changes the MP4 layout, update the checked timing-field offsets in `AacPresentationTest.cpp`.

| File                   | SHA-256                                                            |
| ---------------------- | ------------------------------------------------------------------ |
| `signal.m4a`           | `31b17c28882ecdeea8249e3cc8308ef12038b81ef29ad62e5f28af3e20d19e91` |
| `source-windows.s16le` | `6cd08d67bba84aa11315994c0de0cb30f2c053d221930a77e299788bc9085df1` |
