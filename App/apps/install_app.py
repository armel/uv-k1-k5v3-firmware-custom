#!/usr/bin/env python3
# Install an overlay-app blob (.app) in the radio's app pool over its USB
# serial port, the way UV-Studio does.
#
#   ./install_app.py PORT ../../build/Apps/Spectrum.app          # any free slot
#   ./install_app.py PORT ../../build/Apps/Spectrum.app --slot 3 --verify
#   ./install_app.py PORT --info 3                               # what a slot holds
#   ./install_app.py PORT --list                                 # every app, the pool's use
#   ./install_app.py PORT --remove 3                             # free a slot and its pages
#
# PORT is the radio's USB serial port (/dev/cu.usbmodem*, /dev/ttyACM*, COMn).
# The pool (app_overlay.h) is 192 pages of 4 KiB: slot n is the app whose
# header is page n (0 to 95); its code, the assets past its header page and
# its record log take further pages, anywhere, which its page map lists. This
# tool picks them: the pages no app holds, past the slots first, so that the
# header pages stay free for more apps. The Apps menu lists the apps in their
# logical order (APP_ORDER_OFFSET), not by slot: the firmware gives a new app
# the next position when its install is validated (0x0736). An update keeps
# the app's slot, settings and position (an app of the same name, unless
# --slot says otherwise).
#
# The sequence is UV-Studio's (App/app/uart.c, the 0x073x family): the 0x0514
# handshake latches a session timestamp that every erase and write repeats;
# 0x0732 erases the slot's header page (keeping its saved config), then, once
# the map is written, the pages it lists (flag 2: this tool alone keeps the
# apps' pages apart, the firmware does not check them); 0x0734 writes
# at logical offsets in 128-byte chunks: the map, the code at 0x1000, the
# assets at 0x100 then past the code, and the 64-byte header last, so an
# interrupted install never validates; 0x0736 validates the header. The loader
# checks the map and the CRCs at launch; --verify reads the app back first
# (0x0760). Needs pyserial (pip install pyserial).
import argparse, os, struct, sys, time, zlib

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pack_app as pa   # the blob constants, read from the firmware's own headers

HDR_SIZE      = 64
CODE_OFFSET   = pa.cdefine("app_overlay.h", "APP_CODE_OFFSET")
ASSET_OFFSET  = pa.cdefine("app_overlay.h", "APP_ASSET_OFFSET")
MAP_OFFSET    = pa.cdefine("app_overlay.h", "APP_MAP_OFFSET")
READ_MAX      = pa.cdefine("app_overlay.h", "APP_SLOT_READ_MAX")
LOG_MASK      = pa.cdefine("app_overlay.h", "APP_FLAG_LOG_MASK")
POOL_PAGES    = pa.cdefine("app_overlay.h", "APP_POOL_PAGES")
SLOTS         = pa.cdefine("app_overlay.h", "APP_SLOT_COUNT")
MAP_MAX       = pa.cdefine("app_overlay.h", "APP_MAP_MAX")
CHUNK         = 128     # UV-Studio's APP_WRITE_CHUNK: the command stays in the 256 B ring

# app_status_t (app_overlay.h), in order.
STATUS = ["OK", "slot out of range", "no app", "ABI/API level mismatch",
          "not committed", "size out of range", "CRC mismatch",
          "overlay VMA mismatch", "timestamp refused", "capability missing",
          "hand-off chain aborted"]
INCOMPATIBLE = {3, 7, 9}  # installed and listed, but this firmware will not run it

MSG_DEV_INFO, MSG_DEV_INFO_RESP = 0x0514, 0x0515
MSG_INFO,     MSG_INFO_RESP     = 0x0730, 0x0731
MSG_ERASE,    MSG_ERASE_RESP    = 0x0732, 0x0733
MSG_WRITE,    MSG_WRITE_RESP    = 0x0734, 0x0735
MSG_VALIDATE, MSG_VALIDATE_RESP = 0x0736, 0x0737
MSG_READ,     MSG_READ_RESP     = 0x0760, 0x0761
ERASE_KEEP, ERASE_REPLACE, ERASE_PAGES = 0, 1, 2   # 0x0732 Data[1]

OBFUS = bytes.fromhex("166c14e62e910d402135d5401303e980")


def status_text(st: int) -> str:
    return STATUS[st] if st < len(STATUS) else f"status {st}"


