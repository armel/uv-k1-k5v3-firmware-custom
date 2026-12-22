#!/usr/bin/env python3
# Bad Apple encoder: raw 8-bit grey frames (extract_frames.swift) -> the bit
# stream the app plays (badapple.ba), then decodes it again the way
# badapple_app.c does and checks every frame.
#
#   swiftc -O extract_frames.swift -o /tmp/extract_frames
#   /tmp/extract_frames vid.mp4 /tmp/ba128x64.gray 128 64
#   python3 encode.py /tmp/ba128x64.gray badapple.ba [--step 2] [--width 128]
#
# The picture is W x 64, 1 bit (128: the 4:3 film stretched to the whole
# LCD; narrower, centred between two side bars, dark or clear, see
# decode_like_c). Codec (see the README): an adaptive binary context model
# feeding the LZMA range coder, no division, 2 KiB of probabilities.
#
# Scan order follows the ST7565 memory: page p (rows 8p..8p+7) by page, column
# x by column inside it, bit b (row 8p+b) by bit inside the column byte. Each
# page first gets one bit "changed since the previous frame"; an unchanged page
# costs nothing more. A pixel of a changed page is coded under a 10-bit
# context of already decoded pixels of this frame and pixels of the previous
# frame (ctx_bits below, the C code builds the same bits from page bytes).
#
# Out of the picture: rows above 0 / below 63 read 0, columns left of 0 or
# right of 85 read 1, the row rule first. The decoder never reads the bars:
# they follow the picture's edge columns (BAR_DARK / BAR_CLEAR, hysteresis).
import struct
import sys

W, H, PAGES = 128, 64, 8      # W: --width
X0 = 0                        # first LCD column of the picture, (128 - W) / 2
CTX_BITS = 10
PROB_BITS = 11                # LZMA bit model
PROB_ONE = 1 << PROB_BITS
SHIFT = 4                     # adaptation speed
TOP = 1 << 24
MAGIC = b"BAP1"
BAR_DARK, BAR_CLEAR = 96, 32  # lit pixels of the two edge columns (of 128)


# ---- context ---------------------------------------------------------------
def px(a, x, y):
    if y < 0 or y >= H:
        return 0
    if x < 0 or x >= W:
        return 1
    return a[y][x]


def ctx_bits(cur, prev, x, y):
    """Causal context of pixel (x, y) in page-column-bit order."""
    b = y & 7
    sw = px(cur, x - 1, y + 1) if b != 7 else 0   # (x-1, y+1): next page not decoded
    return (px(cur, x, y - 1)              # N
            | px(cur, x, y - 2) << 1       # NN
            | px(cur, x - 1, y) << 2       # W
            | px(cur, x - 1, y - 1) << 3   # NW
            | sw << 4                      # SW
            | px(prev, x, y) << 5          # P
            | px(prev, x, y - 1) << 6      # P north
            | px(prev, x, y + 1) << 7      # P south
            | px(prev, x - 1, y) << 8      # P west
            | px(prev, x + 1, y) << 9)     # P east


# ---- LZMA range coder ------------------------------------------------------
class Encoder:
    def __init__(self):
        self.low, self.range, self.cache, self.csize = 0, 0xFFFFFFFF, 0, 1
        self.out = bytearray()

    def _shift_low(self):
        if self.low < 0xFF000000 or self.low >= 1 << 32:
            carry = self.low >> 32
            temp = self.cache
            while True:
                self.out.append((temp + carry) & 0xFF)
                temp = 0xFF
                self.csize -= 1
                if self.csize == 0:
                    break
            self.cache = (self.low >> 24) & 0xFF
        self.csize += 1
        self.low = (self.low << 8) & 0xFFFFFFFF

    def bit(self, probs, i, v):
        p = probs[i]
        bound = (self.range >> PROB_BITS) * p
        if v == 0:
            self.range = bound
            probs[i] = p + ((PROB_ONE - p) >> SHIFT)
        else:
            self.low += bound
            self.range -= bound
            probs[i] = p - (p >> SHIFT)
        while self.range < TOP:
            self.range = (self.range << 8) & 0xFFFFFFFF
            self._shift_low()

    def finish(self):
        for _ in range(5):
            self._shift_low()
        return bytes(self.out)


# Probability slots: the pixel contexts, then one for the page flags.
NPROB = (1 << CTX_BITS) + 1
P_PAGE = 1 << CTX_BITS


