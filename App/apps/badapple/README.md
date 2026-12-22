# Bad Apple

The whole Bad Apple!! film on the 128 x 64 ST7565: 3286 frames, 15 fps,
3 min 39 s, in 1 bit on the whole screen (the 4:3 film stretched to 128 x 64).
One paged app of about 46 pages of the app pool (184 KiB): a decoder root,
the first 64 KiB of the film in the assets and the rest in 57 data leaves.

Keys: **MENU** pause (the green LED stays on while paused), **EXIT** quit.
The film loops.

## Files

| File | Role |
|---|---|
| `badapple.ba` | the encoded film (stream header + range-coded bytes), committed |
| `badapple_app.c` | root: decoder and player |
| `gen_leaves.py` | build step: cuts the stream into `badapple_assets.bin` and `leafNN.bin`, writes `badapple_stream.h` |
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
   checks its CRC; nothing makes a leaf code.

`asset_read` writing the window leaves the loader's idea of the leaf in it
unchanged. Each pass of the film ends on the last leaf and starts on the
assets, then asks for leaf 0, which is not the last one: `leaf_load` copies it
(`BA_LEAVES >= 2`, a static assert).

`LEAF_WIN_SIZE` (0x800, 2048 B) times 64 leaves must hold what the assets do
not: `gen_leaves.py` stops the build and gives the window needed otherwise.
The root has `4096 - LEAF_WIN_SIZE` bytes, 2 KiB.

## Regenerate the stream

```bash
swiftc -O extract_frames.swift -o /tmp/extract_frames
/tmp/extract_frames vid.mp4 /tmp/ba128x64.gray 128 64
python3 encode.py /tmp/ba128x64.gray badapple.ba --step 2 --width 128
```

`--step 2` keeps one frame in two of the 30 fps film. A dark film pixel
(below 50 % grey) is a lit LCD pixel. For the 86 x 64 picture, extract at
86 64 and pass `--width 86`.
