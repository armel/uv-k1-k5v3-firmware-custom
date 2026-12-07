#!/usr/bin/env python3
# Host test of the KISS TNC: kisstnc_app.c is built for the computer
# (host_tnc.c mocks the API, host_hw.h the MCU registers) and checked in both
# directions with APRS RX's channel model (aprsrx/test/model_rx.py):
#
#   RX    synthetic APRS audio (sine AFSK, radio audio path, noise) -> the C
#         demodulator -> KISS to the host: every frame the Python reference
#         decoder finds, FCS stripped, exactly once; the bad-FCS frame never.
#   TX    KISS data frames from the host -> the C modulator: the bit stream is
#         rebuilt from the tone writes and its timing; flags, bit stuffing,
#         NRZI, FCS and the frame are checked, and KISS TXDELAY is honoured.
#   LOOP  the C modulator's tones, turned into audio through the channel model,
#         decoded by the C demodulator: what the host sent comes back, a burst
#         of frames too, with 1, 2 (the default) and 3 flags between frames
#         (GAP_FLAGS, a build for each).
#   KISS  the queue (one key-up for all, ACKMODE ids back, a full queue), port
#         filter, SetHardware TNC: / TXBUF:, carrier sense, framing (FEND runs,
#         escapes, garbage), limits (330 B / 328 B), the CSMA timing.
#
#   python3 test_tnc.py           (needs cc / clang)
import os, shutil, struct, subprocess, sys, tempfile, math
HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
APPS = os.path.dirname(APP)
APP_VER = next((l.split('"')[1] for l in open(os.path.join(APP, 'build.sh'))
                if l.startswith('APP_VER=')), 'dev')
sys.path.insert(0, os.path.join(APPS, 'aprsrx', 'test'))
sys.dont_write_bytecode = True
from ax25 import test_frames, crc16, build, addr, hdlc_bits
from model_rx import channel, sine_wave, run, FS_SIM, nrzi_tones

FEND, FESC, TFEND, TFESC = 0xC0, 0xDB, 0xDC, 0xDD
CYC_PER_BIT = 40000

# ---- build -------------------------------------------------------------------
tmp = tempfile.mkdtemp()
api_h = os.path.join(APPS, 'app_api.h')
subprocess.run([sys.executable, os.path.join(APP, 'gen_assets.py'),
                os.path.join(tmp, 'kisstnc_assets.bin'), os.path.join(tmp, 'kisstnc_assets.h')],
               check=True, cwd=APP, env=dict(os.environ, APP_VER=APP_VER))
src = open(os.path.join(APP, 'kisstnc_app.c')).read()
src = src.replace('__attribute__((section(".text.entry"),used))', '')
src = src.replace('#include "../app_api.h"', '#include "%s"' % api_h)
open(os.path.join(tmp, 'app.c'), 'w').write(src)
shutil.copy(os.path.join(HERE, 'host_hw.h'), tmp)
h = open(os.path.join(HERE, 'host_tnc.c')).read().replace('"../../app_api.h"', '"%s"' % api_h)
open(os.path.join(tmp, 'host_tnc.c'), 'w').write(h)
cc = shutil.which('clang') or shutil.which('gcc')
def build_exe(gap=None):
    """The host build; gap: GAP_FLAGS (flags between two frames) instead of the default."""
    e = os.path.join(tmp, 'tnc' if gap is None else 'tnc_gap%d' % gap)
    subprocess.run([cc, '-O2', '-Wall', '-Wno-unused-function', '-I', tmp, '-o', e]
                   + ([] if gap is None else ['-DGAP_FLAGS=%du' % gap])
                   + [os.path.join(tmp, 'host_tnc.c')], check=True)
    return e
exe = build_exe()
exe_gap = {k: build_exe(k) for k in (1, 2, 3)}

other = []                                   # the last run's non-data KISS frames: (command, bytes)
screen = {}                                  # the last run's screen at exit: line -> text
gains = set()                                # the last run's tone gains (REG_70)
r43 = set()                                  # the last run's REG_43 writes
r2b = []                                     # the last run's REG_2B writes, in order
txcalls = []                                 # the last run's key-up API calls
leds = []                                    # the last run's green LED changes
reds = []                                    # the last run's red LED changes (REG_33 bit 0)
marks = []                                   # the last run's key-up and release, by output line
status = []                                  # the last run's status-line bytes 72-80, each draw
lapped = []                                  # the last run: did the 256-byte USB ring lap?
def run_tnc(adc, host=b'', failw=None, rssi=None, sql=None, sqlclose=None, late=None, wide=None, lock=None, ring=None, reply=None, rnd=None, binary=None, timed=None, env_x=None):
    a = os.path.join(tmp, 'adc.bin'); hb = os.path.join(tmp, 'host.bin')
    open(a, 'wb').write(struct.pack('<%dH' % len(adc), *adc))
    open(hb, 'wb').write(host)
    args = [binary or exe, os.path.join(tmp, 'kisstnc_assets.bin'), a, hb]
    env = dict(os.environ)
    if failw: env['FAILW'] = str(failw)
    if rssi is not None: env['RSSI'] = str(rssi)
    if sql is not None: env['SQL'] = str(sql)
    if late is not None: env['LATE'] = '%d,%g' % late
    if wide is not None: env['WIDE'] = str(wide)
    if lock is not None: env['LOCK'] = str(lock)
    if ring is not None: env['RING'] = str(ring)
    if reply is not None: env['REPLY'] = str(reply)
    if rnd is not None:
        env['RND'] = ','.join(str(v) for v in (rnd if isinstance(rnd, (list, tuple)) else [rnd]))
    if sqlclose is not None: env['SQLCLOSE'] = str(sqlclose)
    if env_x: env.update(env_x)                 # HOSTOFF, READ: see host_tnc.c
    if timed:                                # the radio's costs: the ADC by time, USB writes, the draw,
        env.update(TIMEADC='1', USBW=str(timed[0]), BLITMS=str(timed[1]),   # a key scan, a register read
                   KEYUS='180', BKUS='65')
    out = subprocess.run(args, env=env,
                         capture_output=True, text=True, check=True).stdout.splitlines()
    blob = b''.join(bytes(int(x, 16) for x in l.split()[1:]) for l in out if l.startswith('OUT'))
    frames = []
    other.clear(); screen.clear(); gains.clear(); status.clear(); lapped[:] = [any(l.startswith('LAPPED') for l in out)]
    status.extend(bytes(int(x, 16) for x in l.split()[1:]) for l in out if l.startswith('STATUS'))
    gains.update(int(l.split()[1]) for l in out if l.startswith('GAIN'))
    r43.clear(); r43.update(int(l.split()[1], 16) for l in out if l.startswith('R43'))
    r2b[:] = [int(l.split()[1], 16) for l in out if l.startswith('R2B')]
    txcalls[:] = [l.split()[1] for l in out if l.startswith('TXCALL')]
    leds[:] = [int(l.split()[1]) for l in out if l.startswith('LED')]
    reds[:] = [(i, int(l.split()[1])) for i, l in enumerate(out) if l.startswith('RED')]
    marks[:] = [(i, l.split()[0]) for i, l in enumerate(out) if l.startswith(('TXSTART', 'TXEND'))]
    rows = {}                                # the last screen: each line's texts by column
    for l in out:
        if l.startswith('LINE '):
            n, x, text = l[5:].split(' ', 2)
            n, col = int(n), int(x) // 7
            if n == 0 and col == 0 and rows: rows = {}   # line 0 again: a new screen
            r = rows.setdefault(n, [' '] * 24)
            r[col:col + len(text)] = list(text)
    screen.update({n: ''.join(r).rstrip() for n, r in rows.items()})
    for part in blob.split(bytes([FEND])):
        if part:
            body = part[1:].replace(b'\xdb\xdc', b'\xc0').replace(b'\xdb\xdd', b'\xdb')
            (frames if part[0] == 0 else other).append(body if part[0] == 0 else (part[0], body))
    tones = [(int(l.split()[1]), int(l.split()[2])) for l in out if l.startswith('TONE')]
    tx = [(int(l.split()[1])) for l in out if l.startswith(('TXSTART', 'TXEND'))]
    return frames, tones, tx

