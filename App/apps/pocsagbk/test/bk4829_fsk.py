#!/usr/bin/env python3
"""The BK4829's FSK receiver (REG_58 FSK 2.4K) as the app uses it, for the
emulated runs (test/emu_rx.py).

Behaviour as Ferrite (RT-950, BK4829) and the UV-K1 measurements found it,
from POCSAG RX 1.0's model, with what matters at 2400 bauds:
once the modem is on (REG_58 bit 0) and receiving (REG_59 bit 12) it needs
16 bytes of preamble (1010..., received after it was armed), then finds its
sync word (REG_5A/5B, 4 bytes) in either polarity, at the rate REG_72 sets:
not the sync codewords of the next batches, which no preamble precedes; each 16 bits that follow go to the FIFO
(REG_5F), the first byte off the air in the low half, until the REG_5D frame
length (interrupt "done"). Interrupts are latched in REG_02 (cleared when
read) and flagged in REG_0C bit 0 while enabled in REG_3F.

The FIFO is a ring of 8 words. A word that comes while it is full overwrites
the oldest one (lost). Reading it empty still moves the read position: it
returns the word that was there, an old one, as the chip does (pocsag branch,
log.txt: the 8 words again, cyclically). The almost-full interrupt rises when
a word brings the FIFO to 4 unread words; with miss > 0 that many of them are
not raised (Ferrite: "the modem doesn't always raise it"). A FIFO clear
(REG_59 bit 14) with RX left on does not restart the preamble search (Ferrite
clears it between frames all the time and still syncs).

  Modem(bits, rate, miss).read(reg, k) / .write(reg, value, k), k = the bit
  period now (bit periods since the line's first bit). .lost / .stale count
  the words overwritten and the empty reads: what the app must never cause."""
import random

IRQ_SYNC, IRQ_AF, IRQ_DONE = 0x0002, 0x1000, 0x2000
PREAMBLE_BITS = 128
TX_REGS = (0x30, 0x36)
# REG_30 values that keep the transmitter off: all off, and the RX chain of
# BK4819_RX_TurnOn (TX DSP, mic ADC and PA gain disabled).
RX_30 = (0x0000, 0xBFF1)
FIFO_WORDS, AF_WORDS = 8, 4


class Modem:
    def __init__(self, line, rate=0x60CA, miss=0.0, seed=1):
        self.line = list(line)
        self.rate, self.miss = rate, miss
        self.rng = random.Random(seed)
        self.reg = {}
        self.writes = []
        self.lost = self.stale = self.syncs = self.dones = 0
        self.mem = [0] * FIFO_WORDS
        self.reset(0)

    def reset(self, k):
        self.synced = self.done = self.af = False
        self.wr = self.rd = 0
        self.pending = self.words = 0
        self.armed_at = self.scan = k

    def level(self):
        return self.wr - self.rd

    def bit(self, k):
        return self.line[k] if 0 <= k < len(self.line) else self.rng.getrandbits(1)

    def push(self, w):
        self.mem[self.wr % FIFO_WORDS] = w
        self.wr += 1
        if self.level() > FIFO_WORDS:
            self.rd = self.wr - FIFO_WORDS
            self.lost += 1
        if self.level() >= AF_WORDS and not self.af:
            self.af = True
            if self.rng.random() >= self.miss:
                self.pending |= IRQ_AF

    def step(self, now):
        if not (self.reg.get(0x58, 0) & 1 and self.reg.get(0x59, 0) & 0x1000) or self.done:
            return
        if self.reg.get(0x72) != self.rate:
            return                              # another rate: nothing locks
        if not self.synced:
            sync = self.reg.get(0x5A, 0) << 16 | self.reg.get(0x5B, 0)
            pat = [(sync >> (31 - i)) & 1 for i in range(32)]
            neg = [1 - b for b in pat]
            k = max(self.armed_at + PREAMBLE_BITS, self.scan)
            while k + 32 <= now:
                if [self.bit(k + i) for i in range(32)] in (pat, neg) and \
                        all(self.bit(k - i) != self.bit(k - i - 1) for i in range(1, PREAMBLE_BITS)):
                    self.synced, self.pos = True, k + 32
                    self.pending |= IRQ_SYNC
                    self.syncs += 1
                    break
                k += 1
            self.scan = k
            if not self.synced:
                return
        size = (self.reg.get(0x5D, 0) >> 8 | ((self.reg.get(0x5D, 0) >> 5) & 7) << 8) + 1
        while self.pos + 16 <= now and not self.done:
            w = 0
            for i in range(16):
                w = w << 1 | self.bit(self.pos + i)
            self.pos += 16
            self.words += 1
            self.push((w >> 8 | w << 8) & 0xFFFF)
            if 2 * self.words >= size:
                self.done = True
                self.dones += 1
                self.pending |= IRQ_DONE

    def read(self, reg, now):
        self.step(now)
        if reg == 0x0C:
            return int(bool(self.pending & self.reg.get(0x3F, 0)))
        if reg == 0x02:
            p, self.pending = self.pending & self.reg.get(0x3F, 0), 0
            return p
        if reg == 0x5F:
            if self.level() <= 0:
                self.stale += 1                 # empty: an old word of the ring
            v = self.mem[self.rd % FIFO_WORDS]
            self.rd += 1
            if self.level() < AF_WORDS:
                self.af = False
            return v
        return self.reg.get(reg, 0)

    def write(self, reg, value, now):
        self.step(now)
        self.writes.append((reg, value))
        if reg in TX_REGS and not (reg == 0x30 and value in RX_30):
            raise RuntimeError("REG_%02X written: the receiver must not key the transmitter" % reg)
        if reg == 0x02:
            return
        was = self.reg.get(reg, 0)
        if reg == 0x58 and not value & 1:
            self.reset(now)
        if reg == 0x59 and value & 0x4000:
            self.rd = self.wr
            self.af = False
        self.reg[reg] = value
        if (reg == 0x58 and value & 1 and not was & 1) or (reg == 0x59 and value & 0x1000 and not was & 0x1000):
            self.armed_at = self.scan = now
