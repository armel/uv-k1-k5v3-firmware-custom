#!/usr/bin/env python3
"""Decode the raw batches the USB debug build of POCSAG BK ("POCSAG BK USB",
built with USB_DUMP=1) sends over the USB-C port while a host has it open.
Needs pyserial (not for --replay).

Each batch is a 4-byte header (A5 5A, the polarity the app chose, 1 in a
frame's first batch) and the 35 FIFO words as read (16-bit little-endian,
each word's bytes swapped against the air order, as fifoWord undoes). Every
codeword is shown with its state, and each page in both readings: numeric
and 7-bit, so a garbled page shows whether the bits or the reading were wrong.

  python3 test/usb_dump.py [/dev/ttyACM0] [--log raw.bin]
  python3 test/usb_dump.py --replay raw.bin
"""
import argparse
import struct
import sys
import time

from pocsag import IDLE, SYNC, correct

NUMERIC = "0123456789*U -)("
WORDS = 35


def fifo_word(w, i):
    c = (w[i] << 16) | w[i + 1]
    return ((c >> 8) & 0x00FF00FF) | ((c << 8) & 0xFF00FF00)


def ones(x):
    return bin(x & 0xFFFFFFFF).count("1")


class Pager:
    def __init__(self, quiet=False):
        self.page, self.pages, self.quiet = None, [], quiet

    def close(self):
        p, self.page = self.page, None
        if not p:
            return
        bits = p["bits"]
        num = "".join(NUMERIC[sum(bits[i + k] << k for k in range(4))] for i in range(0, len(bits) - 3, 4))
        alpha = "".join(c if 32 <= ord(c) < 127 else "<%02X>" % ord(c)
                        for c in (chr(sum(bits[i + k] << k for k in range(7))) for i in range(0, len(bits) - 6, 7)))
        bad = " (%d bad words)" % p["bad"] if p["bad"] else ""
        while alpha.endswith("<00>"):
            alpha = alpha[:-4]
        self.pages.append((p["ric"], p["func"], alpha, num.rstrip()))
        if self.quiet:
            return
        print("  PAGE %7d f%d%s" % (p["ric"], p["func"], bad))
        print("       alpha:   %s" % alpha)
        print("       numeric: %s" % num.rstrip())

    def batch(self, hdr, w):
        inv, first = hdr[2], hdr[3]
        if first:
            self.close()
            if not self.quiet:
                print("%s FRAME%s" % (time.strftime("%H:%M:%S"), " (inverted)" if inv else ""))
        row = []
        for k in range(0, 32, 2):
            raw = fifo_word(w, k)
            cw = raw ^ (0xFFFFFFFF if inv else 0)
            fixed = correct(cw)
            if cw in (0, 0xFFFFFFFF) or (k >= 8 and raw == fifo_word(w, k - 8) and ones(cw ^ IDLE) > 2):
                row.append("%08X s" % cw)
                self.close()
                continue
            if fixed is None:
                row.append("%08X X" % cw)
                if self.page:
                    self.page["bits"] += [0] * 20
                    self.page["bad"] += 1
                continue
            tag = "f" if fixed != cw else " "
            row.append("%08X%s%s" % (fixed, tag, "i" if fixed == IDLE else ("m" if fixed >> 31 else "a")))
            if fixed == IDLE:
                self.close()
            elif fixed >> 31:
                if self.page:
                    self.page["bits"] += [(fixed >> i) & 1 for i in range(30, 10, -1)]
            else:
                self.close()
                self.page = {"ric": (((fixed >> 13) & 0x3FFFF) << 3) | (k >> 2),
                             "func": (fixed >> 11) & 3, "bits": [], "bad": 0}
        nxt = fifo_word(w, 32) ^ (0xFFFFFFFF if inv else 0)
        if self.quiet:
            return
        print("  " + " ".join(row[:8]))
        print("  " + " ".join(row[8:]) + "  next %s" % ("SYNC" if ones(nxt ^ SYNC) <= 4 else "%08X" % nxt))


def frames(read):
    buf = b""
    while True:
        chunk = read()
        if chunk is None:
            return
        buf += chunk
        while True:
            i = buf.find(b"\xA5\x5A")
            if i < 0 or len(buf) < i + 4 + 2 * WORDS:
                buf = buf[i:] if i >= 0 else buf[-1:]
                break
            yield buf[i:i + 4], struct.unpack_from("<%dH" % WORDS, buf, i + 4), buf[i:i + 4 + 2 * WORDS]
            buf = buf[i + 4 + 2 * WORDS:]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port", nargs="?", default="/dev/ttyACM0")
    ap.add_argument("--log", help="append the raw batches to this file")
    ap.add_argument("--replay", help="decode a file written by --log")
    a = ap.parse_args()
    if a.replay:
        data = [open(a.replay, "rb").read()]
        read = lambda: data.pop() if data else None
    else:
        import serial
        s = serial.Serial(a.port, 115200, timeout=0.2)
        s.dtr = True
        read = lambda: s.read(4096)
    log = open(a.log, "ab") if a.log else None
    p = Pager()
    print("legend: a address, m message, i idle, f one bit put right, X past help, s stale/filler",
          file=sys.stderr)
    try:
        for hdr, w, raw in frames(read):
            if log:
                log.write(raw)
                log.flush()
            p.batch(hdr, w)
            sys.stdout.flush()
    except KeyboardInterrupt:
        pass
    p.close()


if __name__ == "__main__":
    main()
