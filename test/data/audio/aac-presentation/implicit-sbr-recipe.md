# Regenerating the implicit SBR fixture

The fixture was synthesized locally with FDK-AAC 2.0.3 and muxed with FFmpeg
9.0.2. It does not use a recorded or third-party signal. Generate it offline:

1. Generate 88,200 signed 16-bit mono samples at 44,100 Hz. Start with `seed = 41`
   and `slow = 0.0`. For sample index `i`, use the following operations in order.
   Use double precision for the signal and round to the nearest integer, with
   ties away from zero (`lround`).

   ```text
   seed = (1664525 * seed + 1013904223) modulo 2^32
   slow = 0.92 * slow + 0.08 * (((seed >> 16) - 32768) / 32768.0)
   t = i / 44100
   tau = 6.283185307179586
   pcm[i] = lround(7000 * sin(tau * (307*t + 1341*t*t))
                 + 4300 * cos(tau * (91*t + 145*t*t))
                 + 1000 * sin(tau * 14000*t) + 11000 * slow)
   ```

2. Encode with the FDK `aacEncEncode` API: `AACENC_AOT=5` (HE-AAC),
   `AACENC_SBR_RATIO=2`, `AACENC_SIGNALING_MODE=0` (implicit),
   `AACENC_SAMPLERATE=44100`, `AACENC_CHANNELMODE=MODE_1`,
   `AACENC_BITRATE=48000`, and `AACENC_TRANSMUX=TT_MP4_RAW`. Leave other
   settings at their defaults. Feed 2,048 samples at a time (the final input
   chunk is shorter), then pass `numInSamples=-1` until `AACENC_ENCODE_EOF`.
   Keep all 46 nonempty access units. `aacEncInfo` reports an ASC of `13 88`,
   `nDelay=5058`, and `nDelayCore=4096`.

3. Use FFmpeg's `ipod` muxer (`libavformat`), with `AVFMT_FLAG_BITEXACT`,
   `movie_timescale=44100`, and `use_editlist=1`. Make one mono AAC stream
   with 44,100 Hz sample rate, time base `1/44100`, frame size 2,048, and
   exactly the encoder's two ASC bytes as extradata. Before passing each
   raw AU to `av_interleaved_write_frame`, mark it as a key packet and use
   `pts = dts = 2048 * i - 5058` and
   `duration = min(2048, 88200 - dts)` for its zero-based AU index `i`.

This yields one rate-1 edit with `media_time=5058` and duration 88,200. The
media clock is 44,100 Hz and the media duration is 93,258 ticks. The two
`stts` entries describe 45 access units of 2,048 ticks and one of 1,098 ticks. The core-delay and no-edit
variants change MP4 metadata only; they are made by the test.

The checked-in `implicit-sbr.m4a` has SHA-256
`f222ac582e49f5a919bb942b5b7e75876ebe026b934f297610e6a9ef9c588fee`.
A different muxer build may move boxes; verify the field offsets used by
[`AacImplicitSbrTest.cpp`](../../../../core/audio/test/AacImplicitSbrTest.cpp)
before replacing this fixture.

## Regenerating the late SBR fixture

1. Extract the first 24 access units (AUs) of the checked-in `implicit-sbr.m4a`
   by reading the `size` bytes at each packet's `pos`. Ignore the edit list so
   extraction includes the leading AUs:

   ```sh
   ffprobe -v error -ignore_editlist 1 -select_streams a:0 \
     -show_packets -show_entries packet=pos,size -of json implicit-sbr.m4a
   ```

2. Zero one FIL extension payload per AU for AUs 0–9, preserving the AAC core,
   FIL headers, and lengths. The ranges below are half-open, listed in AU order,
   and counted from each AU's first bit (MSB first). Leave AUs 10–23 unchanged,
   so SBR first appears in AU 10.

   ```text
   [(45, 125), (2945, 3001), (2582, 2766), (2453, 2597), (2418, 2570),
    (2264, 2440), (2258, 2386), (2148, 2292), (2192, 2288), (2148, 2236)]
   ```

3. Repeat the libavformat mux step above with `movie_timescale=22050` and
   `use_editlist=1`. Set the mono AAC stream to 22,050 Hz, time base `1/22050`,
   frame size 1,024, and the unchanged two-byte ASC `13 88` (hex). Mark each
   raw AU as a key packet and set `pts = dts = 1024 * i - 256` and
   `duration = 1024` for its zero-based index `i`.

This yields a single rate-1 edit presenting media interval `[256, 24576)`.
`late-sbr.m4a` is 7,721 bytes with SHA-256
`10c0aa5dc3217efbe982dbda64f03b7d5fe6923c1ec10bba04d68957ce125a23`.
