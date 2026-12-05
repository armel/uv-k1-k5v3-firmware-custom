#!/usr/bin/env python3
"""Mac 当手机，走一遍 app 过境自动接收用的命令（明文帧，要 M50）：开推流 → 调频 + 静噪全开 → 推流中小步调频 → 0x07D2 恢复。
  python3 tools/k10_sat_test.py [输出.wav]     在有蓝牙权限的终端里跑；只改电台内存"""
import asyncio, struct, sys, time, wave
from bleak import BleakClient, BleakScanner
from k10_audio_rec import Rx, WR, NT, crc

def plain(mid, d): p = struct.pack("<HH", mid, len(d)) + d; return b"\xab\xcd" + struct.pack("<H", len(p)) + p + struct.pack("<H", crc(p)) + b"\xdc\xba"
class R(Rx):
    raw = None
    def __call__(self, c, d):
        d = bytes(d)
        if not (len(d) == 182 and d[0] >= 0xC0): self.plain = getattr(self, "plain", b"") + d
        super().__call__(c, d)
    def got(self, mid):                              # 明文回答
        i = self.plain.find(struct.pack("<H", mid)) if hasattr(self, "plain") else -1
        return self.plain[i + 4:i + 14] if i >= 4 and self.plain[i - 4:i - 2] == b"\xab\xcd" else None
    def status(self, p):
        if p[:2] == b"\xe2\x07": self.st = struct.unpack_from("<BBhIHH", p, 4); self.log.append((time.monotonic(),) + self.st)

async def main():
    d = await BleakScanner.find_device_by_filter(lambda d, a: (a.local_name or d.name or "").startswith("UV-K10"), timeout=15)
    if not d: raise SystemExit("没扫到 UV-K10")
    rx = R(); rx.log = []
    async with BleakClient(d) as c:
        await c.start_notify(NT, rx); await asyncio.sleep(1.5)
        async def ask(mid, body, rep, t=3):
            rx.plain = b""; await c.write_gatt_char(WR, plain(mid, body), response=True); t0 = time.monotonic()
            while time.monotonic() - t0 < t:
                await asyncio.sleep(0.02)
                if (r := rx.got(rep)) is not None: return r, (time.monotonic() - t0) * 1000
            return None, t * 1000
        tune = lambda hz, sql, noack=0: struct.pack("<IIHHBBBB", hz, 0, 0, 0, noack | (sql + 1) << 4, 0xFF, 0, 0)
        r, ms = await ask(0x07E0, b"\x01\x00", 0x07E1); print("明文开推流 0x07E1:", r and r[:8].hex(" "), "%.0f ms" % ms)
        if not r or r[0]: raise SystemExit("没开起来")
        await asyncio.sleep(2); before = rx.st; print("原来: 静噪%s %.5f MHz" % ("开" if before[0] & 1 else "关", before[3] / 1e5)); n0 = len(rx.f)
        r, ms = await ask(0x07D0, tune(437_560_000, 0), 0x07D1); print("调到 437.560 + 静噪全开 0x07D1:", r and r[:1].hex(), "%.0f ms" % ms)
        await asyncio.sleep(3); print("  之后: 静噪%s %.5f MHz %d dBm" % ("开" if rx.st[0] & 1 else "关", rx.st[3] / 1e5, rx.st[2])); rx.f.clear(); rx.log.clear()
        t0 = time.monotonic(); k = 0; marks = []
        while time.monotonic() - t0 < 60:
            await asyncio.sleep(2); k += 1; hz = 437_560_000 - k * 600
            await c.write_gatt_char(WR, plain(0x07D0, tune(hz, 0, 1)), response=True); marks.append(time.monotonic())
            await ask(0x02CF, bytes(4), 0x02D0, 1)           # app 同时在轮询信号强度
        f = list(rx.f); want = hz // 10
        print("60 秒里小步调频 %d 次，最后状态 %.5f MHz（应为 %.5f），状态 %d 条，静噪全程%s" % (k, rx.st[3] / 1e5, want / 1e5, len(rx.log), "开" if all(x[1] & 1 for x in rx.log) else "有关过"))
        r, ms = await ask(0x07D2, b"", 0x07D3, 5); print("0x07D2 恢复:", "有回答 %.0f ms" % ms if r is not None else "没回答")
        await asyncio.sleep(3); print("  恢复后: 静噪%s %.5f MHz" % ("开" if rx.st[0] & 1 else "关", rx.st[3] / 1e5))
        r, _ = await ask(0x07E0, b"\x00\x00", 0x07E1); print("关推流:", r and r[:1].hex())
    lost = rep = 0; pcm = bytearray(); prev = None
    for t, no, b in f:
        g = 1 if prev is None else (no - prev) & 0x3FFF
        if g == 0 or g > 8192: rep += 1; continue
        lost += g - 1; pcm += bytes(240 * (g - 1)); prev = no
        for i in range(0, 180, 3):
            x, y = b[i] | (b[i + 1] & 15) << 8, b[i + 1] >> 4 | b[i + 2] << 4; pcm += struct.pack("<hh", (x - 2048) * 16, (y - 2048) * 16)
    print("音频 %d 帧（%.1f s），缺 %d，重 %d，通知最长间隔 %.0f ms，电台丢弃 %d" % (len(f), len(f) * .015, lost, rep, 1000 * max(b[0] - a[0] for a, b in zip(f, f[1:])), rx.st[5]))
    out = sys.argv[1] if len(sys.argv) > 1 else "k10_sat_test.wav"
    with wave.open(out, "wb") as w: w.setnchannels(1); w.setsampwidth(2); w.setframerate(8001); w.writeframes(pcm)
    print("调频时刻(秒):", [round(m - f[0][0], 2) for m in marks][:40])
asyncio.run(main())
