#!/usr/bin/env python3
"""The built app (../pocsagbk.bin, ../pocsagbk_assets.bin) run on an emulated
Cortex-M0 (Unicorn) against a model of the BK4829 FSK receiver at BAUD bauds
(2400, 1200 or 512, from the environment; the app's rate saved to match, with
the ASTRID dialect: function 0's text rule; DAPNET's at 1200 too)
(test/bk4829_fsk.py), fed with transmissions built by test/pocsag.py: the
pages the app shows (walked with DOWN in the compact view) are checked
against the ones sent, and its counters (key 3) against the codewords sent.
The screens are what the app hands to the font services (text, line or y);
the frequency is never drawn (draw_frequency is a failure).

The app reaches the radio only through the app_api_t table (level 5, 440 B,
parsed from ../../app_api.h): every service is a Python stub. Time is the
emulator's: each service call takes 5 us, an idle interrupt poll 100 us, a
whole-screen blit 11 ms. cycles_48mhz starts 10 s before its wrap, as the
loader sets it, and runs off the MCU clock, which the skew sets apart from
the modem's bit clock (+1 %: the MCU fast). Writes outside the app area, the
stack and the frame buffer, and characters outside 32-126 handed to the font,
are failures, and so are the model's lost and stale FIFO words.

rec_log is a model of the record log with its two log sectors: the app's RAM
queue in front, FLUSH moves it to the "flash", which keeps what the log keeps
(the record up to its length byte and the characters, rounded up to 4) and
survives a relaunch (Log). A FLUSH that writes while the modem is on and a
frame ran less than 1.2 s ago (on the MCU clock) is a failure.

Each case runs at MCU clock skews -1 %, 0, +1 %, with every almost-full
interrupt raised and with half of them missed; a long transmission also runs
with none raised (time and the frame's length only).

The model locks on REG_72 alone: it ignores REG_58 (the modem's mode and
bandwidth), so a pass at 1200 or 512 shows the app's timing, not that the chip
receives that rate with that REG_58.

USB=1 tests the USB debug build (USB_DUMP=1 ./build.sh): a host holds the
USB-C port in every case, and the 'usb' case decodes the batches it got
(test/usb_dump.py). Without it the normal build is tested: a host holds the
port too, and any serial_* call is a failure; the 'usb' case is skipped.

  python3 -m venv /tmp/emu && /tmp/emu/bin/pip install unicorn
  /tmp/emu/bin/python test/emu_rx.py   (after ../../../compile-app.sh pocsagbk)
  BAUD=512 /tmp/emu/bin/python test/emu_rx.py
  USB=1 BAUD=1200 /tmp/emu/bin/python test/emu_rx.py   (after the USB build)
"""
import os
import random
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pocsag
from bk4829_fsk import Modem

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UcError
from unicorn.arm_const import (UC_CPU_ARM_CORTEX_M0, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC)

APP = os.path.join(HERE, "..")
VMA = 0x20000280
RAM, RAM_SZ = 0x20000000, 0x4000
API, FB, STATUS = 0x20002800, 0x20002C00, 0x20002F80
TRAP, EXIT = 0x30000000, 0x30000FC0
API_SIZE, API_LEVEL = 440, 5
BAUDS = [2400, 1200, 512]       # the app's rates, in its g.rate order
R72 = [0x60CA, 0x3065, 0x14A6]  # REG_72: bauds x 10.32444
ASTRID = 4                      # cfg byte 0: the dialect (key 6) x 4 + the rate (key 5)
TITLES = [d + r for d in ("DP", "AS") for r in ("2400", "1200", " 512", "    ")]   # by cfg byte 0
TITLES[3] = " KEYS "            # MENU: the help's, in an unused slot
BAUD = int(os.environ.get("BAUD", "2400"))
USB = os.environ.get("USB") == "1"   # the USB debug build (USB_DUMP)
MODE = ASTRID | BAUDS.index(BAUD)   # the app's mode: this rate, function 0's text rule
RATE = R72[BAUDS.index(BAUD)]
CYC_START = (-48_000_000 * 10) & 0xFFFFFFFF
REG43 = 0x3028                  # REG_43 as RADIO_SetupRegisters leaves it (FM wide)
KEY_2, KEY_3, KEY_5, KEY_6, KEY_7, KEY_MENU, KEY_UP, KEY_DOWN, KEY_EXIT, KEY_INVALID = 2, 3, 5, 6, 7, 10, 11, 12, 13, 19
CW_COMPACT = 14
FRAME_BATCHES = 30
ROW1, ROW2 = 43, 49             # the counter rows (key 3)
HINT = "MENU: keys"             # no page yet, line 2
LOG_BYTES = 2 * 4092            # two log sectors
THIS_BOOT = 0x100
QUIET_S = 1.2
HISTORY = 10                    # pages the app keeps in RAM: a frame's newest, until a flush


def cfg(wide=0xFF, cw=CW_COMPACT, spk=0, tones=1, mode=None):
    """The app's 6 config bytes: the mode (keys 6 and 5, MODE by default),
    unused, key 7, the view, speaker, key 4."""
    return [MODE if mode is None else mode, 0xFF, wide, cw, spk, tones]


