#!/usr/bin/env python3
"""Compare POCSAG BK's raw batches (the USB build, test/usb_dump.py --log)
with multimon-ng's output for the same channel and time, and print counts
only: no address, no text.

  python3 test/compare_multimon.py raw.bin multimon.txt

raw.bin is what usb_dump.py --log wrote; multimon.txt the lines of
`multimon-ng -a POCSAG512 -a POCSAG1200 -a POCSAG2400 -f alpha`. A page is
the pair (address, text); multimon-ng's control characters (<NUL>, <LF>, ...)
and the app's (<00>, <0A>, ...) are mapped back to the same bytes first.
"""
import re
import sys

import usb_dump
from pocsag import correct

NAMES = ["NUL", "SOH", "STX", "ETX", "EOT", "ENQ", "ACK", "BEL", "BS", "HT", "LF", "VT", "FF",
         "CR", "SO", "SI", "DLE", "DC1", "DC2", "DC3", "DC4", "NAK", "SYN", "ETB", "CAN", "EM",
         "SUB", "ESC", "FS", "GS", "RS", "US", "DEL"]


def norm(text, names=False):
    """The text as bytes, trailing NULs dropped: the app's <XX> (hex), or with
    names multimon-ng's <NAME> (<NUL>, <FF>, ...), back to their character."""
    if names:
        text = re.sub(r"<(%s)>" % "|".join(NAMES),
                      lambda m: chr(127 if m.group(1) == "DEL" else NAMES.index(m.group(1))), text)
    else:
        text = re.sub(r"<([0-9A-F]{2})>", lambda m: chr(int(m.group(1), 16)), text)
    return text.rstrip("\0 ")


def radio_pages(path):
    """The pages and codeword counts of the app's raw batches, read as the app
    reads function 0 in the ASTRID dialect: the 7-bit view when the page is
    text, else the digits (the comparison takes either)."""
    data = [open(path, "rb").read()]
    pg = usb_dump.Pager(quiet=True)
    frames = words = fixed = lost = 0
    for hdr, w, raw in usb_dump.frames(lambda: data.pop() if data else None):
        frames += hdr[3]
        for k in range(0, 32, 2):
            cw = usb_dump.fifo_word(w, k) ^ (0xFFFFFFFF if hdr[2] else 0)
            if cw in (0, 0xFFFFFFFF):
                continue
            c = correct(cw)
            words += 1
            fixed += c is not None and c != cw
            lost += c is None
        pg.batch(hdr, w)
    pg.close()
    return pg.pages, frames, words, fixed, lost


def multimon_pages(path):
    pages = []
    for line in open(path, errors="replace"):
        m = re.search(r"POCSAG(\d+): Address:\s*(\d+)\s+Function:\s*(\d)(?:\s+Alpha:\s+(.*))?", line)
        if m:
            pages.append((int(m.group(2)), norm(m.group(4) or "", names=True)))
    return pages


def main():
    radio, frames, words, fixed, lost = radio_pages(sys.argv[1])
    mm = multimon_pages(sys.argv[2])
    r_text = {(ric, norm(a)) for ric, f, a, n in radio if norm(a)} | \
             {(ric, norm(n)) for ric, f, a, n in radio if norm(n)}
    r_any = {ric for ric, f, a, n in radio}
    m_text = {(ric, t) for ric, t in mm if t}
    m_tone = {ric for ric, t in mm if not t}
    both = {p for p in m_text if p in r_text}
    print("radio:     %d frames, %d codewords: %d right, %d put right, %d past help"
          % (frames, words, words - fixed - lost, fixed, lost))
    print("radio:     %d pages (%d with text)" % (len(radio), sum(1 for r in radio if norm(r[2]) or norm(r[3]))))
    print("multimon:  %d pages (%d distinct with text)" % (len(mm), len(m_text)))
    print("text pages multimon-ng decoded, the app identical: %d of %d" % (len(both), len(m_text)))
    print("text pages multimon-ng decoded, the app missed:    %d" % len(m_text - both))
    print("address-only pages multimon-ng decoded, the app had the address: %d of %d"
          % (len(m_tone & r_any), len(m_tone)))
    m_ric = {ric for ric, t in mm}
    print("addresses the app decoded that multimon-ng did not: %d" % len(r_any - m_ric))


if __name__ == "__main__":
    main()