def encode(frames):
    enc = Encoder()
    probs = [PROB_ONE // 2] * NPROB
    prev = [[0] * W for _ in range(H)]
    for cur in frames:
        for p in range(PAGES):
            rows = range(8 * p, 8 * p + 8)
            changed = any(cur[y] != prev[y] for y in rows)
            enc.bit(probs, P_PAGE, 1 if changed else 0)
            if not changed:
                continue
            for x in range(W):
                for y in rows:
                    enc.bit(probs, ctx_bits(cur, prev, x, y), cur[y][x])
        prev = cur
    return enc.finish()


# ---- decoder, written as badapple_app.c works -------------------------------
def decode_like_c(stream, nframes):
    """In-place decode over a 128 x 8 page buffer, as the app does: the LCD
    bytes are the previous frame until overwritten, line[x] keeps the previous
    frame's byte of the page above, pleft the previous byte left of x."""
    pos = 1                                   # byte 0 of an LZMA stream is 0
    code = int.from_bytes(stream[1:5], "big")
    pos = 5
    rng = 0xFFFFFFFF
    probs = [PROB_ONE // 2] * NPROB
    lcd = [bytearray(128) for _ in range(PAGES)]
    for p in range(PAGES):                    # bars: columns 0..20, 107..127
        for c in list(range(X0)) + list(range(X0 + W, 128)):
            lcd[p][c] = 0xFF
    line = bytearray(W)
    bars = 0xFF

    def nextbyte():
        nonlocal pos
        v = stream[pos] if pos < len(stream) else 0
        pos += 1
        return v

    def bit(i):
        nonlocal code, rng
        pr = probs[i]
        bound = (rng >> PROB_BITS) * pr
        if code < bound:
            rng = bound
            probs[i] = pr + ((PROB_ONE - pr) >> SHIFT)
            v = 0
        else:
            code -= bound
            rng -= bound
            probs[i] = pr - (pr >> SHIFT)
            v = 1
        if rng < TOP:
            rng = (rng << 8) & 0xFFFFFFFF
            code = ((code << 8) | nextbyte()) & 0xFFFFFFFF
        return v

    out = []
    for _ in range(nframes):
        for p in range(PAGES):
            page = lcd[p]
            if not bit(P_PAGE):
                line[:] = page[X0:X0 + W]     # previous frame of this page
                continue
            up = lcd[p - 1] if p else None    # this frame, page above
            down = lcd[p + 1] if p < 7 else None
            pleft = 0xFF                      # previous frame, column x - 1 (bar)
            for x in range(W):
                c = X0 + x
                # This frame: column x and x - 1, page above in the low byte.
                cu = up[c] if up else 0
                if x:
                    lw = (up[c - 1] if up else 0) | page[c - 1] << 8
                else:                         # left of the picture: lit
                    lw = 0xFFFF if up else 0xFF00
                # Previous frame: column x over pages p - 1, p, p + 1.
                pw = (line[x] if p else 0) | page[c] << 8 | (down[c] if down else 0) << 16
                pe = page[c + 1] if x + 1 < W else 0xFF   # previous frame, x + 1
                old = page[c]
                cb = 0
                for b in range(8):
                    cw = cu | cb << 8
                    s = 8 + b
                    ctx = ((cw >> (s - 1)) & 1
                           | ((cw >> (s - 2)) & 1) << 1
                           | ((lw >> s) & 1) << 2
                           | ((lw >> (s - 1)) & 1) << 3
                           | (((lw >> (s + 1)) & 1) if b != 7 else 0) << 4
                           | ((pw >> s) & 1) << 5
                           | ((pw >> (s - 1)) & 1) << 6
                           | ((pw >> (s + 1)) & 1) << 7
                           | ((pleft >> b) & 1) << 8
                           | ((pe >> b) & 1) << 9)
                    cb |= bit(ctx) << b
                page[c] = cb
                line[x] = old
                pleft = old
        n = sum(bin(pg[X0]).count("1") + bin(pg[X0 + W - 1]).count("1") for pg in lcd)
        new = 0xFF if n >= BAR_DARK else 0 if n <= BAR_CLEAR else bars
        if new != bars:
            bars = new
            for pg in lcd:
                for c in list(range(X0)) + list(range(X0 + W, 128)):
                    pg[c] = bars
        out.append([bytes(pg) for pg in lcd])
    return out


def frames_from_grey(path, step):
    data = open(path, "rb").read()
    n = len(data) // (W * H)
    frames = []
    for i in range(0, n, step):
        o = i * W * H
        # Dark film pixel (< 50 %) = lit LCD pixel = 1.
        frames.append([[1 if data[o + y * W + x] < 128 else 0 for x in range(W)]
                       for y in range(H)])
    return frames


def to_pages(f):
    pages = []
    for p in range(PAGES):
        pg = bytearray(128)
        for c in list(range(X0)) + list(range(X0 + W, 128)):
            pg[c] = 0xFF
        for x in range(W):
            v = 0
            for b in range(8):
                v |= f[8 * p + b][x] << b
            pg[X0 + x] = v
        pages.append(bytes(pg))
    return pages


def main():
    global W, X0
    args = sys.argv[1:]
    if "--width" in args:
        i = args.index("--width")
        W = int(args[i + 1])
        del args[i:i + 2]
        if not 8 <= W <= 128 or W % 2:
            sys.exit("--width must be even, 8 to 128")
        X0 = (128 - W) // 2
    step = 2
    if "--step" in args:
        i = args.index("--step")
        step = int(args[i + 1])
        del args[i:i + 2]
    src, dst = args
    frames = frames_from_grey(src, step)
    stream = encode(frames)
    fps_x10 = 300 // step
    # Header: magic, frame count, frames per second x 10, picture W, H.
    head = MAGIC + struct.pack("<HHBB", len(frames), fps_x10, W, H)
    open(dst, "wb").write(head + stream)
    print(f"{len(frames)} frames at {fps_x10 / 10:g} fps: {len(stream)} B "
          f"({len(stream) / 1024:.1f} KiB) -> {dst}")

    dec = decode_like_c(stream, len(frames))
    pic = slice(X0, X0 + W)
    bad = sum(1 for f, d in zip(frames, dec)
              if [pg[pic] for pg in to_pages(f)] != [pg[pic] for pg in d])
    print("check: every frame decodes" if bad == 0 else f"check FAILED: {bad} frames differ")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