def crc16(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else crc << 1
            crc &= 0xFFFF
    return crc


def xor(data: bytes) -> bytes:
    return bytes(b ^ OBFUS[i % 16] for i, b in enumerate(data))


def make_packet(msg_id: int, data: bytes) -> bytes:
    body = struct.pack("<HH", msg_id, len(data)) + data
    if len(body) & 1:
        body += b"\x00"                 # padded to a whole half-word, as UV-Studio does
    body += struct.pack("<H", crc16(body))
    return struct.pack("<HH", 0xCDAB, len(body) - 2) + xor(body) + b"\xdc\xba"


def fetch(buf: bytearray):
    """Next (msg_id, data) frame in buf, consumed; None while incomplete."""
    while True:
        start = buf.find(b"\xab\xcd")
        if start < 0:
            del buf[:-1 if buf.endswith(b"\xab") else len(buf)]
            return None
        del buf[:start]
        if len(buf) < 8:
            return None
        size = buf[2] | buf[3] << 8
        if len(buf) < size + 8:
            return None
        if buf[size + 6:size + 8] != b"\xdc\xba":
            del buf[:2]                 # a false start: look further
            continue
        body = xor(bytes(buf[4:size + 4]))  # the device's CRC is a marker, not checked
        del buf[:size + 8]
        if len(body) < 4:
            continue
        msg_id, length = struct.unpack_from("<HH", body)
        return msg_id, body[4:4 + length]


class Radio:
    def __init__(self, port: str):
        import serial                   # pyserial
        self.ser = serial.Serial(port, 38400, timeout=0.02)
        self.rx = bytearray()
        self.ts = 0

    def command(self, msg_id: int, data: bytes, resp_id: int, timeout: float) -> bytes:
        self.ser.reset_input_buffer()
        self.rx.clear()
        self.ser.write(make_packet(msg_id, data))
        self.ser.flush()
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.rx += self.ser.read(256)
            while (msg := fetch(self.rx)) is not None:
                if msg[0] == resp_id:
                    return msg[1]
        raise TimeoutError(f"no reply 0x{resp_id:04x} to 0x{msg_id:04x}")

    def hello(self) -> str:
        self.ts = int(time.time() * 1000) & 0xFFFFFFFF
        data = self.command(MSG_DEV_INFO, struct.pack("<I", self.ts), MSG_DEV_INFO_RESP, 5.0)
        return data[:16].split(b"\x00")[0].decode("ascii", "replace")

    def info(self, slot: int):
        data = self.command(MSG_INFO, bytes([slot]), MSG_INFO_RESP, 3.0)
        return data[1], data[2:2 + HDR_SIZE]

    def erase(self, slot: int, flags: int = ERASE_KEEP) -> int:
        data = self.command(MSG_ERASE, struct.pack("<BBI", slot, flags, self.ts), MSG_ERASE_RESP, 30.0)
        return data[1]

    def write(self, slot: int, offset: int, chunk: bytes) -> int:
        data = struct.pack("<BxIHI", slot, offset, len(chunk), self.ts) + chunk
        for attempt in range(5):
            try:
                return self.command(MSG_WRITE, data, MSG_WRITE_RESP, 1.5)[1]
            except TimeoutError:
                if attempt == 4:
                    raise
                time.sleep(0.06)
        return 0xFF

    def validate(self, slot: int) -> int:
        return self.command(MSG_VALIDATE, bytes([slot]), MSG_VALIDATE_RESP, 20.0)[1]

    def read(self, slot: int, offset: int, length: int) -> bytes:
        data = self.command(MSG_READ, struct.pack("<BxIHI", slot, offset, length, self.ts),
                            MSG_READ_RESP, 3.0)
        if data[1] != 0:
            raise IOError(f"read slot {slot} +0x{offset:x}: {status_text(data[1])}")
        return data[8:8 + length]


def describe(hdr: bytes) -> str:
    code_size, flags = struct.unpack_from("<I", hdr, 8)[0], struct.unpack_from("<H", hdr, 18)[0]
    name = hdr[20:36].split(b"\x00")[0].decode("ascii", "replace")
    ver = hdr[36:52].split(b"\x00")[0].decode("ascii", "replace")
    paged = ", paged" if flags & pa.FLAG_PAGED else ""
    log = (flags & LOG_MASK) >> pa.FLAG_LOG_SHIFT
    return f"{name} {ver} ({code_size} B code{paged}" + (f", log {log * 4} KiB" if log else "") + ")"


def needs(hdr: bytes) -> int:
    """Sectors past the header page a header asks for: the map's count."""
    code_size, flags = struct.unpack_from("<I", hdr, 8)[0], struct.unpack_from("<H", hdr, 18)[0]
    asset_size = struct.unpack_from("<H", hdr, 60)[0]
    return sum(pa.storage(code_size, asset_size, (flags & LOG_MASK) >> pa.FLAG_LOG_SHIFT))


def make_map(pages: list) -> bytes:
    """app_map_t: CRC (low 16 bits of the CRC-32 over count, reserved, pages),
    count, reserved, pages."""
    body = struct.pack(f"<BB{len(pages)}H", len(pages), 0, *pages)
    return struct.pack("<H", zlib.crc32(body) & 0xFFFF) + body


def read_map(radio: "Radio", slot: int):
    """The pages a slot's map lists, or None when its map is not valid."""
    size = 4 + 2 * MAP_MAX
    raw = b"".join(radio.read(slot, MAP_OFFSET + off, min(READ_MAX, size - off))
                   for off in range(0, size, READ_MAX))
    crc, count = struct.unpack_from("<HB", raw)
    if count > MAP_MAX or zlib.crc32(raw[2:4 + 2 * count]) & 0xFFFF != crc:
        return None
    return list(struct.unpack_from(f"<{count}H", raw, 4))


def scan(radio: "Radio"):
    """Every app: {slot: (header, pages or None)}, the firmware's own rule
    (app_overlay.c APP_SlotInfo): the magic and this header version."""
    apps = {}
    for slot in range(SLOTS):
        st, hdr = radio.info(slot)
        if hdr[:4] == pa.MAGIC and struct.unpack_from("<H", hdr, 4)[0] == pa.HDR_VERSION:
            apps[slot] = (hdr, read_map(radio, slot))
    return apps


def split_blob(blob: bytes):
    if len(blob) < HDR_SIZE or blob[:4] != pa.MAGIC:
        sys.exit("not an overlay-app blob (no FAP1 header)")
    if struct.unpack_from("<H", blob, 4)[0] != pa.HDR_VERSION:
        sys.exit("blob packed for another header version: rebuild it")
    code_size = struct.unpack_from("<I", blob, 8)[0]
    asset_size = struct.unpack_from("<H", blob, 60)[0]
    code = blob[HDR_SIZE:HDR_SIZE + code_size]
    assets = blob[HDR_SIZE + code_size:]
    if not code or len(code) != code_size or len(assets) != asset_size:
        sys.exit("blob sizes do not match its header")
    return blob[:HDR_SIZE], code, assets


def write_span(radio: "Radio", slot: int, base: int, data: bytes, progress):
    for off in range(0, len(data), CHUNK):
        chunk = data[off:off + CHUNK]
        st = radio.write(slot, base + off, chunk)
        if st:
            sys.exit(f"write +0x{base + off:x}: {status_text(st)}")
        progress(len(chunk))


def main():
    ap = argparse.ArgumentParser(description="Install a .app blob in the app pool over USB serial.")
    ap.add_argument("port", help="the radio's serial port")
    ap.add_argument("app", nargs="?", help=".app blob to install")
    ap.add_argument("--slot", type=int,
                    help="slot (header page) to install in; default: the app's own, else the first free")
    ap.add_argument("--force", action="store_true", help="replace another app in the slot")
    ap.add_argument("--verify", action="store_true", help="read the app back before validating")
    ap.add_argument("--info", type=int, metavar="SLOT", help="show what a slot holds and exit")
    ap.add_argument("--list", action="store_true", help="list the apps and the pool's use, and exit")
    ap.add_argument("--remove", type=int, metavar="SLOT", help="remove the app in a slot, and exit")
    args = ap.parse_args()
    if not (args.app or args.info is not None or args.list or args.remove is not None):
        ap.error("give a .app blob, or --info SLOT, --list or --remove SLOT")

    if args.app:
        header, code, assets = split_blob(open(args.app, "rb").read())

    radio = Radio(args.port)
    print(f"radio: {radio.hello()}")

    if args.info is not None:
        st, hdr = radio.info(args.info)
        print(f"slot {args.info}: {status_text(st)}"
              + (f", {describe(hdr)}" if hdr[:4] == pa.MAGIC else ""))
        if st == 0:
            pages = read_map(radio, args.info)
            print(f"  pages: {pages}" if pages is not None else "  page map: not valid")
        return

    apps = scan(radio)
    if args.list:
        used = 0
        for slot, (hdr, pages) in sorted(apps.items()):
            used += 1 + len(pages or [])
            print(f"slot {slot:3d}: {describe(hdr)}, "
                  + (f"{1 + len(pages)} pages" if pages is not None else "page map not valid"))
        print(f"{len(apps)} apps, {used} of {POOL_PAGES} pages used "
              f"({used * 4} of {POOL_PAGES * 4} KiB)")
        return

    if args.remove is not None:
        if args.remove not in apps:
            sys.exit(f"slot {args.remove} holds no app")
        st = radio.erase(args.remove, ERASE_REPLACE)
        if st:
            sys.exit(f"erase: {status_text(st)}")
        print(f"removed {describe(apps[args.remove][0])} from slot {args.remove}")
        return

    # The slot: as asked, else the app's own (an update), else the first free
    # header page no app's map lists.
    taken = set(apps)
    for _hdr, pages in apps.values():
        taken.update(pages or [])
    slot = args.slot
    if slot is None:
        slot = next((s for s, (hdr, _p) in sorted(apps.items()) if hdr[20:36] == header[20:36]), None)
    if slot is None:
        slot = next((s for s in range(SLOTS) if s not in taken), None)
        if slot is None:
            sys.exit("no free slot: every header page is in use")
    if not 0 <= slot < SLOTS:
        sys.exit(f"slot {slot}: 0 to {SLOTS - 1}")
    old = apps.get(slot)
    if old and old[0][20:36] != header[20:36] and not args.force:
        sys.exit(f"slot {slot} holds {describe(old[0])}: --force to replace it")
    if not old and slot in taken:
        sys.exit(f"page {slot} holds part of another app: choose another slot")

    # The pages: those of the app it replaces are free again; past the slots
    # first, then the free header pages from the last one down.
    if old:
        taken.difference_update([slot] + (old[1] or []))
    taken.add(slot)
    count = needs(header)
    order = list(range(SLOTS, POOL_PAGES)) + list(range(SLOTS - 1, -1, -1))
    pages = [p for p in order if p not in taken][:count]
    if len(pages) < count:
        sys.exit(f"{1 + count} pages needed, {1 + len(pages)} free: remove an app first")

    print(f"installing {describe(header)} in slot {slot}: {1 + count} pages "
          f"(header {slot}, then {pages})")
    st = radio.erase(slot, ERASE_KEEP)
    if st:
        sys.exit(f"erase: {status_text(st)}")
    write_span(radio, slot, MAP_OFFSET, make_map(pages), lambda n: None)
    st = radio.erase(slot, ERASE_PAGES)
    if st == 5:
        # The map just written is valid: a firmware of the fixed slots knows
        # no flag 2 (it erased the slot, nothing more).
        sys.exit("erase the pages: refused. A firmware without the app pool? "
                 "Flash a firmware with it first")
    if st:
        sys.exit(f"erase the pages: {status_text(st)}")

    n_code = pa.sectors(len(code))
    parts = [(code, CODE_OFFSET), (assets[:pa.ASSET_MAX], ASSET_OFFSET),
             (assets[pa.ASSET_MAX:], (1 + n_code) * pa.SECTOR_SIZE)]
    total, done = len(code) + len(assets), [0]

    def progress(n):
        done[0] += n
        print(f"\r  {done[0] * 100 // total:3d}%  {done[0]}/{total} B", end="", flush=True)

    for part, base in parts:
        write_span(radio, slot, base, part, progress)
    print()

    if args.verify:
        for part, base in parts:
            back = b"".join(radio.read(slot, base + off, min(READ_MAX, len(part) - off))
                            for off in range(0, len(part), READ_MAX))
            if back != part:
                bad = next(i for i, (a, b) in enumerate(zip(back, part)) if a != b)
                sys.exit(f"verify: slot {slot} +0x{base + bad:x} differs")
        print("  read back: identical")

    # The header last: it carries the committed state, so a partial install never validates.
    st = radio.write(slot, 0, header)
    if st:
        sys.exit(f"header: {status_text(st)}")
    st = radio.validate(slot)
    if st == 0:
        print(f"installed in slot {slot}")
    elif st in INCOMPATIBLE:
        print(f"installed, but this firmware refuses it: {status_text(st)}")
    else:
        sys.exit(f"validate: {status_text(st)}")


if __name__ == "__main__":
    main()