def api_offsets():
    """app_api_t field offsets: after the 4-byte prefix every field is a pointer."""
    src = open(os.path.join(APP, "..", "app_api.h")).read()
    body = src[src.index("typedef struct app_api {"):src.index("} app_api_t;")]
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    names = []
    for stmt in body.split(";")[:-1]:
        stmt = " ".join(stmt.split()).split("{")[-1]
        m = re.search(r"\(\s*\*\s*(\w+)\s*\)\s*\(", stmt) or re.search(r"(\w+)\s*$", stmt)
        names.append(m.group(1))
    assert names[:4] == ["abi_major", "api_level", "api_size", "fb"]
    off = {n: 4 + 4 * i for i, n in enumerate(names[3:])}
    assert (off["append_i32"], off["serial_read"], off["gps_position"], off["leaf_load"],
            off["rec_log"], off["flash_ctl"] + 4) == (328, 368, 404, 408, 416, API_SIZE)
    return off


class Log:
    """The flash part of the record log: records newest first, each the bytes
    kept and whether it came in this boot."""
    def __init__(self):
        self.recs = []

    def relaunch(self):
        self.recs = [(b, False) for b, _ in self.recs]


class Radio:
    def __init__(self, line, cfg=None, keys=(), skew=0.0, miss=0.0, seed=1, log=None):
        self.us, self.keys, self.bad, self.screens, self.screen = 0, list(keys), [], [], {}
        self.cfg = list(cfg if cfg is not None else globals()["cfg"]())
        self.skew, self.mark = skew, ()
        self.log = log if log is not None else Log()
        self.log_size = self.log_len_at = 0
        self.log_queue = None
        self.flushed = 0
        self.host, self.usb = True, bytearray()   # a PC on the USB-C port: every case pays the dump
        self.modem = Modem(line, RATE, miss, seed)
        self.modem.reg.update({0x2B: 0, 0x73: 0x4692, 0x43: REG43})
        code = open(os.path.join(APP, "pocsagbk.bin"), "rb").read()
        self.assets = open(os.path.join(APP, "pocsagbk_assets.bin"), "rb").read()
        mu = self.mu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        mu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M0)
        mu.mem_map(RAM, RAM_SZ)
        mu.mem_map(TRAP, 0x1000)
        mu.mem_write(VMA, code)
        mu.mem_write(TRAP, b"\x70\x47\x00\xbf" * 0x400)          # bx lr; nop
        api = bytearray(API_SIZE)
        api[0], api[1] = 1, API_LEVEL
        struct.pack_into("<H", api, 2, API_SIZE)
        self.stub = {}
        for i, (name, off) in enumerate(api_offsets().items()):
            addr = {"fb": FB, "status_line": STATUS}.get(name, TRAP + 4 * i)
            struct.pack_into("<I", api, off, addr | (addr >= TRAP))
            self.stub[addr] = name
        mu.mem_write(API, bytes(api))
        mu.hook_add(UC_HOOK_CODE, self.call, begin=TRAP, end=TRAP + 0xFFF)
        mu.hook_add(UC_HOOK_MEM_WRITE, self.wrote)

    def bit_now(self):
        return self.us * BAUD // 1000000

    def mcu_us(self):
        return self.us * (1 + self.skew)

    def wrote(self, mu, access, addr, size, value, ud):
        if not (VMA <= addr < VMA + 0x1000 or RAM + RAM_SZ - 0x1000 <= addr < RAM + RAM_SZ or
                FB <= addr < FB + 7 * 128 or STATUS <= addr < STATUS + 128):
            self.bad.append("write at %08x (pc %08x)" % (addr, mu.reg_read(UC_ARM_REG_PC)))

    def cstr(self, a):
        n = min(160, RAM + RAM_SZ - a) if RAM <= a < RAM + RAM_SZ else 160
        b = bytes(self.mu.mem_read(a, n))
        return b[:b.index(0)].decode("latin1")

    # ---- the record log ----
    def queue(self):
        if not self.log_queue:
            return []
        rec, cnt = self.log_queue
        n = self.mu.mem_read(cnt, 1)[0]
        return [struct.unpack("<I", bytes(self.mu.mem_read(rec + 4 * i, 4)))[0] for i in range(n)]

    def kept(self, ptr):
        """A record as the log keeps it: up to its length byte and the
        characters, rounded up to 4."""
        b = bytes(self.mu.mem_read(ptr, self.log_size))
        if self.log_len_at:
            at = self.log_len_at - 1
            n = min(self.log_size, (at + 1 + b[at] + 3) & ~3)
            b = b[:n]
        return b

    def rec_log(self, op, arg, rec):
        mu = self.mu
        if op == 0:                                   # APP_LOG_OPEN
            self.log_size, self.log_len_at = arg & 0xFFFF, arg >> 16
            self.log_queue = struct.unpack("<II", bytes(mu.mem_read(rec, 8))) if rec else None
            return len(self.log.recs)
        q = self.queue()
        if op == 1:                                   # COUNT
            return len(q) + len(self.log.recs)
        if op == 2:                                   # READ
            if arg < len(q):
                mu.mem_write(rec, bytes(mu.mem_read(q[arg], self.log_size)))
                return self.log_size + THIS_BOOT
            if arg - len(q) < len(self.log.recs):
                b, boot = self.log.recs[arg - len(q)]
                mu.mem_write(rec, b + bytes(self.log_size - len(b)))
                return len(b) + (THIS_BOOT if boot else 0)
            mu.mem_write(rec, bytes(self.log_size))
            return -2
        if op == 3:                                   # FLUSH
            if q:
                m = self.modem
                on = m.reg.get(0x58, 0) & 1
                # QUIET_S is counted on the MCU clock (ticks_ms, 10 ms steps):
                # with the MCU 1 % fast it is 1 % short in the modem's time
                if on and ((m.synced and not m.done) or
                           (self.bit_now() - m.armed_at) / BAUD < QUIET_S / (1 + self.skew) - 0.02):
                    self.bad.append("FLUSH %.2f s after the modem was set up" %
                                    ((self.bit_now() - m.armed_at) / BAUD))
                for ptr in reversed(q):               # the oldest first
                    self.log.recs.insert(0, (self.kept(ptr), True))
                while sum((len(b) + 3 & ~3) + 8 for b, _ in self.log.recs) > LOG_BYTES:
                    self.log.recs.pop()
                mu.mem_write(self.log_queue[1], b"\0")
                self.flushed += len(q)
            return len(self.log.recs)
        if op == 4:                                   # CLEAR
            if self.log_queue:
                mu.mem_write(self.log_queue[1], b"\0")
            self.log.recs = []
            return 0
        return -2

    def call(self, mu, addr, size, ud):
        if addr == EXIT:
            mu.emu_stop()
            return
        name = self.stub.get(addr)
        if name is None:
            return
        r = [mu.reg_read(x) for x in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)]
        ret = None
        self.us += 5
        if name == "bk_read":
            ret = self.modem.read(r[0] & 0xFF, self.bit_now())
            if (r[0] & 0xFF) == 0x0C and not ret:
                self.us += 100                       # idle polling: let time pass
        elif name == "bk_write":
            self.modem.write(r[0] & 0xFF, r[1] & 0xFFFF, self.bit_now())
        elif name == "ticks_ms":
            ret = int(self.mcu_us()) // 10000 * 10
        elif name == "cycles_48mhz":
            ret = (CYC_START + int(self.mcu_us() * 48)) & 0xFFFFFFFF
        elif name == "get_key":
            self.us += 50
            ret = next((k for t, k in self.keys if t <= self.us // 1000 < t + 100), KEY_INVALID)
            if ret == KEY_2 and not self.mark:
                self.mark = (self.modem.lost, self.modem.stale)   # the model's counts before key 2
        elif name == "nav_dir":                       # a UV-K5: UP +1, DOWN -1
            ret = {KEY_UP: 1, KEY_DOWN: -1}.get(r[0] & 0xFF, 0)
        elif name == "rec_log":
            ret = self.rec_log(r[0] & 0xFF, r[1], r[2])
        elif name in ("append_i32", "append_u32"):
            v = r[1] - (1 << 32) if name == "append_i32" and r[1] >> 31 else r[1]
            t = str(v).encode()
            mu.mem_write(r[0], t)
            ret = r[0] + len(t)
        elif name == "asset_read":
            data = self.assets[r[0]:r[0] + r[2]]
            mu.mem_write(r[1], data)
            ret = len(data)
        elif name.startswith("serial_") and not USB:
            self.bad.append("%s in the normal build" % name)
        elif name == "serial_ctl":
            ret = 0x03 if self.host else 0x01          # APP_SERIAL_OK | APP_SERIAL_HOST
        elif name == "serial_write":
            if self.host:
                self.usb += bytes(mu.mem_read(r[1], r[2]))
            self.us += 1000 + 10 * r[2]                # a USB full-speed transfer, generously
            ret = int(self.host)
        elif name == "cfg_load":
            mu.mem_write(r[0], bytes(self.cfg[:r[1]]))
        elif name == "cfg_save":
            self.cfg = list(mu.mem_read(r[0], r[1]))
        elif name == "rx_freq":
            ret = 16962500
        elif name == "rssi_dbm":
            ret = -85
        elif name == "delay_ms":
            self.us += r[0] * 1000
        elif name in ("print_bold", "print_normal", "print_tiny", "print_inverse"):
            s = self.cstr(r[0])
            if any(not 32 <= ord(c) <= 126 for c in s):
                self.bad.append("%s(%r)" % (name, s))
            if name == "print_tiny" and len(s) > 32:
                self.bad.append("print_tiny(%r): over 32 characters" % s)
            key = {"print_bold": ("bold", r[3]), "print_normal": ("normal", r[3]),
                   "print_tiny": ("tiny", 99 if r[3] else r[2]), "print_inverse": ("inverse", r[2])}[name]
            self.screen[key] = s
        elif name == "display_clear":
            self.screen = {}
        elif name == "blit_full":
            self.us += 11000
            self.screens.append((self.us // 1000, dict(self.screen)))
        elif name in ("status_clear", "draw_battery", "blit_status", "backlight_on", "backlight_update",
                      "battery_sample", "audio_path", "set_af", "radio_ctl", "led"):
            pass
        else:
            raise RuntimeError("unexpected service " + name)
        if ret is not None:
            mu.reg_write(UC_ARM_REG_R0, ret & 0xFFFFFFFF)

    def run(self, ms):
        self.keys.append((ms, KEY_EXIT))
        mu = self.mu
        mu.reg_write(UC_ARM_REG_SP, RAM + RAM_SZ - 16)
        mu.reg_write(UC_ARM_REG_LR, EXIT | 1)
        mu.reg_write(UC_ARM_REG_R0, API)
        try:
            mu.emu_start(VMA | 1, EXIT, count=4_000_000_000)
        except UcError as e:
            raise RuntimeError("fault %s at pc %08x" % (e, mu.reg_read(UC_ARM_REG_PC)))

    def last(self):
        return self.screens[-1][1] if self.screens else {}

    def shown(self, t_ms):
        sc = {}
        for t, s in self.screens:
            if t <= t_ms:
                sc = s
        return sc

    def counters(self):
        """The two counter rows of the last screen -> {name: value}."""
        sc = self.last()
        row = sc.get(("tiny", ROW1), "") + " " + sc.get(("tiny", ROW2), "")
        return {k: int(v) for k, v in re.findall(r"\b(S|ok|fx|bad|st|sl|tr|ck)([+-]?\d+)", row)}


def help_of(sc):
    """The help's 5 key rows (lines 0-4) as {key: value}, or None when the
    screen is not the help."""
    if sc.get(("inverse", 0)) != TITLES[3]:
        return None
    rows = [sc.get(("normal", r), "") for r in range(5)]
    return {r[0]: r[2:].split()[-1] for r in rows if len(r) == 18}


def page_of(sc):
    """(ric, text) of the page on a compact-view screen, or None."""
    if ("bold", 0) not in sc:
        return None
    rows = "".join(sc.get(("tiny", 8 + 6 * r), "") for r in range(4))
    if sc.get(("normal", 2)) in ("Tone Only", "Text Lost"):
        rows = ""
    return int(sc[("bold", 0)]), rows


# ---- the cases ----

def words_of(bits):
    """The codewords of a transmission (pocsag.bits), sync words included."""
    b = bits[pocsag.PREAMBLE_BITS:]
    return [int("".join(map(str, b[i:i + 32])), 2) for i in range(0, len(b) - 31, 32)]


def stale(cws, k):
    """The app's rule: all-0 / all-1, or the codeword 4 back again, idle aside."""
    cw = cws[k]
    return cw in (0, 0xFFFFFFFF) or (k >= 4 and cw == cws[k - 4] and bin(cw ^ pocsag.IDLE).count("1") > 2)


def expect(bits, inverted=False):
    """What the counters must show for one transmission, and the pages: the
    first frame's batches (30 at most) counted, the rest of a longer one lost.
    Stale words close a page as an idle word does."""
    w = words_of(bits)
    if inverted:
        w = [x ^ 0xFFFFFFFF for x in w]
    nb = len(w) // 17
    e = dict(S=1, ok=0, fx=0, bad=0, st=0, sl=0, tr=int(nb > FRAME_BATCHES))
    d = pocsag.Decoder()
    for b in range(min(nb, FRAME_BATCHES)):
        cws = w[17 * b + 1:17 * b + 17]
        for k, cw in enumerate(cws):
            c = pocsag.correct(cw)
            if stale(cws, k):
                e["st"] += 1
                c = None
            elif c is None:
                e["bad"] += 1
            elif c == cw:
                e["ok"] += 1
            else:
                e["fx"] += 1
            d.feed(k, c)
    d.close()
    return e, [(ric, text[:80]) for ric, func, text in d.pages]


def long_bits(nb, seed=3):
    """nb batches of pages to random addresses, alpha text."""
    rng = random.Random(seed)
    pages = []
    while len(pocsag.batches(pages)) < 17 * nb:
        txt = "".join(rng.choice("ABCDEFGHIJKLMNOPQRSTUVWXYZ 0123456789") for _ in range(rng.randint(5, 60)))
        pages.append((rng.randint(8, 2097151), 3, txt))
    pages.pop()
    words = pocsag.batches(pages)
    while len(words) < 17 * nb:                         # pad with idle batches
        words += [pocsag.SYNC] + [pocsag.IDLE] * 16
    return bits_of(words)


def bits_of(words):
    out = [(i + 1) & 1 for i in range(pocsag.PREAMBLE_BITS)]
    for cw in words:
        out += [(cw >> i) & 1 for i in range(31, -1, -1)]
    return out


def filled(pages, filler):
    """pages with every idle codeword replaced by filler(i), i its rank."""
    words, i = [], 0
    for cw in pocsag.batches(pages):
        if cw == pocsag.IDLE:
            cw, i = filler(i), i + 1
        words.append(cw)
    return bits_of(words)


FILL_CW = pocsag.codeword((1 << 20) | 0x5A5A5)  # a message codeword, as a filler


def cases():
    """name -> (bits, inverted, pages the app must show or None: as decoded)."""
    out = {}
    for name, pages in pocsag.TEST_PAGES.items():
        out[name] = (pocsag.bits(pages), False, None)
    p = [(332450, 0, "CAVSAV sur VTUB"), (337265, 0, "CODB sur VTUB"), (338909, 0, "EQID sur VTUB")]
    out["func0alpha"] = (pocsag.bits(p, func0_alpha=True), False, [(r, t) for r, f, t in p])
    # function 0 text with digits and punctuation, and a short one
    p = [(2000000, 0, "JOB: 12345678901 UNIT 7, P000 - TEST TEST, N1 0"), (900000, 0, "ABC12")]
    out["func0digits"] = (pocsag.bits(p, func0_alpha=True), False, [(r, t) for r, f, t in p])
    out["func0numeric"] = (pocsag.bits([(340000, 0, "46*7(4-(601)8 *(0**2U")]), False, None)
    b = pocsag.bits(pocsag.TEST_PAGES["alpha"])
    out["inverted"] = ([1 - x for x in b], True, None)  # the other discriminator polarity
    e = list(b)                                         # one wrong bit in every other codeword
    for k in range(pocsag.PREAMBLE_BITS + 32 + 7, len(e), 64):
        e[k] ^= 1
    out["biterr"] = (e, False, [(r, t) for r, f, t in pocsag.TEST_PAGES["alpha"]])
    b = pocsag.bits(pocsag.TEST_PAGES["long"])          # three wrong bits in one codeword
    e = list(b)
    k = [i for i, cw in enumerate(pocsag.batches(pocsag.TEST_PAGES["long"]))
         if cw != pocsag.SYNC and cw != pocsag.IDLE and cw >> 31][2]
    for d in (3, 11, 20):
        e[pocsag.PREAMBLE_BITS + 32 * k + d] ^= 1
    r, f, t = pocsag.TEST_PAGES["long"][0]
    out["gap"] = (e, False, [(r, t[:5] + "????" + t[9:])])
    # networks that fill with something else than the idle codeword
    out["zerofill"] = (filled(pocsag.TEST_PAGES["two"], lambda i: 0), False, None)
    out["onesfill"] = (filled(pocsag.TEST_PAGES["two"], lambda i: 0xFFFFFFFF), False, None)
    # a repeating valid message codeword: the ones of a batch after the first
    # four are stale (closing the page); the first ones are text of the page
    # before them, as any message codeword (README, Limits)
    out["repfill"] = (filled(pocsag.TEST_PAGES["two"], lambda i: FILL_CW), False, None)
    out["10batches"] = (long_bits(10), False, None)
    out["40batches"] = (long_bits(40), False, None)     # past the frame: truncated
    return out


def noise_lead(line, ms=1000, seed=7):
    rng = random.Random(seed)
    return [rng.getrandbits(1) for _ in range(BAUD * ms // 1000)] + list(line)


WALK_MS = 400


def play(line, skew, miss, n, keys=(), conf=None, log=None, tail_ms=1500):
    """The transmission after 1 s of noise; then the n newest pages walked
    with DOWN (the newest is shown first), then key 3: the counters."""
    padded = noise_lead(line)
    end = len(padded) * 1000 // BAUD + tail_ms
    keys = list(keys) + [(end + WALK_MS * i, KEY_DOWN) for i in range(1, n)] + [(end + WALK_MS * n, KEY_3)]
    radio = Radio(padded, conf, keys, skew, miss, log=log)
    radio.run(end + WALK_MS * n + WALK_MS)
    pages = []
    for i in range(n):
        pg = page_of(radio.shown(end + WALK_MS * i + 300))
        if pg:
            pages.append(pg)
    return radio, pages[::-1]


def check(radio, got_pages, want, want_pages, skew, long_frame):
    got = radio.counters()
    errs = []
    for k in ("S", "ok", "fx", "bad", "st", "sl", "tr"):
        if got.get(k) != want[k]:
            errs.append("%s %s want %s" % (k, got.get(k), want[k]))
    if long_frame and abs(got.get("ck", 999) - skew * 10000) > 25:   # calibrated by a long frame
        errs.append("ck %s want %+d" % (got.get("ck"), skew * 10000))
    if got_pages != want_pages:
        diff = [(g_, w_) for g_, w_ in zip(got_pages, want_pages) if g_ != w_][:2]
        errs.append("pages: %d shown, %d sent; %r" % (len(got_pages), len(want_pages), diff))
    lost, stale_ = radio.modem.lost, radio.modem.stale
    if radio.mark:
        lost, stale_ = lost - radio.mark[0], stale_ - radio.mark[1]
    if lost or stale_:
        errs.append("model: %d words lost, %d stale reads" % (lost, stale_))
    errs += radio.bad[:3]
    return got, errs


def restored(radio):
    r = radio.modem.reg
    errs = ["REG_%02X %04X after exit" % (k, r.get(k, 0)) for k in (0x3F, 0x58, 0x59, 0x70) if r.get(k, 0)]
    if r.get(0x43) != REG43:
        errs.append("REG_43 %04X after exit, want %04X" % (r.get(0x43), REG43))
    return errs


def line(ok, name, info, errs):
    print("%-5s %-12s %s %s" % ("FAIL" if errs else "ok", name, info, "; ".join(errs)))
    return bool(errs)


def main():
    fails = 0
    for name, (bits, inv, pages) in cases().items():
        want, decoded = expect(bits, inv)
        if name not in ("zerofill", "onesfill", "repfill"):
            assert want["st"] == 0, "%s: the stale rule takes a test case for stale words" % name
        want_pages = (pages if pages is not None else decoded)[-HISTORY:]
        for miss in (0.0, 0.5):
            for skew in (-0.01, 0.0, 0.01):
                radio, got_pages = play(bits, skew, miss, len(want_pages))
                got, errs = check(radio, got_pages, want, want_pages, skew, len(bits) > 20000)
                errs += restored(radio)
                fails += line(not errs, name, "skew %+.0f%% miss %3.0f%%  %2d pages S%d ok%d fx%d bad%d st%d sl%d tr%d ck%+d" % (
                    skew * 100, miss * 100, len(got_pages), got.get("S", -1), got.get("ok", -1),
                    got.get("fx", -1), got.get("bad", -1), got.get("st", -1), got.get("sl", -1),
                    got.get("tr", -1), got.get("ck", 0)), errs)

    # No almost-full interrupt at all: the first transmission is read by time
    # alone on the nominal period; the modem is left on to its done, whose time
    # calibrates the period. Key 2 clears the pages and the counters (between
    # transmissions, quiet): the second must be clean.
    bits = long_bits(40)
    two = bits + [random.Random(5).getrandbits(1) for _ in range(BAUD * 3)] + bits
    want, want_pages = expect(bits)
    want_pages = want_pages[-HISTORY:]
    t2 = 1000 + (len(bits) + BAUD * 2) * 1000 // BAUD + 300   # 2 s into the 3 s between them
    for skew in (-0.01, 0.0, 0.01):
        radio, got_pages = play(two, skew, 1.0, len(want_pages), keys=[(t2, KEY_2)])
        got, errs = check(radio, got_pages, want, want_pages, skew, True)
        fails += line(not errs, "no AF", "skew %+.0f%% miss 100%%  2nd: %d pages S%d ok%d bad%d st%d sl%d tr%d ck%+d" % (
            skew * 100, len(got_pages), got.get("S", -1), got.get("ok", -1), got.get("bad", -1),
            got.get("st", -1), got.get("sl", -1), got.get("tr", -1), got.get("ck", 0)), errs)

    # Key 4 off: a tone-only page is not kept
    bits = pocsag.bits(pocsag.TEST_PAGES["tonemix"])
    radio, got_pages = play(bits, 0.0, 0.0, 1, conf=cfg(tones=0))
    want_pages = [(1045677, "After a tone-only page")]
    fails += line(0, "key 4 off", "%r" % got_pages, [] if got_pages == want_pages else ["want %r" % want_pages])

    # Normal view: the text on lines 1-5 (73 characters: 5 rows, no scroll),
    # the bottom line with level, function, rate, age; key 3: rows 1-4 and
    # the counters
    bits = pocsag.bits(pocsag.TEST_PAGES["long"])
    text = pocsag.TEST_PAGES["long"][0][2]
    radio, _ = play(bits, 0.0, 0.0, 1, conf=cfg(cw=0))
    end = len(noise_lead(bits)) * 1000 // BAUD + 1500
    sc, sc3 = radio.shown(end + 300), radio.last()
    errs = list(radio.bad[:3])
    rows = [sc.get(("normal", 1 + r)) for r in range(5)]
    if rows != [text[18 * r:18 * r + 18] for r in range(5)]:
        errs.append("text rows %r" % rows)
    bottom = sc.get(("tiny", 49), "")
    if not re.fullmatch(r"-85dBm  f3  %4d  \dm\d\d" % BAUD, bottom):
        errs.append("bottom line %r" % bottom)
    if ("normal", 5) in sc3 or sc3.get(("normal", 4)) != text[54:72] or not radio.counters():
        errs.append("key 3: %r" % sorted(sc3.items()))
    fails += line(0, "normal view", "%r" % bottom, errs)

    # The flash log: the pages are written once quiet, kept across a relaunch
    # (shown without an age), and key 2 clears them only between transmissions.
    log = Log()
    bits = pocsag.bits(pocsag.TEST_PAGES["two"])
    radio, got_pages = play(bits, 0.0, 0.0, 2, log=log)
    errs = list(radio.bad[:3])
    if radio.flushed != 2 or len(log.recs) != 2:
        errs.append("%d pages flushed, %d in the log" % (radio.flushed, len(log.recs)))
    log.relaunch()
    radio = Radio([], cfg(cw=0), [(600, KEY_DOWN)], log=log)
    radio.run(1200)
    sc1, sc2 = radio.shown(500), radio.shown(1100)
    shown = [sc.get(("bold", 0)) for sc in (sc1, sc2)]
    if shown != ["165856", "2504"]:
        errs.append("after relaunch %r" % shown)
    if not re.fullmatch(r"-85dBm  f3  %4d" % BAUD, sc1.get(("tiny", 49), "")):
        errs.append("relaunched page's line %r" % sc1.get(("tiny", 49)))
    fails += line(0, "flash log", "flushed %d, relaunch shows %r" % (radio.flushed, shown), errs)
    # key 2 inside a transmission: nothing cleared; between them: cleared
    bits = long_bits(10)
    mid = 1000 + len(bits) * 500 // BAUD
    radio, _ = play(bits, 0.0, 0.0, 1, keys=[(mid, KEY_2)], log=Log())
    n_mid = radio.counters().get("S")
    radio2 = Radio(noise_lead(bits), cfg(), [(1000 + len(bits) * 1000 // BAUD + 2000, KEY_2)], log=Log())
    radio2.run(1000 + len(bits) * 1000 // BAUD + 3000)
    sc = radio2.last()
    errs = [] if n_mid == 1 else ["key 2 inside the transmission cleared the counters (S%s)" % n_mid]
    if ("bold", 0) in sc:
        errs.append("key 2 when quiet left page %s" % sc[("bold", 0)])
    errs += radio.bad[:3] + radio2.bad[:3]
    fails += line(0, "key 2", "in a frame: S%s kept; quiet: cleared" % n_mid, errs)

    # key 7: REG_43 back to the VFO's (saved), and 7E2C again
    radio = Radio(noise_lead([], 3000), cfg(), [(500, KEY_7)])
    radio.run(1000)
    errs = [] if radio.modem.reg.get(0x43) == REG43 and radio.cfg[2] == 0 else ["cfg %r" % radio.cfg]
    w = [v for r, v in radio.modem.writes if r == 0x43]
    if w[:2] != [0x7E2C, REG43]:
        errs.append("REG_43 writes %s" % ["%04X" % v for v in w])
    errs += restored(radio) + radio.bad[:3]
    fails += line(0, "key 7", "REG_43 %s" % " ".join("%04X" % v for v in w), errs)

    def titles_of(radio):
        t = [sc.get(("inverse", 0)) for _, sc in radio.screens]
        return [x for i, x in enumerate(t) if i == 0 or x != t[i - 1]]

    # key 5: the next rate three times, back to MODE (saved), the dialect
    # kept; each a set-up at its rate (REG_72 after SEQ's 2400 entry,
    # REG_58 1.2K below 2400)
    radio = Radio(noise_lead([], 3000), cfg(), [(500 + 300 * i, KEY_5) for i in range(3)])
    radio.run(600 + 300 * 3)
    want = [ASTRID | (MODE - ASTRID + i) % 3 for i in range(4)]
    w72 = [v for r, v in radio.modem.writes if r == 0x72][1::2]
    w58 = [v for r, v in radio.modem.writes if r == 0x58 and v]
    errs = [] if radio.cfg[0] == MODE else ["cfg %r" % radio.cfg]
    if w72 != [R72[m & 3] for m in want] or w58 != [0x00C9 if m & 3 == 0 else 0x00C1 for m in want]:
        errs.append("REG_72 %s REG_58 %s" % (["%04X" % v for v in w72], ["%04X" % v for v in w58]))
    if titles_of(radio) != [TITLES[m] for m in want]:
        errs.append("titles %r" % titles_of(radio))
    errs += restored(radio) + radio.bad[:3]
    fails += line(0, "key 5", "%s" % " ".join("%s:%04X" % (TITLES[m], v) for m, v in zip(want, w72)), errs)

    # key 6 from erased flash: DAPNET 1200 by default, then ASTRID 1200 and
    # DAPNET 1200 again (saved); the rate and the modem untouched
    radio = Radio(noise_lead([], 3000), cfg(mode=0xFF), [(500, KEY_6), (800, KEY_6), (1100, KEY_6)])
    radio.run(1500)
    w72 = [v for r, v in radio.modem.writes if r == 0x72][1::2]
    errs = [] if radio.cfg[0] == ASTRID | 1 else ["cfg %r" % radio.cfg]
    if titles_of(radio) != ["DP1200", "AS1200", "DP1200", "AS1200"]:
        errs.append("titles %r" % titles_of(radio))
    if w72 != [0x3065]:
        errs.append("REG_72 %s" % ["%04X" % v for v in w72])
    errs += restored(radio) + radio.bad[:3]
    fails += line(0, "key 6", " ".join(titles_of(radio)), errs)
    # key 5 inside a transmission: refused, the page read
    bits = long_bits(10)
    want, want_pages = expect(bits)
    radio, got_pages = play(bits, 0.0, 0.0, len(want_pages[-HISTORY:]), keys=[(1000 + len(bits) * 500 // BAUD, KEY_5)])
    got, errs = check(radio, got_pages, want, want_pages[-HISTORY:], 0.0, False)
    if radio.cfg[0] != MODE:
        errs.append("rate changed inside a frame: cfg %r" % radio.cfg)
    fails += line(0, "key 5 frame", "refused, %d pages" % len(got_pages), errs)

    # DAPNET (1200): function 0 numeric, its 7-bit view never shown; the others text
    if BAUD == 1200:
        p = [(332450, 0, "CAVSAV sur VTUB"), (337265, 0, "CODB sur VTUB")] + pocsag.TEST_PAGES["alpha"]
        bits = pocsag.bits(p, func0_alpha=True)
        want, want_pages = expect(bits)
        radio, got_pages = play(bits, 0.0, 0.0, len(want_pages), conf=cfg(mode=1))
        got, errs = check(radio, got_pages, want, want_pages, 0.0, False)
        errs += restored(radio)
        fails += line(0, "DAPNET", "%r" % got_pages[:2], errs)

    # MENU: the help, the current values. From erased flash: DAPNET 1200,
    # key 4 off, wide, the normal view; until then the hint. Keys 5 and 6 in
    # it: shown and saved. EXIT closes it, the app runs on (key 6 still
    # read); MENU opens and closes it.
    keys = [(500, KEY_MENU), (900, KEY_5), (1200, KEY_6), (1500, KEY_EXIT), (1800, KEY_6),
            (2100, KEY_MENU), (2400, KEY_MENU)]
    radio = Radio(noise_lead([], 3000), cfg(mode=0xFF, wide=0xFF, cw=0xFF, tones=0xFF), keys)
    radio.run(2800)
    at = {t: radio.shown(t) for t in (400, 800, 1100, 1400, 1700, 2000, 2300, 2700)}
    hp = {t: help_of(sc) for t, sc in at.items()}
    want = {800: dict(zip("5647*", ("1200", "DAPNET", "off", "wide", "normal"))),
            1100: dict(zip("5647*", ("512", "DAPNET", "off", "wide", "normal"))),
            1400: dict(zip("5647*", ("512", "ASTRID", "off", "wide", "normal"))),
            2300: dict(zip("5647*", ("512", "DAPNET", "off", "wide", "normal")))}
    errs = ["help at %d ms: %r, want %r" % (t, hp[t], w) for t, w in want.items() if hp[t] != w]
    for t in (400, 1700, 2000, 2700):
        if hp[t] is not None or at[t].get(("normal", 2)) != HINT:
            errs.append("at %d ms: help %r, line 2 %r" % (t, hp[t], at[t].get(("normal", 2))))
    titles = [at[t].get(("inverse", 0)) for t in (1700, 2000, 2700)]
    if titles != ["AS 512", "DP 512", "DP 512"]:
        errs.append("titles %r" % titles)
    sc = at[800]
    if sc.get(("tiny", 42)) != "2 Clear  3 Counters  UP/DN Pages" or sc.get(("normal", 6)) != "EXIT/MENU Back":
        errs.append("help's last rows %r %r" % (sc.get(("tiny", 42)), sc.get(("normal", 6))))
    if radio.cfg[0] != 2:
        errs.append("cfg %r" % radio.cfg)
    errs += restored(radio) + radio.bad[:3]
    fails += line(0, "MENU", "%s / %s" % (" ".join(sorted(hp[800].values())) if hp[800] else None,
                                          " ".join(sorted(hp[2300].values())) if hp[2300] else None), errs)
    # the tests' settings: this rate, ASTRID, key 4 on, wide, compact; EXIT
    # closes the help, the second quits
    radio = Radio(noise_lead([], 2000), cfg(), [(500, KEY_MENU), (800, KEY_EXIT)])
    radio.run(1100)
    got = help_of(radio.shown(700))
    want = dict(zip("5647*", (str(BAUD), "ASTRID", "on", "wide", "compact")))
    errs = ([] if got == want else ["help %r, want %r" % (got, want)]) + radio.bad[:3]
    if help_of(radio.last()) is not None:
        errs.append("EXIT left the help")
    fails += line(0, "MENU MODE", "%r" % got, errs)

    # USB: the raw batches decode (test/usb_dump.py) to the pages shown;
    # without a host nothing is written. The normal build has no serial call
    # at all (radio.bad in every case)
    if not USB:
        print("skip  usb          the normal build (USB=1 for the USB build)")
    else:
        import usb_dump
        bits = pocsag.bits(pocsag.TEST_PAGES["two"] + pocsag.TEST_PAGES["numeric"])
        want, want_pages = expect(bits)
        radio, got_pages = play(bits, 0.0, 0.0, len(want_pages))
        got, errs = check(radio, got_pages, want, want_pages, 0.0, False)
        pg = usb_dump.Pager(quiet=True)
        for hdr, w, raw in usb_dump.frames(iter([bytes(radio.usb), None]).__next__):
            pg.batch(hdr, w)
        pg.close()
        usb = [(r, a if f else n) for r, f, a, n in pg.pages]
        if usb != [(r, t) for r, t in got_pages]:
            errs.append("usb %r, shown %r" % (usb, got_pages))
        radio2 = Radio(noise_lead(bits), cfg())
        radio2.host = False
        radio2.run(1000 + len(bits) * 1000 // BAUD + 1500)
        if radio2.usb:
            errs.append("%d bytes written without a host" % len(radio2.usb))
        fails += line(0, "usb", "%d B, %d pages" % (len(radio.usb), len(usb)), errs)

    # noise only: no sync, no codeword, no page, no write outside the app
    for skew in (-0.01, 0.01):
        radio = Radio([], cfg(), [(19000, KEY_3)], skew)
        radio.run(20000)
        got = radio.counters()
        errs = [k for k in ("S", "ok", "fx", "bad", "st", "sl", "tr") if got.get(k) != 0] + radio.bad[:3]
        if any(("bold", 0) in sc for _, sc in radio.screens):
            errs.append("a page")
        fails += line(0, "20 s noise", "skew %+.0f%%  %s / %s" % (
            skew * 100, radio.last().get(("tiny", ROW1)), radio.last().get(("tiny", ROW2))), errs)
    print("\n%d failure(s)" % fails)
    return fails


if __name__ == "__main__":
    sys.exit(1 if main() else 0)
