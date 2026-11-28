# 44.1 kHz AAC drain fixtures

`drain-44100.m4a` presents 614,848 mono frames from media tick 1,024, with
movie and media timescales both 44,100. Its 602 coded access units (AUs)
have media deltas of 1,024 ticks except the last, which has 448. Most of
the source is silent to keep the fixture small. The active 500 ms seek
point is more than 12 seconds behind EOF, outside the replay window. The
13,941 ms seek returns the last 50 frames; the test checks the selected
provider's delay to ensure these frames start in native drain output.

`drain-44100-windows.s16le` contains three concatenated windows from the
original unencoded signal: `[0, 512)`, `[22050, 22562)`, and
`[614336, 614848)`. The test compares samples at their declared positions,
with no alignment search. `single-au-44100.m4a` carries only zero-based AU
22 from the long file and selects media interval `[128, 896)` at rate 1.
It retains the donor's `12 08 56 e5 00` AudioSpecificConfig (AAC-LC with
SBR explicitly absent). The unedited control disables this edit without
changing the AU or configuration.

## Regenerate offline

Run in a scratch directory. These files were produced with Python 3.14.10
and FFmpeg 9.0.2. Write `source.s16` and the source windows:

```python
from math import cos, tau
from pathlib import Path
from random import Random
from struct import pack

rate, n = 44100, 614848
rng = Random(20261110)
noise = [rng.uniform(-1, 1) for _ in range(n + 4)]
samples = []
for i in range(n):
    if i < 33075:
        t = i / rate
        phase = 510*t + 1790*t*t
    elif i >= n - 12288:
        t = (i - (n - 12288)) / rate
        phase = 2500*t + 2100*t*t
    else:
        samples.append(0)
        continue
    filtered = sum(a*b for a, b in zip(noise[i:i+5], (1, 4, 6, 4, 1))) / 16
    samples.append(round(7600*cos(tau*phase) + 11800*filtered))

Path('source.s16').write_bytes(pack(f'<{n}h', *samples))
windows = samples[:512] + samples[22050:22562] + samples[-512:]
Path('drain-44100-windows.s16le').write_bytes(pack(f'<{len(windows)}h', *windows))
```

Encode with an edit, then packet-copy just AU 22 directly from MP4 to
preserve the full decoder configuration. Do not remux through ADTS.

```sh
ffmpeg -hide_banner -loglevel error -f s16le -ar 44100 -ac 1 -i source.s16 \
  -map_metadata -1 -c:a aac -profile:a aac_low -b:a 160k -threads 1 \
  -use_editlist 1 -movie_timescale 44100 drain-44100.m4a
ffmpeg -hide_banner -loglevel error -ignore_editlist 1 -i drain-44100.m4a \
  -map_metadata -1 -c:a copy -bsf:a 'noise=drop=not(eq(n\,22))' \
  -use_editlist 0 -movie_timescale 44100 one-copy-no-edit.m4a
```

Append the single rate-1 edit to `trak`. The `moov` box is at EOF, so the
edit does not move the encoded packet or invalidate its offset.

```python
from pathlib import Path
from struct import pack, pack_into, unpack_from

buf = bytearray(Path('one-copy-no-edit.m4a').read_bytes())

def box_pos(tag, start=0):
    return buf.index(tag, start) - 4

def u32(offset):
    return unpack_from('>I', buf, offset)[0]

moov = box_pos(b'moov')
trak = box_pos(b'trak', moov)
assert moov + u32(moov) == len(buf)
end = trak + u32(trak)
elst = pack('>I4sIIIII', 28, b'elst', 0, 1, 768, 128, 0x10000)
edts = pack('>I4s', 8 + len(elst), b'edts') + elst
for tag, field in ((b'mvhd', 24), (b'tkhd', 28)):
    pos = box_pos(tag, moov)
    assert buf[pos + 8] == 0 and u32(pos + field) == 1024
    pack_into('>I', buf, pos + field, 768)
for pos in (moov, trak):
    pack_into('>I', buf, pos, u32(pos) + len(edts))
buf[end:end] = edts
Path('single-au-44100.m4a').write_bytes(buf)
```

Use `ffprobe -ignore_editlist 1 -show_streams -show_packets -show_data` to
inspect the config and packet payloads without applying the edit.

| File                        | SHA-256                                                            |
| --------------------------- | ------------------------------------------------------------------ |
| `drain-44100.m4a`           | `aabc357c5c32e481f759fee1613953b09d38d87c211ebf9a6bc7460dd48694ca` |
| `drain-44100-windows.s16le` | `3a71e770093f96bc1aa4dfc5848e2beb3d1abeb4739a78bea79de4c50486034e` |
| `single-au-44100.m4a`       | `29d97fe688fd9cce8392742baf4b9e3e4f5e59b55dd0ecb7396dfc6732c6f8fa` |
