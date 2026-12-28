# Bad Apple

This fan project based on Touhou Project plays the full Bad Apple!! film
on the 128 x 64 ST7565 at 15 fps (3286 frames, 3 min 39 s). The video uses
the full screen in 1 bit per pixel. The BK4819 plays the melody and bass.

The app uses 47 pages of the app pool (188 KiB). It contains
a decoder root, the first 64 KiB of the film in the assets, the rest in 57
data leaves, one extra leaf for the melody and a tiny guard leaf.

Keys: **MENU** pause (the green LED stays on while paused), **F** sound off/on
(saved), **EXIT** quit. The film loops.

## Files

| File | Role |
|---|---|
| `badapple.ba` | the encoded film (stream header + range-coded bytes), committed |
| `badapple_app.c` | root: decoder and player |
| `badapple_melody.txt` | melody notes (melody/bass Hz, duration ms), from `badderapple.mid` at 138 BPM with the reference film's 1.34 s lead-in |
| `gen_leaves.py` | build step: cuts the stream into `badapple_assets.bin` and `leafNN.bin`, packs the melody into one extra leaf, writes `badapple_stream.h` |
| `encode.py` | offline: grey frames -> `badapple.ba`, then checks every frame with a Python copy of the C decoder |
| `extract_frames.swift` | offline, macOS: the video -> raw grey frames (AVFoundation, no ffmpeg) |

## Codec

- Frames in ST7565 order: page by page, column by column, bit by bit. The
  decoder writes each pixel straight into the status line / frame buffer
  byte that the LCD shows.
- One bit per page: changed since the last frame or not.
- Each pixel of a changed page is coded under a 10-bit context: N, NN, W, NW,
  SW of this frame (SW is 0 on the last row of a page, the next page is not
  decoded yet) and the same pixel, N, S, W, E of the last frame. Rows outside
  the picture read 0, columns outside read 1, whatever the LCD shows there.
- LZMA bit model (11-bit probabilities, adaptation shift 4) and LZMA range
  coder: one multiply per pixel, no division. 1025 probabilities, 2 KiB on the
  stack (APRS RX is suspended while an app runs, which leaves the app about
  3.7 KiB of stack).
- In-place decoding: the LCD buffer holds the last frame until a byte is
  overwritten; `line[]` keeps the last frame's page above, `pleft` its byte
  on the left.

Sizes measured on the film at 15 fps: 86 x 64 (proportions kept) raw
2.2 MiB, XOR + RLE 450 KiB, this codec 136 KiB; 128 x 64 stretched, this
codec 177 KiB. For comparison, hackffm's ESP32_BadApple `video.hs` (128 x 64,
30 fps, RLE + heatshrink, no delta between frames) is 908 KB.

## A narrower picture

`encode.py --width 86` keeps the film's proportions: the picture is centred
between two side bars. The model never reads them, so they are free to show
anything: after each frame they follow the picture's two edge columns (128
pixels), dark from 96 lit pixels, clear at 32 or fewer, unchanged in between
(22 switches over the film, at scene cuts). `BA_W` from the stream header
compiles them in.

## Leaves and assets as data

The root reads the stream one window at a time, through `__leaf_win`
(app.ld):

1. the first 64 KiB - 1 are the app's assets: `asset_read` copies them into
   the window `BA_CHUNK` bytes at a time (32 segments);
2. the rest are data leaves: `leaf_load` copies each into the window and
   checks its CRC; nothing makes a leaf code;
3. the melody leaf holds two tables of BK4819 register values, a duration
   table and 945 two-byte note codes (1988 bytes in total).
4. a two-byte guard leaf forces the loader to reload the melody after an
   asset read.

## Music playback

The film and melody share the same 2048-byte window. During the first
32 segments, `asset_read` overwrites the window without updating the cached
leaf ID. Loading the guard leaf first prevents `leaf_load` from mistaking
video bytes for a cached melody. Once the film reaches the video leaves,
loading each video leaf updates the ID automatically.

`music_poll()` schedules each note relative to the previous deadline using
`cycles_48mhz`. It writes the melody to `REG_71` and the bass to `REG_72`.
Before decoding the next frame, `window_restore()` reloads the video segment
and restores the decoder position.

**MENU** pauses the film and mutes the tones. Resuming shifts both schedules
by the time spent on pause. **F** switches the speaker amplifier off or on: the
notes go on unheard, so the music is still in step when the sound comes back.
The choice is saved with `cfg_save` (one byte) for the next launch.
**EXIT** stops playback and restores the saved tone registers. The melody ends
about 1.6 s before the last frame.

The melody and guard use two of the 64 leaf slots, leaving 62 for video.
The root must fit the 2048 bytes outside the leaf window (app.ld checks it).

## Regenerate the stream

```bash
swiftc -O extract_frames.swift -o /tmp/extract_frames
/tmp/extract_frames vid.mp4 /tmp/ba128x64.gray 128 64
python3 encode.py /tmp/ba128x64.gray badapple.ba --step 2 --width 128
```

`--step 2` keeps one frame in two of the 30 fps film. A dark film pixel
(below 50 % grey) is a lit LCD pixel. For the 86 x 64 picture, extract at
86 64 and pass `--width 86`.
