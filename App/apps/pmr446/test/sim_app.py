#!/usr/bin/env python3
# Copyright 2026 Johan Denoyer (F4WAT) - https://github.com/jdenoy
"""PMR446 run in the screenshot emulator (app_screenshot.py: the built app ELF on
the built Fusion firmware ELF) against a model of the radio chip: scan, code
decoding, tone squelch, PTT, TX lock, emergency key. The model follows the
firmware's reading of the chip, so it checks the app's logic, not the radio.

  venv/bin/python test/sim_app.py [PNG folder]     (needs unicorn, pyelftools)
"""
import os, struct, sys
from concurrent.futures import ProcessPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
sys.path.insert(0, os.path.dirname(APP))
import app_screenshot as S
from unicorn.arm_const import UC_ARM_REG_R0, UC_ARM_REG_LR, UC_ARM_REG_SP

CH1, STEP, VFO = 44600625, 1250, 43450000
PTT, SIDE1, SIDE2, STAR, MENU, F, EXIT = 16, 18, 17, 14, 10, 15, 13
def ch(n): return CH1 + (n - 1) * STEP
def dcs_word(code):
    c = w = code + 0x800
    for _ in range(12):
        w <<= 1
        if w & 0x1000: w ^= 0x8EA
    return c | (w & 0xFFE) << 11
def ct(hz): return ("ct", round(hz * 10))
def dcs(octal): return ("dcs", dcs_word(int(octal, 8)))


class Radio(S.Emu):
    """signals: (start ms, end ms, frequency, subtone or None)"""
    def __init__(self, sc):
        super().__init__(APP, S.FIRMWARE, sc)
        self.log, self.flags, self.told = [], 0, None
        self.carrier = self.speaker = False
        self.word = {}
        self.f = VFO
        self.mode = "rx"
        self.measured_from = 0

    def signal(self):
        if self.mode != "rx": return None
        return next((s for s in self.sc.get("signals", []) if s[0] <= self.T < s[1] and s[2] == self.f), None)

    def subtone(self):
        """What the subtone registers are set to."""
        cfg = self.bk.get(0x51, 0)
        if cfg == 0x9040: return ("ct", self.bk.get(0x07, 0) / 2.06488)
        if cfg == 0xA033: return ("dcs", self.word.get(0, 0) | self.word.get(1, 0) << 12)
        return None

    def matches(self, sig):
        a, b = self.subtone(), sig and sig[3]
        return bool(a and b and a[0] == b[0] and abs(a[1] - b[1]) < (8 if a[0] == "ct" else 1))

    def on_air(self, why):
        if self.carrier and self.bk.get(0x36, 0) and self.bk.get(0x30, 0):
            self.log.append((why, self.T, self.f, self.subtone()))

    def on_stub(self, u, addr, size, data):
        name = self.stubs.get(addr)
        r0, r1 = self.r(0), self.r(1)
        if name == "bk_write":
            self.tick(0.08)
            self.bk[r0] = r1
            if r0 == 0x08: self.word[r1 >> 15] = r1 & 0xFFF
            if r0 == 0x02: self.pending, self.flags = self.flags, 0
            if r0 == 0x30: self.f = (self.bk.get(0x39, 0) << 16 | self.bk.get(0x38, 0)) if r1 else 0
            self.on_air("reg")
        elif name == "bk_read":
            self.tick(0.08)
            sig, v = self.signal(), self.bk.get(r0, 0)
            old = self.T - self.measured_from > 180 and self.bk.get(0x51) == 0x300
            sub = sig[3] if sig and old and self.T - sig[0] > 180 else None
            if r0 == 0x0C:
                now = self.matches(sig)
                if now != self.told:
                    self.told = now
                    dc = self.bk.get(0x51) == 0xA033
                    self.flags |= (1 << 8 if now else 1 << 9) if dc else (1 << 6 if now else 1 << 7)
                v = (2 if sig else 0) | (1 if self.flags & self.bk.get(0x3F, 0) else 0) | (1 << 14 if now else 0)
            elif r0 == 0x02: v = self.pending
            elif r0 == 0x68: v = round(sub[1] / 0.4843) if sub and sub[0] == "ct" else 0x8000
            elif r0 == 0x69: v = sub[1] >> 12 if sub and sub[0] == "dcs" else 0x8000
            elif r0 == 0x6A: v = sub[1] & 0xFFF if sub and sub[0] == "dcs" else 0x8000
            self.ret(v)
        elif name == "tones_off_rx":
            self.mode, self.told, self.measured_from = "rx", None, self.T
            self.f = self.bk.get(0x39, 0) << 16 | self.bk.get(0x38, 0)
            self.bk[0x30] = 0xBFF1
        elif name == "beam_prepare": self.f = VFO
        elif name == "rssi_dbm": self.ret(self.sc.get("strong", -70) if self.signal() else self.sc.get("noise", -118))
        elif name == "audio_path":
            self.speaker = bool(r0)
            self.log.append(("speaker", self.T, self.f, self.speaker))
        elif name == "tx_power": self.power = r0; self.log.append(("power", self.T, self.f, r0)); self.ret(1)
        elif name == "tx_state": self.ret(self.sc.get("tx_state", 0))
        elif name == "tx_prepare":
            self.mode, self.f = "tx", VFO
            self.bk[0x36], self.bk[0x30] = 0x5A3F, 0xC1FE
            self.log.append(("prepare", self.T, self.f, None))
        elif name == "tx_set_params": raise AssertionError("tx_set_params keys 434.5 MHz")
        elif name == "tx_carrier": self.carrier = bool(r0); self.on_air("carrier")
        elif name == "tx_end":
            self.log.append(("end", self.T, self.f, None))
            self.carrier, self.mode, self.f = False, "rx", VFO
            self.bk[0x36] = 0
        elif name == "sys_storage_read":
            u.mem_write(r1, bytes([self.sc.get("lock", 0)]) * self.r(2))
        elif name == "cfg_save": self.saved = bytes(u.mem_read(r0, r1))
        else: super().on_stub(u, addr, size, data)