def kiss(f, cmd=0):
    return bytes([FEND, cmd]) + f.replace(b'\xdb', b'\xdb\xdd').replace(b'\xc0', b'\xdb\xdc') + bytes([FEND])

ok = True
def check(name, cond, detail=''):
    global ok
    ok &= bool(cond)
    print(('PASS ' if cond else 'FAIL ') + name + (('  ' + detail) if detail and not cond else ''))

# ---- RX ------------------------------------------------------------------------
SLICERS = ((5, 6), (1, 1), (6, 5))             # the app's decision weights (APRS RX: 2:3, 1:1, 3:2)
fr = test_frames()
for mode in ('std', 'raw'):
    for noise in (0, 1500, 3000):
        adc, want = [], []
        for seed, name in enumerate(('pos', 'digi', 'badfcs', 'msg', 'long', 'status')):
            a = channel(sine_wave(fr[name]), mode, noise, 0, 0, seed + 1)
            adc += a
        want = [g[:-2] for g in run(adc, slicers=SLICERS)]   # Python reference on the same stream, FCS stripped
        got, _, _ = run_tnc(adc)
        check('RX %s noise %4d Hz: %d/%d frames as the reference' % (mode, noise, len(got), len(want)),
              got == want, 'got %s' % [g[:12].hex() for g in got])
check('RX never passes the bad-FCS frame', all(g != fr['badfcs'][:-2] for g in got))

# ---- RX of U/S frames (no PID) -------------------------------------------------
# AX.25 connected mode: U and S frames carry no PID, so 2 addresses + control +
# FCS = 17 bytes, one short of a UI frame. A TNC (unlike the APRS-only reference)
# must pass them, or connected mode can't work in either direction (issue #840).
def us_frame(control):
    f = addr('APZK1') + addr('N0CALL-7', last=True) + bytes([control])
    fcs = crc16(f)
    return f + bytes([fcs & 0xFF, fcs >> 8])
for name, control in (('SABM', 0x3F), ('UA', 0x73), ('RR', 0x01), ('DISC', 0x53)):
    f = us_frame(control)
    adc = channel(sine_wave(f), 'std', 0, 0, 0, 11)
    got, _, _ = run_tnc(adc)
    check('RX passes the 17-byte %s frame (no PID)' % name, got == [f[:-2]],
          'len %d, got %s' % (len(f), [g.hex() for g in got]))

# ---- USB write timeout ----------------------------------------------------------
# The host does not take the 2nd write (inside the 200-byte frame): that frame
# stops there, the next one arrives whole, the parser resyncs on its FEND.
adc = []
for seed, name in enumerate(('long', 'pos')):
    adc += channel(sine_wave(fr[name]), 'std', 0, 0, 0, seed + 1)
got, _, _ = run_tnc(adc, failw=2)
check('USB timeout: the cut frame is short, the next one whole',
      len(got) == 2 and got[1] == fr['pos'][:-2] and fr['long'][:-2].startswith(got[0]) and got[0] != fr['long'][:-2],
      'got %s' % [g[:12].hex() for g in got])

