#!/usr/bin/env python3
"""K10 蓝牙接收音频录音：8 kHz / 12 bit 不压缩 -> WAV。要电台固件 M46 以上、模块自制固件 r5 以上，菜单里 BLE 打开。
  python3 tools/k10_audio_rec.py [秒数] [输出.wav]
在有蓝牙权限的终端里跑。静噪关着的时间补静音。协议见 App/app/k10_stream.c 开头。"""
import asyncio, signal, struct, sys, time, wave
from bleak import BleakClient, BleakScanner

WR, NT = "0000fff2-0000-1000-8000-00805f9b34fb", "0000fff3-0000-1000-8000-00805f9b34fb"
MOD = ["FM", "AM", "USB"]


def crc(b):
    c = 0xFFFF
    for x in b:
        c ^= x
        for _ in range(8): c = c >> 1 ^ 0x8408 if c & 1 else c >> 1
    return c ^ 0xFFFF
KEY = bytes.fromhex("166c14e62e910d402135d5401303e980")
def xor(b): return bytes(x ^ KEY[i % 16] for i, x in enumerate(b))
def frame(mid, d):
    """手机 -> 电台：K5 格式，内容和 CRC-XMODEM 一起异或。"""
    p = struct.pack("<HH", mid, len(d)) + d; p += bytes(len(p) % 2); c = 0
    for x in p:
        c ^= x << 8
        for _ in range(8): c = (c << 1 ^ 0x1021 if c & 0x8000 else c << 1) & 0xFFFF
    return b"\xab\xcd" + struct.pack("<H", len(p)) + xor(p + struct.pack("<H", c)) + b"\xdc\xba"


class Rx:
    def __init__(self): self.f = []; self.buf = b""; self.msg = []; self.last = None; self.ts = 0
    def __call__(self, _, d):
        d = bytes(d)
        if len(d) == 182 and d[0] >= 0xC0: self.f.append((time.monotonic(), (d[0] & 63) << 8 | d[1], d[2:])); return
        self.buf += d
        while (i := self.buf.find(b"\xab\xcd")) >= 0 and len(self.buf) >= i + 4:
            n = struct.unpack_from("<H", self.buf, i + 2)[0]
            if n > 300: self.buf = self.buf[i + 2:]; continue
            if len(self.buf) < i + n + 8: break
            p = self.buf[i + 4:i + 4 + n]
            good = crc(p) == struct.unpack_from("<H", self.buf, i + 4 + n)[0]
            if p[:2] != b"\xe2\x07": p = xor(p)      # 回答是异或过的，主动发的 0x07E2 是明文；外层 CRC 都不异或
            if good: self.msg.append(p); self.status(p)
            self.buf = self.buf[i + n + 8:]
    def status(self, p):
        if p[:2] == b"\xe2\x07":
            fl, mod, dbm, fr, no, dr = struct.unpack_from("<BBhIHH", p, 4); t = time.monotonic()
            if fl == self.last and t - self.ts < 10: return      # 只在静噪变化时和每 10 秒打印
            self.last, self.ts = fl, t
            print(time.strftime("%H:%M:%S"), "%s %.5f MHz %s %d dBm 帧号 %d 电台丢弃 %d" % ("静噪开" if fl & 1 else "静噪关", fr / 1e5, MOD[mod] if mod < 3 else mod, dbm, no, dr), flush=True)


async def main():
    secs = float(sys.argv[1]) if len(sys.argv) > 1 else 30
    out = sys.argv[2] if len(sys.argv) > 2 else time.strftime("k10_%Y%m%d_%H%M%S.wav")
    d = await BleakScanner.find_device_by_filter(lambda d, a: (a.local_name or d.name or "").startswith("UV-K10"), timeout=15)
    if not d: raise SystemExit("没扫到 UV-K10（电台 BLE 开了吗？）")
    rx = Rx()
    async with BleakClient(d) as c:
        print("已连接", d.name, "MTU", c.mtu_size); await c.start_notify(NT, rx); await asyncio.sleep(3)
        await c.write_gatt_char(WR, frame(0x07E0, b"\x01"), response=True); t0 = time.monotonic(); ok = None
        while time.monotonic() - t0 < 3 and ok is None:
            await asyncio.sleep(0.05); ok = next((p for p in rx.msg if p[:2] == b"\xe1\x07"), None)
        if ok is None: raise SystemExit("电台没回答 0x07E0（固件不是 M46 以上？）")
        st, spf, bits, rate = struct.unpack_from("<BBHI", ok, 4)
        if st: raise SystemExit({1: "模块不是自制固件，或没进快速模式", 2: "电台认为没连手机"}.get(st, st))
        t0 = time.monotonic(); print("开始：%.3f Hz %d bit，%g 秒" % (rate / 1000, bits, secs)); rx.f.clear()
        stop = asyncio.Event(); asyncio.get_running_loop().add_signal_handler(signal.SIGINT, stop.set)
        while time.monotonic() - t0 < secs and c.is_connected and not stop.is_set(): await asyncio.sleep(0.1)   # Ctrl-C、断开都照样存盘
        if c.is_connected: await c.write_gatt_char(WR, frame(0x07E0, b"\x00"), response=True); await asyncio.sleep(0.5)
        else: print("连接断了，保存已收到的")
    if not rx.f: raise SystemExit("一帧音频都没有（静噪一直没开？）")
    with open(out + ".raw", "wb") as r: r.write(b"".join(struct.pack("<dH", t, no) + b for t, no, b in rx.f))     # 原始帧：到达时间、帧号、180 B
    pcm = bytearray(); prev = None; lost = muted = rep = 0
    for t, no, b in rx.f:
        k = 1 if prev is None else (no - prev) & 0x3FFF
        if prev is not None and t - tp > 1: k = max(k + 0x4000 * round(((t - tp) / 0.015 - k) / 0x4000), 1)  # 帧号 245 s 一圈，停久了看到达时间
        elif k == 0 or k > 0x2000: rep += 1; continue
        tp = t
        if k > 1: (muted, lost) = (muted + k - 1, lost) if k > 25 else (muted, lost + k - 1); pcm += bytes(240 * (k - 1))
        prev = no
        for i in range(0, 180, 3):
            x, y = b[i] | (b[i + 1] & 15) << 8, b[i + 1] >> 4 | b[i + 2] << 4; pcm += struct.pack("<hh", (x - 2048) * 16, (y - 2048) * 16)
    with wave.open(out, "wb") as w: w.setnchannels(1); w.setsampwidth(2); w.setframerate(round(rate / 1000)); w.writeframes(pcm)
    s = struct.unpack("<%dh" % (len(pcm) // 2), pcm); dt = rx.f[-1][0] - rx.f[0][0]
    print("%s：%d 帧 %.1f s，%.2f KB/s，缺 %d 帧，静噪关补静音 %d 帧，重 %d，峰值 %.0f%%，通知最长间隔 %.0f ms" % (
        out, len(rx.f), len(pcm) / 2 / (rate / 1000), len(rx.f) * 182 / max(dt, 0.1) / 1000, lost, muted, rep, max(map(abs, s)) / 327.68, 1000 * max([b[0] - a[0] for a, b in zip(rx.f, rx.f[1:]) if b[0] - a[0] < 1] or [0])))

if __name__ == "__main__": asyncio.run(main())