def cfg(n=1, rx=0, tx=0, power=4):
    return bytes([0xA7, n - 1, power, 0]) + bytes([rx] * 16) + bytes([tx] * 16)

def run(keys=(), end=2000, shots=(), **sc):
    sc.update(keys=[(t, k, d) for t, k, d in keys], shots=list(shots) + [("end", end)])
    e = Radio(sc)
    e.run()
    assert e.T >= end or e.returned, f"stopped at {e.T:.0f} ms"
    air = [l for l in e.log if l[0] in ("reg", "carrier")]
    assert all((l[2] - CH1) % STEP == 0 and 0 <= (l[2] - CH1) // STEP < 16 for l in air), air[:3]
    e.air = air
    e.heard = [(round(t), f) for w, t, f, on in e.log if w == "speaker" and on]
    return e

def shot(e, out):
    if out:
        for label, _, rows in e.taken:
            if label != "end": S.png(rows, os.path.join(out, f"pmr446-{label}.png"))

def t_listen(out):
    e = run(signals=[(500, 1800, ch(1), ct(85.4))], cfg=cfg(), shots=[("decoded", 1500)])
    assert e.heard and 500 <= e.heard[0][0] < 700, e.heard
    shot(e, out)

def t_adopt(out):
    e = run([(1500, F, 100)], signals=[(300, 1800, ch(1), ct(85.4))], cfg=cfg())
    assert e.saved[4] == e.saved[20] == 7, e.saved
    e = run([(1500, F, 100)], signals=[(300, 1800, ch(1), dcs("023"))], cfg=cfg())
    assert e.saved[4] == e.saved[20] == 39, e.saved
    e = run([(1500, F, 100)], signals=[(300, 1800, ch(1), ct(85.4))], cfg=cfg(rx=7))
    assert e.saved[4] == e.saved[20] == 7, e.saved      # RX code already right: copied to TX
    e = run([(1500, F, 100), (2000, PTT, 300)], end=2600, signals=[(300, 1800, ch(1), ct(85.4))], cfg=cfg())
    assert e.air and e.air[0][2] == ch(1), e.air[:1]
    e = run([(500, F, 100)], end=1000, cfg=cfg(tx=9))
    assert e.saved[20] == 9 and e.saved[4] == 0, e.saved   # nothing to copy: TX kept

def t_tone_squelch(out):
    for code, sub, bad in ((7, ct(85.4), ct(88.5)), (39, dcs("023"), dcs("754"))):
        e = run(signals=[(300, 1500, ch(1), sub)], cfg=cfg(rx=code))
        assert e.heard and e.heard[0][0] < 600, (code, e.heard)
        e = run(signals=[(300, 2500, ch(1), bad)], end=2600, cfg=cfg(rx=code), shots=[("wrong-code", 2400)])
        assert not e.heard, (code, e.heard)
    shot(e, out)

def t_scan(out):
    e = run([(200, STAR, 100), (3000, SIDE1, 100)], end=9000, cfg=cfg(), shots=[("scan", 3600)],
            signals=[(0, 4000, ch(9), dcs("023")), (5000, 9000, ch(12), None)])
    fs = [f for _, f in e.heard]
    assert fs[0] == ch(9) and ch(12) in fs, e.heard
    shot(e, out)

def t_scan_position(out):
    up = 12                                # nav_dir: DOWN is +1 with SetNav at 0
    e = run([(300, up, 100)], end=4000, cfg=cfg(n=16), signals=[(0, 4000, ch(4), None)])
    assert e.heard and e.heard[-1][1] == ch(4), e.heard
    e = run([(300, up, 100), (1000, up, 100)], end=4000, cfg=cfg(n=16), signals=[(0, 4000, ch(12), None)])
    assert not e.heard and e.saved[1] == 0, (e.heard, e.saved[1])       # past SCAN: channel 1
    e = run([(300, 11, 100), (1000, 11, 100)], end=2000, cfg=cfg(n=1))
    assert e.saved[1] == 15, e.saved[1]                                 # and back: 16

def t_konami(out):
    code = [2, 2, 8, 8, 4, 6, 4, 6, SIDE1]
    keys = lambda ks, t0=300: [(t0 + 150 * i, k, 80) for i, k in enumerate(ks)]
    power = lambda e: [l[3] for l in e.log if l[0] == "power"]
    sel = [MENU] * 3                                 # the power field
    e = run(keys(sel + code) + [(2300, PTT, 300)], end=2900, cfg=cfg(n=5), shots=[("konami", 2250)])
    assert power(e) == [7] and {a[2] for a in e.air} == {ch(5)}, (power(e), e.air[:1])
    shot(e, out)
    saved = e.saved
    e = run([(300, PTT, 300)], end=900, cfg=saved)   # next launch: capped again
    assert power(e) == [4], power(e)
    e = run(keys(sel + code[:-1]) + [(2300, PTT, 300)], end=2900, cfg=cfg(n=5))
    assert max(power(e)) <= 4, power(e)              # one key short
    e = run(keys(sel + code + [11, 12, 11]) + [(2700, PTT, 300)], end=3300, cfg=cfg(n=5), lock=3)
    assert not e.air                                 # the TX lock still applies

def t_columns(out):
    e = run([(700, 12, 100)], end=2000, cfg=cfg(), noise=-82, shots=[("noise", 1900)],
            signals=[(1200, 2000, ch(2), None)], strong=-50)
    rows = next(r for label, _, r in e.taken if label == "noise")
    tall = lambda c: sum(any(rows[y][c * 8 + 1 + x] for x in range(6)) for y in range(48, 62))
    assert (tall(0), tall(2)) == (1, 1) and tall(1) == 9, [tall(c) for c in range(16)]
    assert sum(rows[61][17:23]) == 1 and sum(rows[61][1:7]) == 6        # dot, line
    shot(e, out)

def t_scan_skips_other_code(out):
    e = run([(200, STAR, 100)], end=8000, cfg=cfg(rx=7),
            signals=[(0, 8000, ch(3), ct(100.0)), (0, 8000, ch(6), ct(85.4))])
    assert e.heard and {f for _, f in e.heard} == {ch(6)}, e.heard

def t_ptt(out):
    for code, want in ((0, None), (7, ("ct", 854)), (39, dcs("023")), (122, ("dcs", dcs_word(0o23) ^ 0x7FFFFF))):
        e = run([(500, PTT, 1000)], cfg=cfg(n=5, tx=code))
        assert e.air and {a[2] for a in e.air} == {ch(5)}, e.air
        got = e.air[-1][3]
        assert (got is None) if want is None else got[0] == want[0] and abs(got[1] - want[1]) < 1, (code, got)
        end = next(l[1] for l in e.log if l[0] == "end")
        assert 1500 <= end < 1600 and e.power == 4, (end, e.power)

def t_timeout(out):
    e = run([(500, PTT, 400000)], end=182000, cfg=cfg())
    end = [l[1] for l in e.log if l[0] == "end"]
    assert len(end) == 1 and 180400 < end[0] < 180800, end

def t_sos(out):
    e = run([(500, SIDE2, 100), (1000, PTT, 500), (2000, SIDE2, 100), (2500, PTT, 300)], end=3200,
            cfg=cfg(n=3, rx=9, tx=9, power=1), shots=[("sos", 900), ("sos-tx", 1300)])
    assert [l[3] for l in e.log if l[0] == "power"] == [7, 1], e.log      # full power, then the channel's
    assert e.air[0][2] == ch(7) and abs(e.air[0][3][1] - 854) < 1, e.air[0]
    assert e.air[-1][2] == ch(3) and e.power == 1 and not hasattr(e, "saved") or e.saved[1] == 2, e.air[-1]
    shot(e, out)

def t_lock(out):
    """The app's lock list against TX_freq_check of the firmware."""
    for lock in range(12):
        e = Radio(dict(shots=[("end", 1)], cfg=cfg()))
        u, fw = e.u, e.fw
        u.mem_write(fw["gSetting_F_LOCK"], bytes([lock if lock < 11 else 0]))
        ok = []
        for n in (1, 7, 8, 16):
            u.reg_write(UC_ARM_REG_SP, fw["_estack"]); u.reg_write(UC_ARM_REG_R0, ch(n))
            u.reg_write(UC_ARM_REG_LR, S.MAGIC | 1)
            u.emu_start(fw["TX_freq_check"] | 1, S.MAGIC, timeout=5_000_000)
            ok.append(u.reg_read(UC_ARM_REG_R0) == 0)
        assert len(set(ok)) == 1, (lock, ok)
        # locked to PMR 446, tx_state refuses the temporary VFO's 434.5 MHz
        e = run([(500, PTT, 300)], end=1000, cfg=cfg(), lock=lock, tx_state=1 if lock == 7 else 0)
        assert bool(e.air) == ok[0], (lock, ok[0], len(e.air))
    assert not run([(500, PTT, 300)], end=1000, cfg=cfg(), tx_state=2).air      # battery

TESTS = [v for k, v in sorted(globals().items()) if k.startswith("t_")]
def one(a):
    try: a[0](a[1]); return None
    except Exception as x: return f"{type(x).__name__}: {x}"

if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else None
    if out: os.makedirs(out, exist_ok=True)
    with ProcessPoolExecutor(4) as pool:
        res = list(pool.map(one, [(t, out) for t in TESTS]))
    for t, r in zip(TESTS, res): print("FAIL" if r else "ok  ", t.__name__[2:], r or "")
    sys.exit(any(res))