# ---- TX ------------------------------------------------------------------------
def bits_from_tones(tones, t0):
    """Each bit plays from a bit edge: a tone write at edge k means bit k is 0
    (NRZI: a change), no write means 1."""
    changes = set()
    for t, _ in tones:
        changes.add((t - t0) // CYC_PER_BIT)
    return changes

gaps = []                                    # the last decode: flags between two frames, each gap
tail = []                                    # the last decode: flags after the last frame
def hdlc_decode(bits):
    """Flags, destuffing, frames with their FCS checked."""
    frames, cur, ones, sr, inframe, nflags_lead = [], [], 0, 0, False, 0
    byte, nb, run = 0, 0, 0                  # run: flags since the last frame ended
    gaps.clear()
    for b in bits:
        sr = ((sr >> 1) | (b << 7)) & 0xFF
        if sr == 0x7E:
            if inframe and len(cur) >= 3:
                frames.append(bytes(cur))
                run = 0
            if not frames and not cur:
                nflags_lead += 1
            run += 1
            inframe, cur, ones, byte, nb = True, [], 0, 0, 0
            continue
        if b:
            ones += 1
            if ones > 6:
                inframe = False
                continue
        else:
            if ones == 5:
                ones = 0
                continue
            ones = 0
        if not inframe:
            continue
        byte |= b << nb
        nb += 1
        if nb == 8:
            if frames and not cur:           # a frame begins after another: the flags between
                gaps.append(run)
            cur.append(byte); byte, nb = 0, 0
    tail[:] = [run] if frames else []
    return frames, nflags_lead

def tx_case(host_bytes, idle_s=2.0, sql=None, rnd=None, binary=None):
    adc = [2048] * int(9600 * idle_s)
    got, tones, tx = run_tnc(adc, host_bytes, sql=sql, rnd=rnd, binary=binary)
    starts = tx[0::2]
    t0 = starts[0] if starts else 0
    # the first write (mark, before the clock starts) is not a bit
    first = tones[0][0] if tones else 0
    return got, tones, tx, first

aprs = build('N0CALL-7', dst='APDR16', path=['WIDE1-1'], info='=4317.75N/00522.18E>APRSdroid \xc0\xdb test')
body = aprs[:-2]
got, tones, tx, _ = tx_case(kiss(body))
check('TX keyed once, released once', len(tx) == 2)
# rebuild the bit stream: bit k plays from clkStart + (k+1) * 40000 cycles; the
# clock starts right after the first tone write
t_start = tones[0][0]
changes = set()
for t, _ in tones[1:]:
    changes.add((t - t_start) // CYC_PER_BIT - 1)
nbits = (tx[1] - t_start) // CYC_PER_BIT
bits = [0 if k in changes else 1 for k in range(nbits)]
frames, lead = hdlc_decode(bits)
check('TX sends 40 flags before the frame', lead == 40, 'lead %d' % lead)
check('TX frame on air == host frame + FCS', frames and frames[0] == aprs,
      'got %s' % (frames[0].hex() if frames else None))
check('TX tones are 1200 / 2200 Hz only', {v for _, v in tones} <= {12389, 22714})
check('TX keys up with tx_prepare, without tx_set_params or tx_tone (their 25 + 50 ms of waits)',
      [c for c in txcalls if not c.startswith('af')][-1:] == ['prepare'] and 'set_params' not in txcalls and 'tone' not in txcalls,
      'calls %s' % txcalls)
check('TX mutes AF for the key-up and sets AF FM after tx_end (its squelch setup mutes AF: RX deaf otherwise)',
      txcalls[txcalls.index('prepare') + 1:][:1] == ['af0'] and 'af1' in txcalls[txcalls.index('prepare') + 2:], 'calls %s' % txcalls)

check('TX waits 2 ms for the synthesizer between the TX link and the PA (VCO calibration)',
      tx[0] - tones[0][0] >= 2 * 48000, 'PA on %d cycles after the first tone write' % (tx[0] - tones[0][0]))
check('TX lights the red LED at the key-up, off again with tx_end',
      [v for _, v in reds] == [1, 0] and marks[0][0] < reds[0][0] < marks[1][0] < reds[1][0], 'red %s marks %s' % (reds, marks))
check('TX tone gains on a narrow VFO: 47 at 1200 Hz, 80 at 2200 Hz', gains == {47, 80}, 'gains %s' % gains)
check('RX on a narrow VFO: audio 6 dB up (REG_43 <2>), no 300 Hz high-pass (REG_2B <10>)',
      r43 == {0x4048 | 4} and set(r2b) == {0x0400}, 'REG_43 writes %s, REG_2B writes %s' % ([hex(v) for v in r43], sorted({hex(v) for v in r2b})))
got, tones, tx = run_tnc([2048] * 9600 * 2, kiss(body), wide=1)
check('TX tone gains on a wide VFO (REG_43 <5:4> 2): 35 and 68', len(tx) == 2 and gains == {35, 68}, 'gains %s' % gains)
check('RX on a wide VFO: the demodulated audio 6 dB up (REG_43 <2> set)', r43 == {0x3028 | 4}, 'REG_43 writes %s' % [hex(v) for v in r43])
got, tones, tx = run_tnc([2048] * 9600 * 2, kiss(body), wide=2)
check('TX on a narrower VFO (6.25 kHz): nothing sent, the frame counted as lost',
      tx == [] and screen.get(1, '').split()[2:] == ['LOS', '1'], 'key-ups %d, line 1 %r' % (len(tx) // 2, screen.get(1)))

got, tones, tx, _ = tx_case(kiss(bytes([30]), cmd=1) + kiss(body))
t_start = tones[0][0]
changes = {(t - t_start) // CYC_PER_BIT - 1 for t, _ in tones[1:]}
nbits = (tx[1] - t_start) // CYC_PER_BIT
frames, lead = hdlc_decode([0 if k in changes else 1 for k in range(nbits)])
check('TX KISS TXDELAY 30 (300 ms) -> 45 flags', lead == 45, 'lead %d' % lead)

def on_air(tones, tx):
    """The frames of the first key-up, and its leading flags."""
    t_start = tones[0][0]
    changes = {(t - t_start) // CYC_PER_BIT - 1 for t, _ in tones[1:] if t < tx[1]}
    nbits = (tx[1] - t_start) // CYC_PER_BIT
    return hdlc_decode([0 if k in changes else 1 for k in range(nbits)])

def param_flags(cmd, v):
    """A parameter frame then the test frame: its leading and trailing flags."""
    got, tones, tx, _ = tx_case(kiss(bytes([v]), cmd=cmd) + kiss(body))
    frames, lead = on_air(tones, tx)
    return frames, lead, list(tail)

# KISS TXDELAY: 1.5 flags per 10 ms, 8 at least (53 ms), 255 at most (1.70 s)
for v, want in ((0, 8), (5, 8), (6, 9), (170, 255), (171, 255), (255, 255)):
    frames, lead, _ = param_flags(1, v)
    check('KISS TXDELAY %d -> %d flags' % (v, want), frames == [aprs] and lead == want, 'lead %d' % lead)
# KISS TXTAIL: the same conversion, 3 flags at least (20 ms)
for v, want in ((0, 3), (1, 3), (2, 3), (3, 4), (30, 45), (170, 255), (171, 255), (255, 255)):
    frames, _, t = param_flags(4, v)
    check('KISS TXTAIL %d -> %d flags' % (v, want), frames == [aprs] and t == [want], 'tail %s' % t)

# KISS P: a draw of rand32()&255 <= P (P = p*256 - 1), so P 0 is one draw in 256
for p, r, send in ((0, 0, True), (0, 1, False), (0, 255, False),
                   (1, 0, True), (1, 1, True), (1, 2, False),
                   (63, 63, True), (63, 64, False), (255, 255, True)):
    got, tones, tx, _ = tx_case(kiss(bytes([p]), cmd=2) + kiss(body), idle_s=3.0, rnd=r)
    check('KISS P %d with rand %d: %s' % (p, r, 'sent' if send else 'held'),
          bool(tx) == send, 'key-ups %d' % (len(tx) // 2))

# KISS SLOTTIME: the p-persistence slot, and no delay before the first frame
f1 = build('N0CALL-1', dst='APZK1', info='>a')[:-2]
f2 = build('N0CALL-2', dst='APZK1', info='>b')[:-2]
def slot_keyups(v):
    host = kiss(f1) + kiss(bytes([v]), cmd=3) + kiss(f2)
    got, tones, tx = run_tnc([2048] * int(9600 * 3), host,
                             late=(len(kiss(f2)), 0.5), sql=2)
    return [t / 48e6 for t in tx[0::2]]
fast = slot_keyups(5)                         # 50 ms
slow = slot_keyups(100)                       # 1 s
check('KISS SLOTTIME 50 ms: the first frame at once, the second after its slot',
      len(fast) == 2 and fast[0] < 0.3 and 0.3 < fast[1] - fast[0] < 0.7,
      'key-ups %s' % [round(t, 2) for t in fast])
check('KISS SLOTTIME 1 s: the second attempt waits about a second',
      len(slow) == 2 and slow[0] < 0.3 and slow[1] - slow[0] >= 0.9,
      'key-ups %s' % [round(t, 2) for t in slow])

# ---- KISS: queue, ACKMODE, ports, SetHardware, carrier --------------------------
burst = [build('N0CALL-%d' % k, dst='APZK1', info='>burst %d' % k) for k in range(1, 5)]
got, tones, tx, _ = tx_case(b''.join(kiss(f[:-2]) for f in burst))
frames, lead = on_air(tones, tx)
check('KISS 4 frames: one key-up, all of them in order', len(tx) == 2 and frames == burst,
      'key-ups %d, frames %d' % (len(tx) // 2, len(frames)))
window = [build('N0CALL-%d' % k, dst='APZK1', info='>' + 'w%d' % k * 99) for k in range(1, 5)]
# The port's receive flow control (RING=2) holds the host while the 256-byte
# ring is full; the app reads 8 bytes a sample. Without it (older firmware,
# RING=1) a window at USB speed laps the ring: counted as lost.
got, tones, tx = run_tnc([2048] * 9600 * 4, b''.join(kiss(f[:-2]) for f in window), ring=2)
frames, _ = on_air(tones, tx) if tx else ([], 0)
check('KISS a window of 4 frames (872 B on the wire) at USB speed, the port holding the host: no lap, all 4 sent',
      not lapped[0] and frames == window, 'lapped %s, frames %d' % (lapped[0], len(frames)))
got, tones, tx = run_tnc([2048] * 9600 * 4, b''.join(kiss(f[:-2]) for f in window), ring=1)
check('KISS the same window without the port\'s flow control (older firmware): the ring laps, counted as lost',
      lapped[0], 'lapped %s' % lapped[0])
two = [kiss(f[:-2]) for f in window[:2]]
got, tones, tx = run_tnc([2048] * 9600 * 3, two[0] + two[1], ring=2, late=(len(two[1]), 0.06))
frames, _ = on_air(tones, tx) if tx else ([], 0)
check('KISS a window in two writes 10 ms apart: no key-up in between, both frames in one, whole',
      not lapped[0] and len(tx) == 2 and frames == window[:2], 'lapped %s, key-ups %d, frames %d' % (lapped[0], len(tx) // 2, len(frames)))
answer = b''.join(kiss(f[:-2]) for f in window)
got, tones, tx = run_tnc(channel(sine_wave(fr['pos']), 'std', 0, 0, 0, 1) + [2048] * 9600 * 3, answer, ring=2, reply=len(answer))
frames, _ = on_air(tones, tx) if tx else ([], 0)
check('KISS a host answering a received frame 55 ms later with a window: no lap, all 4 sent',
      got == [fr['pos'][:-2]] and not lapped[0] and frames == window, 'lapped %s, frames %d' % (lapped[0], len(frames)))
got, tones, tx, _ = tx_case(kiss(b'\x12\x34' + body, cmd=0x0C))
frames, _ = on_air(tones, tx)
check('KISS ACKMODE: the frame on air, its id back after', frames == [aprs] and other == [(0x0C, b'\x12\x34')],
      'other %s' % other)
# KISS data: AX.25's longest is 328 B without the FCS, so 329 and 330 are lost
for n, send in ((328, True), (329, False), (330, False)):
    got, tones, tx, _ = tx_case(kiss(bytes(n)))
    check('KISS data %d bytes: %s' % (n, 'sent' if send else 'dropped as lost'),
          bool(tx) == send and (send or screen.get(1, '').split()[2:] == ['LOS', '1']),
          'key-ups %d, line 1 %r' % (len(tx) // 2, screen.get(1)))
# KISS ACKMODE: its 2 id bytes count in the 330, so its frame stops at 328
for n, send in ((328, True), (329, False)):
    got, tones, tx, _ = tx_case(kiss(b'\x12\x34' + bytes(n), cmd=0x0C))
    check('KISS ACKMODE %d-byte frame: %s' % (n, 'sent' if send else 'dropped as lost'),
          bool(tx) == send, 'key-ups %d' % (len(tx) // 2))
got, tones, tx, _ = tx_case(kiss(body, cmd=0x10))
check('KISS a frame for port 1 is not sent', tx == [])
got, _, _ = run_tnc([2048] * 9600, kiss(b'T', cmd=6) + kiss(b'TNC:', cmd=6) + kiss(b'TXBUF:', cmd=6))
tnc = b'TNC:KISS TNC %s' % APP_VER.encode()
check('KISS SetHardware TNC: and TXBUF: answered, a lone T not', other == [(6, tnc), (6, b'TXBUF:0')],
      'other %s' % other)
got, tones, tx, _ = tx_case(kiss(body), sql=1)
check('carrier (the squelch open): nothing sent', tx == [])
got, tones, tx, _ = tx_case(kiss(body), idle_s=13.0, sql=1)
check('a carrier that never ends (SQL 1 and up) holds the queue', tx == [])
fdx = kiss(b'\x01', cmd=5)                      # KISS FULLDUPLEX 1: accepted, ignored
got, tones, tx, _ = tx_case(fdx + kiss(body), sql=1)
check('FULLDUPLEX 1 is ignored: a carrier still holds the queue', tx == [] and other == [])
longf = build('N0CALL', path=['WIDE1-1'], info='>' + 'long frame for the DCD check ' * 8)   # about 1.7 s on air
inc = channel(sine_wave(longf), 'std', 0, 0, 0, 1)
got, tones, tx = run_tnc(inc + [2048] * 9600 * 2, fdx + kiss(body), late=(len(kiss(body)), 1.0))
check('FULLDUPLEX 1 is ignored: a packet coming in holds the queue until it ends',
      got == [longf[:-2]] and len(tx) == 2 and tx[0] >= 48e6 * (len(inc) / 9600 - 0.3),
      'key-up at %s s, the packet ends at %.2f s' % ([round(t / 48e6, 2) for t in tx[0::2]], len(inc) / 9600))
second = kiss(build('N0CALL-7', dst='APZK1', info='>second')[:-2])
got, tones, tx = run_tnc([2048] * int(9600 * 4), kiss(body) + second, sql=2, late=(len(second), 2.0))
check('SQL 0 (the squelch always open): no carrier, both frames go out at once',
      len(tx) == 4 and tx[0] < 48e6 * 1 and tx[2] < 48e6 * 3, 'key-ups at %s' % [round(t / 48e6, 1) for t in tx[0::2]])
big = build('N0CALL-7', dst='APZK1', info='>' + 'x' * 300)[:-2]
got, tones, tx, _ = tx_case(b''.join(kiss(big) for _ in range(4)) + kiss(b'TXBUF:', cmd=6), sql=1)
check('KISS queue full: 3 of 4 long frames wait, the 4th is dropped',
      tx == [] and other == [(6, b'TXBUF:%d' % (3 * len(big)))], 'other %s' % other)

# ---- screen: slicers, BAD -----------------------------------------------------
got, _, _ = run_tnc(channel(sine_wave(fr['pos']), 'std', 0, 0, 0, 1))
check('screen: the last station\'s RSSI and which slicers decoded it, below them its call',
      screen.get(2, '') == 'dBm -120 DEC +++' and screen.get(3, '') == 'FRM F4HWN',
      'lines 2-3 %r %r' % (screen.get(2), screen.get(3)))
# DEC by slicer (5:6, 1:1, 6:5): a weak frame keeps the slicer on its twist's side
pats = []
for mode, seed in (('std', 2), ('raw', 4)):
    got, _, _ = run_tnc(channel(sine_wave(fr['pos']), mode, 2500, 0, 0, seed))
    pats.append((len(got), screen.get(2, '')[-3:]))
check('screen: DEC by slicer, a weak frame de-emphasized -++, flat ++-', pats == [(1, '-++'), (1, '++-')],
      'frames and DEC %s' % pats)
bad = channel(sine_wave(fr['pos']), 'std', 0, 0, 0, 1)
mid = int((0.15 + 0.1 + 0.267 + len(fr['pos']) * 8 / 2400) * 9600)          # gap, lead, preamble, half the frame
bad[mid:mid + 300] = [2048] * 300   # the frame's middle lost: DCD, a frame begun, none decoded
got, _, _ = run_tnc(bad, sql=1)
check('screen: a packet with a carrier that does not decode counts as BAD', got == [] and screen.get(1, '').split()[:2] == ['BAD', '1'],
      'line 1 %r' % screen.get(1))
from ax25 import TXDELAY_FLAGS
pre = sine_wave(fr['pos'])
pre = pre[:int(0.1 * FS_SIM) + TXDELAY_FLAGS * 8 * FS_SIM // 1200]   # the lead-in flags, then nothing
got, _, _ = run_tnc(channel(pre, 'std', 0, 0, 0, 1) + [2048] * 9600, sql=1)
check('screen: a preamble alone with a carrier (flags, no frame) is not BAD', got == [] and screen.get(1, '').split()[:2] == ['BAD', '0'],
      'line 1 %r' % screen.get(1))
got, _, _ = run_tnc(channel(pre, 'std', 0, 0, 0, 1) + [2048] * 9600, sql=2)
check('green LED: off for a preamble alone at SQL 0 (no carrier), which noise mimics', 1 not in leds, 'LED changes %s' % leds)
import random
_rnd = random.Random(7)
noise = [int(min(4095, max(0, 2048 + _rnd.gauss(0, 150)))) for _ in range(9600 * 20)]   # 20 s, no carrier
got, _, _ = run_tnc(noise, sql=2)
check('green LED: off in 20 s of noise without a carrier (random flags and call bytes)', got == [] and 1 not in leds,
      'frames %d, LED changes %s' % (len(got), leds[:8]))
got, _, _ = run_tnc(channel(sine_wave(fr['pos']), 'std', 0, 0, 0, 1) + [2048] * 9600, sql=2)
check('green LED: on for a frame coming in, off again after it', got == [fr['pos'][:-2]] and leds[-2:] == [1, 0], 'LED changes %s' % leds)
got, _, _ = run_tnc([2048] * 9600 * 3, sql=1)
check('screen: a carrier without a packet is not BAD', screen.get(1, '').split()[:2] == ['BAD', '0'], 'line 1 %r' % screen.get(1))
LOCKBMP = bytes([0x7c, 0x46, 0x45, 0x45, 0x45, 0x45, 0x45, 0x46, 0x7c])
got, _, _ = run_tnc([2048] * 9600 * 3, lock=1)
check('# held 400 ms locks the keys: the lock in the status bar, gone again after # held once more',
      LOCKBMP in status and status[-1] != LOCKBMP, 'status %s' % [b.hex() for b in status[:4]])
got, _, _ = run_tnc([2048] * 9600 * 2, lock=2)
check('# tapped (0.2 s) does not lock', LOCKBMP not in status, 'status %s' % [b.hex() for b in status[:4]])
check('screen: every count in its place from the start, 0 until it counts, on a grid; no station line before one is heard',
      screen.get(0) == 'RX  0    TX  0' and screen.get(1) == 'BAD 0    LOS 0' and 2 not in screen and 3 not in screen,
      'screen %r' % screen)
longcall = build('AB1CDE-15', dst='APZK1', info='>long call')
got, _, _ = run_tnc(channel(sine_wave(longcall), 'std', 0, 0, 0, 3))
check('screen: a 9-character call (the AX.25 maximum) after FRM, no line longer than 18 characters',
      got == [longcall[:-2]] and screen.get(3, '') == 'FRM AB1CDE-15' and screen.get(2, '')[-4:-3] == ' ' and set(screen.get(2, '')[-3:]) <= set('+-') and '+' in screen.get(2, '')[-3:] and
      all(len(v) <= 18 for v in screen.values()), 'screen %r' % screen)

# ---- LOOP ----------------------------------------------------------------------
def tones_to_audio(tones, tend, dev=3000.0):
    """Discriminator output (Hz) of the BK4829 tone generator: a phase-continuous
    sine whose frequency follows the tone writes."""
    ev = [(t, 1200.0 if v == 12389 else 2200.0) for t, v in tones]
    out, ph, k, f = [], 0.0, 0, ev[0][1]
    t = ev[0][0]
    step = 48e6 / FS_SIM
    while t < tend:
        while k < len(ev) and ev[k][0] <= t:
            f = ev[k][1]; k += 1
        ph += f / FS_SIM
        out.append(dev * math.sin(2 * math.pi * ph))
        t += step
    return [0.0] * int(0.1 * FS_SIM) + out

got, tones, tx, _ = tx_case(kiss(body))
for mode, noise in (('std', 0), ('std', 1500), ('raw', 1500)):
    adc = channel(tones_to_audio(tones, tx[1]), mode, noise, 0, 0, 7)
    back, _, _ = run_tnc(adc)
    check('LOOP %s noise %d: the host frame comes back' % (mode, noise), back == [body],
          'got %d frames' % len(back))
got, tones, tx, _ = tx_case(b''.join(kiss(f[:-2]) for f in burst))
back, _, _ = run_tnc(channel(tones_to_audio(tones, tx[1]), 'std', 0, 0, 0, 7))
check('LOOP a burst of 4 frames, 2 flags between frames: all 4 come back', back == [f[:-2] for f in burst],
      'got %d frames' % len(back))

# GAP_FLAGS 1-3 (a build each): the flags between two frames of a burst, the
# lead and the tail unchanged, and the demodulator takes every one
for gap in (1, 2, 3):
    got, tones, tx, _ = tx_case(b''.join(kiss(f[:-2]) for f in burst), binary=exe_gap[gap])
    frames, lead = on_air(tones, tx)
    check('GAP_FLAGS %d: one key-up, 4 frames in order, %d flags between two, 40 before, 3 after' % (gap, gap),
          len(tx) == 2 and frames == burst and gaps == [gap] * 3 and lead == 40 and tail == [3],
          'key-ups %d, frames %d, gaps %s, lead %d, tail %s' % (len(tx) // 2, len(frames), gaps, lead, tail))
    back, _, _ = run_tnc(channel(tones_to_audio(tones, tx[1]), 'std', 0, 0, 0, 7))
    check('GAP_FLAGS %d: LOOP all 4 frames of the burst come back' % gap, back == [f[:-2] for f in burst],
          'got %d frames' % len(back))

# ---- KISS framing and commands (1987 paper, sections noted) ---------------------
# §2: a run of FENDs is not a run of empty frames; the leading FEND is what
# flushes whatever was on the line into a frame of its own.
got, tones, tx, _ = tx_case(b'\xc0\xc0\xc0' + kiss(body) + b'\xc0\xc0')
frames, _ = on_air(tones, tx)
check('KISS a run of FENDs: one frame, no empty ones',
      frames == [aprs] and len(tx) == 2 and other == [], 'frames %d, key-ups %d' % (len(frames), len(tx) // 2))
# §2: garbage on the line goes into its own frame, it never sticks to the front of
# a good one (a data frame of 24 bytes is transmitted: the TNC is transparent)
got, tones, tx, _ = tx_case(b'\x00' + b'x' * 24 + b'\xc0' + kiss(body))
frames, _ = on_air(tones, tx)
check('KISS a leading FEND flushes the garbage into its own frame',
      len(frames) == 2 and frames[0][:24] == b'x' * 24 and frames[1] == aprs,
      'frames %s' % [f[:6].hex() for f in frames])
# §3: a parameter value is unescaped like any other byte: P 192 is C0, sent DB DC
for r, send in ((192, True), (193, False)):
    got, tones, tx, _ = tx_case(kiss(b'\xc0', cmd=2) + kiss(body), idle_s=3.0, rnd=r)
    check('KISS P 192 sent escaped (DB DC), rand %d: %s' % (r, 'sent' if send else 'held'),
          bool(tx) == send, 'key-ups %d' % (len(tx) // 2))
# §3: a bad escape ends that frame; the frame is never sent and the next one parses
got, tones, tx, _ = tx_case(b'\xc0\x00' + b'y' * 20 + b'\xdb' + b'\x41' + b'zzzz' + b'\xc0' + kiss(body))
frames, _ = on_air(tones, tx)
check('KISS a bad escape ends that frame (never sent), the next one parses',
      frames == [aprs] and len(tx) == 2, 'frames %s' % [f[:6].hex() for f in frames])
# §4: unsupported commands are ignored, and a command for another port is not ours
for label, extra in (('an unknown command 0x0A', kiss(b'\x01\x02', cmd=0x0A)),
                     ('a TXDELAY for port 1', kiss(b'\x05', cmd=0x11))):
    got, tones, tx, _ = tx_case(extra + kiss(body))
    frames, lead = on_air(tones, tx)
    check('KISS %s is ignored: the next frame goes out, TXDELAY unchanged' % label,
          frames == [aprs] and lead == 40 and other == [], 'lead %d, other %s' % (lead, other))
# §4: a parameter frame with no value byte changes nothing
got, tones, tx, _ = tx_case(kiss(b'', cmd=1) + kiss(body))
frames, lead = on_air(tones, tx)
check('KISS a parameter frame with no value changes nothing', frames == [aprs] and lead == 40, 'lead %d' % lead)
# §4: RETURN quits; nothing queued behind it goes out
got, tones, tx, _ = tx_case(kiss(body) + kiss(b'', cmd=0xFF))
check('KISS RETURN (FF) quits: the queued frame is not sent', tx == [] and other == [], 'key-ups %d' % (len(tx) // 2))

# ---- AX.25 frames at the limits (§3.6, §3.9, §3.12.5) --------------------------
sabm = addr('APZK1') + addr('N0CALL-7', last=True) + bytes([0x3F])
c = crc16(sabm); sabm += bytes([c & 0xFF, c >> 8])
got, tones, tx, _ = tx_case(kiss(sabm[:-2]))
frames, _ = on_air(tones, tx)
check('KISS TX the shortest AX.25 frame (15 B, SABM): on air with its FCS', frames == [sabm],
      'len %d, frames %s' % (len(sabm), [f.hex() for f in frames]))
longfull = build('N0CALL-7', dst='APZK1', path=['R%d-1' % k for k in range(8)], info='\xff' * 256)
longf = longfull[:-2]
got, tones, tx, _ = tx_case(kiss(longf))
frames, _ = on_air(tones, tx)
check('KISS TX the longest frame (328 B: 8 repeaters, 256 B of 1s): exact, stuffing right',
      len(longf) == 328 and frames == [longfull], 'len %d, frames %d' % (len(longf), len(frames)))
stuff = build('N0CALL-7', dst='APZK1', info='\xff' * 32)
got, _, _ = run_tnc(channel(sine_wave(stuff), 'std', 0, 0, 0, 4))
check('RX a frame of 32 x 0xFF (a stuffed 0 after every five 1s): byte exact', got == [stuff[:-2]],
      'got %s' % [g[:6].hex() for g in got])
# one bit flipped in each field: the FCS catches every one
ctl = 7 * 3                                    # aprs: 3 addresses (2 + WIDE1-1)
for name, i in (('a destination call byte', 0), ('a source call byte', 7), ('a repeater byte', 14),
                ('the control field', ctl), ('the PID', ctl + 1), ('the information field', ctl + 2),
                ('the FCS', len(aprs) - 1)):
    bad = bytearray(aprs)
    bad[i] ^= 0x02 if i < ctl else 0x01        # not bit 0: the address extension bit
    got, _, _ = run_tnc(channel(sine_wave(bytes(bad)), 'std', 0, 0, 0, 6))
    check('RX rejects one bit flipped in %s' % name, got == [], 'got %d frames' % len(got))
# FRAME_MAX 330 B: 10 addresses + control + PID + 256 B of info + FCS
f330 = build('N0CALL-7', dst='APZK1', path=['R%d-1' % k for k in range(8)], info='x' * 256)
f331 = build('N0CALL-7', dst='APZK1', path=['R%d-1' % k for k in range(8)], info='x' * 257)
got, _, _ = run_tnc(channel(sine_wave(f330), 'std', 0, 0, 0, 5))
check('RX limit: 330 B (8 repeaters, 256 B of info) passes', len(f330) == 330 and got == [f330[:-2]],
      'len %d, got %d' % (len(f330), len(got)))
got, _, _ = run_tnc(channel(sine_wave(f331), 'std', 0, 0, 0, 5))
check('RX limit: 331 B is dropped', got == [], 'got %d' % len(got))
# KISS §5 recommends >= 1024-byte packets: with 2 addresses this is 312 B of info
f312 = build('N0CALL-7', dst='APZK1', info='x' * 312)
f313 = build('N0CALL-7', dst='APZK1', info='x' * 313)
got, _, _ = run_tnc(channel(sine_wave(f312), 'std', 0, 0, 0, 5))
check('RX a 312 B information field (330 B frame) passes', got == [f312[:-2]], 'got %d' % len(got))
got, _, _ = run_tnc(channel(sine_wave(f313), 'std', 0, 0, 0, 5))
check('RX a 313 B information field (331 B frame) is dropped: KISS 5 wants 1024', got == [], 'got %d' % len(got))

# ---- KISS ACKMODE (G8BPQ): an ack only when the frame went on the air -----------
got, tones, tx = run_tnc([2048] * 9600 * 2, kiss(b'\x34\x12' + body, cmd=0x0C), wide=2)
check('KISS ACKMODE: a frame not sent (narrower VFO) gets no ack', tx == [] and other == [],
      'other %s' % other)
q = build('N0CALL-7', dst='APZK1', info='>' + 'x' * 299)[:-2]
got, tones, tx = run_tnc([2048] * 9600 * 3, b''.join(kiss(q) for _ in range(3)) + kiss(b'\x34\x12' + q, cmd=0x0C))
frames, _ = on_air(tones, tx) if tx else ([], 0)
check('KISS ACKMODE: a frame the full queue drops gets no ack', len(frames) == 3 and other == [],
      'frames %d, other %s' % (len(frames), other))

# ---- KISS §6: the draw when the channel clears, one try per SLOTTIME -------------
got, tones, tx = run_tnc([2048] * 9600 * 3, kiss(body), sql=1, sqlclose=1.0)
t0 = tx[0] / 48e6 if tx else 99.0
check('KISS the carrier drops at 1 s: the draw happens at the next 50 ms slot',
      len(tx) == 2 and 0.95 <= t0 <= 1.25, 'key-up at %.3f s' % t0)
def keyup_at(rnd, slot=5):
    host = kiss(bytes([1]), cmd=2) + kiss(bytes([slot]), cmd=3) + kiss(body)
    got, tones, tx, _ = tx_case(host, idle_s=3.0, rnd=rnd)
    return tx[0] / 48e6 if tx else 99.0
first, third = keyup_at([0]), keyup_at([255, 255, 0])
check('KISS a failed draw waits one SLOTTIME: 3 draws, the 3rd sends',
      first < 0.12 and 0.10 <= third <= 0.30, 'first %.3f s, third %.3f s' % (first, third))
got, tones, tx, _ = tx_case(kiss(bytes([1]), cmd=2) + kiss(body), idle_s=3.0, rnd=[255])
check('KISS P 1 with a draw of 255: nothing in 3 s', tx == [], 'key-ups %d' % (len(tx) // 2))

# ---- the queue: a MAXFRAME 4 window of 256-octet frames does not fit -----------
win = [build('N0CALL-%d' % k, dst='APZK1', info='>' + 'w' * 255) for k in range(1, 5)]
got, tones, tx, _ = tx_case(b''.join(kiss(f[:-2]) for f in win))
frames, _ = on_air(tones, tx)
check('queue limit: MAXFRAME 4 of 256-octet frames -> 3 sent, the 4th lost (1 KiB queue)',
      len(frames) == 3 and screen.get(1, '').split()[2:] == ['LOS', '1'],
      'frames %d, line 1 %r' % (len(frames), screen.get(1)))

# ---- the USB port's ring: a burst it cannot hold is reported, and counted ------
# The port drops bytes a burst over its 256-byte ring leaves behind (here: the
# host writes while the TNC transmits, and the TNC does not read USB then) and
# reports it once, APP_SERIAL_LOST; the app must count it as lost, or a cut
# frame vanishes uncounted.
one = build('N0CALL-1', dst='APZK1', info='>one')[:-2]              # about 1 s on air
late_burst = b''.join(kiss(build('N0CALL-%d' % k, dst='APZK1', info='>' + 'y' * 148)[:-2])
                     for k in range(2, 5))                          # 513 B, over the ring
got, tones, tx = run_tnc([2048] * 9600 * 4, kiss(one) + late_burst, ring=1,
                         late=(len(late_burst), 0.1))
check('USB ring lap during a key-up: counted as lost (APP_SERIAL_LOST)',
      lapped[0] and screen.get(1, '').split()[2:] == ['LOS', '1'],
      'lapped %s, line 1 %r' % (lapped[0], screen.get(1)))
got, tones, tx = run_tnc([2048] * 9600 * 6, kiss(one) + late_burst, ring=2,
                         late=(len(late_burst), 0.1))
sent = [f for k in range(0, len(tx), 2) for f in on_air(tones[[t for t, _ in tones].index(next(t for t, _ in tones if t >= tx[k])):], tx[k:])[0]] if tx else []
check('USB host writing during a key-up, the port holding it: nothing lost, all 4 frames sent',
      not lapped[0] and [f[:-2] for f in sent] == [one] + [build('N0CALL-%d' % k, dst='APZK1', info='>' + 'y' * 148)[:-2] for k in range(2, 5)],
      'lapped %s, frames %d' % (lapped[0], len(sent)))

# ---- RX while frames go to the host: back-to-back frames survive ---------------
# A peer sends its window in one key-up: frames 1, 2 or 3 flags apart (one flag
# can be shared: the closing flag of one frame opens the next). The app hands a
# decoded frame to USB and redraws outside the sampling loop; the samples due
# meanwhile are lost (TIMEADC: the ADC by time, as on the radio), so neither may
# happen while a frame comes in. Costs measured on a UV-K1: a USB write
# 120 us (90-180), a whole draw() 15 ms, a key scan 180 us, a BK4819 register
# read about 65 us (a housekeeping pass: 0.3 ms, three samples). Each burst at 4 phases of the 50 ms
# housekeeping slot (the audio 0, 12.5, 25, 37.5 ms later), squelch closed and
# open (the open squelch is the carrier: SQL > 0 on the air), and with a
# preamble of 150 and of 60 flags (1 s, 0.4 s: where the 3 s BUSY_MAX pass falls).
def burst_audio(frames, lead=150, gap=2, tail=3, dev=3000.0):
    bits = []
    for i, f in enumerate(frames):
        bits += hdlc_bits(f, lead=lead if i == 0 else 0, tail=gap if i < len(frames) - 1 else tail)
    tones = nrzi_tones(bits)
    spb = FS_SIM / 1200.0; out, ph = [0.0] * int(0.1 * FS_SIM), 0.0
    for i in range(int(len(tones) * spb)):
        ph += tones[int(i / spb)] / FS_SIM; out.append(dev * math.sin(2 * math.pi * ph))
    return channel(out, 'std', 0, 0, 0, 7)
def burst_frames(n, length):
    path = ['WIDE%d-1' % (k % 7 + 1) for k in range(8)] if length > 272 else []
    head = 16 + 7 * len(path)
    return [build('N0CALL-%d' % (i + 1), dst='APZK1', path=path,
                  info=('>b%d ' % i + 'x' * 400)[:length - head]) for i in range(n)]
# The shapes: AX.25 longest (8 digipeaters, 256 info), 3 x PACLEN 200, 4 x PACLEN
# 128 (16 + 128), 4 x PACLEN 255 (the bursts of a MAXFRAME 4 peer), 7 x PACLEN
# 128 (a MAXFRAME 7 window, about 7 s), short frames.
for n, length in ((2, 328), (3, 328), (2, 200), (3, 216), (4, 144), (4, 271), (7, 144), (3, 56)):
    fr = burst_frames(n, length)
    res = []
    for lead, gap in ((150, 1), (150, 2), (150, 3), (60, 1), (60, 2), (60, 3)):
        adc = burst_audio(fr, lead=lead, gap=gap)
        for sqlv in (None, 1):
            for shift in (0, 120, 240, 360):
                got, _, _ = run_tnc([2048] * shift + adc, sql=sqlv, timed=(120, 15))
                res.append(''.join('+' if f[:-2] in got else '-' for f in fr))
    check('RX %d x %d B back to back, frames handed over and the screen drawn meanwhile: all come back '
          '(1-3 flags between, preamble 1 / 0.4 s, 4 slot phases, squelch closed / open)' % (n, length),
          all('-' not in r for r in res), '%d of %d runs lost frames: %s' % (sum('-' in r for r in res), len(res), ' '.join(res)))
# The largest window: 7 frames (AX.25 modulo 8) of AX.25's longest, about
# 16 s in one key-up; 1 and 3 flags between, 2 slot phases, squelch closed
# and open (the long run keeps the matrix small).
fr = burst_frames(7, 328)
res = []
for gap in (1, 3):
    adc = burst_audio(fr, lead=60, gap=gap)
    for sqlv in (None, 1):
        for shift in (0, 240):
            got, _, _ = run_tnc([2048] * shift + adc, sql=sqlv, timed=(120, 15))
            res.append(''.join('+' if f[:-2] in got else '-' for f in fr))
check('RX 7 x 328 B (the largest modulo-8 window, 16 s) back to back: all come back '
      '(1 and 3 flags between, 2 slot phases, squelch closed / open)',
      all('-' not in r for r in res), '%d of %d runs lost frames: %s' % (sum('-' in r for r in res), len(res), ' '.join(res)))

# The host stops reading (a phone app in the background, a laptop asleep):
# each write waits the port's 50 ms timeout and fails. A frame handed over
# then is lost, and so is the next one when the 50 ms fall inside it; once the
# host reads again, frames come back, none garbled, and the app runs on.
# 4 x 144 B (1 s each), the host away from 0.3 to 2.0 s; and away for good.
fr = burst_frames(4, 144)
adc = burst_audio(fr, lead=60, gap=1) + [2048] * 9600
res, garbled = [], 0
for shift in (0, 120, 240, 360):
    got, _, _ = run_tnc([2048] * shift + adc, timed=(120, 15), env_x={'HOSTOFF': '0.3,2.0'})
    garbled += sum(g not in [f[:-2] for f in fr] for g in got)
    res.append(''.join('+' if f[:-2] in got else '-' for f in fr))
check('RX with the host not reading from 0.3 to 2.0 s: the frames after it come back, none garbled '
      '(4 x 144 B, 4 slot phases)', all(r.endswith('++') for r in res) and not garbled,
      '%s, %d garbled' % (' '.join(res), garbled))
got, _, _ = run_tnc(adc, timed=(120, 15), env_x={'HOSTOFF': '0.3,100'})
check('RX with the host never reading: nothing out, the app runs on to its EXIT', got == [],
      repr(got))

# The host writes while frames come in (F3): any KISS host writes when it has
# a frame (a LinBPQ window, an RR, a beacon); the TNC's channel access is for
# the air. Parsing costs about 3 us a byte on the radio (READ=0,3000), and the
# USB interrupt about 0.1 ms a 64-byte packet (PKTUS=120), so the app reads
# 8 bytes a sample, the port holding the host back meanwhile (RING=2). A 3 x 328 B window written at 7 moments of an incoming 3 x 328 B
# burst (preamble, inside each frame, after), 4 slot phases: every received
# frame comes back and the window goes out whole after the burst.
fr = burst_frames(3, 328)
adc = burst_audio(fr, lead=60, gap=1) + [2048] * 9600 * 4
win = [build('N0CALL-%d' % k, dst='APZK1', info='>' + ('w%d' % k) * 120) for k in range(1, 4)]
data = b''.join(kiss(f[:-2]) for f in win)
res = []
for t in (0.7, 1.2, 1.9, 2.75, 3.5, 5.0, 6.0):
    for shift in (0, 120, 240, 360):
        got, tones, tx = run_tnc([2048] * shift + adc, data, ring=2, late=(len(data), t), timed=(120, 15), env_x={'READ': '0,3000', 'PKTUS': '120'})
        sent, _ = on_air(tones, tx) if tx else ([], 0)
        res.append(''.join('+' if f[:-2] in got else '-' for f in fr) + ('' if sent == win and not lapped[0] else '/tx%d' % len(sent)))
check('RX 3 x 328 B with the host writing a 3 x 328 B window meanwhile (7 moments, 4 slot phases): '
      'all received frames come back, the window goes out whole', all(r == '+++' for r in res),
      '%d of %d runs failed: %s' % (sum(r != '+++' for r in res), len(res), ' '.join(res)))

# Inter-frame time fill (AX.25 3.11): a sender keeps the transmitter on with
# flags while its next frame is not ready. AX.25 sets no upper bound; real
# senders fill for milliseconds. 8, 32 and 150 flags (up to 1 s) between,
# short and long frames.
for n, length in ((3, 56), (2, 328)):
    fr = burst_frames(n, length)
    res = []
    for gap in (8, 32, 150):
        adc = burst_audio(fr, lead=60, gap=gap)
        for sqlv in (None, 1):
            for shift in (0, 120, 240, 360):
                got, _, _ = run_tnc([2048] * shift + adc, sql=sqlv, timed=(120, 15))
                res.append(''.join('+' if f[:-2] in got else '-' for f in fr))
    check('RX %d x %d B with 8, 32 and 150 flags of time fill between: all come back '
          '(4 slot phases, squelch closed / open)' % (n, length),
          all('-' not in r for r in res), '%d of %d runs lost frames: %s' % (sum('-' in r for r in res), len(res), ' '.join(res)))

print('ALL PASS' if ok else 'SOME FAILED')
sys.exit(0 if ok else 1)
