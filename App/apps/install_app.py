#!/usr/bin/env python3
# Install an overlay-app blob (.app) in one slot of the radio over its USB
# serial port, the way UV-Studio does, including the big slots (64-79): a
# paged app (APP_FLAG_PAGED, such as Spectrum) needs one, and an app that
# keeps a record log (APP_FLAG_BIG_SLOT) keeps it there.
#
#   ./install_app.py PORT ../../build/Apps/Spectrum.app             # slot 64
#   ./install_app.py PORT ../../build/Apps/Spectrum.app --slot 67 --verify
#   ./install_app.py PORT --info 64                                 # what a slot holds
#
# PORT is the radio's USB serial port (/dev/cu.usbmodem*, /dev/ttyACM*, COMn).
# Slots are the physical indexes, 0 to 79. The Apps menu lists the apps in
# their logical order (APP_ORDER_OFFSET), not by slot: the firmware gives a new
# app the next position when its install is validated (0x0736).
#
# The sequence is UV-Studio's (App/app/uart.c, the 0x073x family): the 0x0514
# handshake latches a session timestamp that every erase and write repeats;
# 0x0732 erases the slot (keeping its saved config); 0x0734 writes the code at
# slot+0x1000 and the assets at slot+0x100 in 128-byte chunks, then the
# 64-byte header last, so an interrupted install never validates; 0x0736
# validates the header. The loader checks the code CRC at launch; --verify
# reads the slot back first (0x0760). Needs pyserial (pip install pyserial).
import argparse, os, struct, sys, time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pack_app as pa   # the blob constants, read from the firmware's own headers

HDR_SIZE      = 64
CODE_OFFSET   = pa.cdefine("app_overlay.h", "APP_CODE_OFFSET")
ASSET_OFFSET  = pa.cdefine("app_overlay.h", "APP_ASSET_OFFSET")
SLOT_COUNT    = pa.cdefine("app_overlay.h", "APP_SLOT_COUNT")
BIG_FIRST     = pa.cdefine("app_overlay.h", "APP_BIG_SLOT_FIRST")
READ_MAX      = pa.cdefine("app_overlay.h", "APP_SLOT_READ_MAX")
CHUNK         = 128     # UV-Studio's APP_WRITE_CHUNK: the command stays in the 256 B ring

# app_status_t (app_overlay.h), in order.
STATUS = ["OK", "slot out of range", "no app", "ABI/API level mismatch",
          "not committed", "size out of range", "CRC mismatch",
          "overlay VMA mismatch", "timestamp refused", "capability missing"]
INCOMPATIBLE = {3, 7, 9}  # installed and listed, but this firmware will not run it

MSG_DEV_INFO, MSG_DEV_INFO_RESP = 0x0514, 0x0515
MSG_INFO,     MSG_INFO_RESP     = 0x0730, 0x0731
MSG_ERASE,    MSG_ERASE_RESP    = 0x0732, 0x0733
MSG_WRITE,    MSG_WRITE_RESP    = 0x0734, 0x0735
MSG_VALIDATE, MSG_VALIDATE_RESP = 0x0736, 0x0737
MSG_READ,     MSG_READ_RESP     = 0x0760, 0x0761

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

    def erase(self, slot: int) -> int:
        data = self.command(MSG_ERASE, struct.pack("<BBI", slot, 0, self.ts), MSG_ERASE_RESP, 30.0)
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
    big = ", big slot preferred" if flags & pa.FLAG_BIG_SLOT else ""
    return f"{name} {ver} ({code_size} B code{paged}{big})"


def split_blob(blob: bytes):
    if len(blob) < HDR_SIZE or blob[:4] != pa.MAGIC:
        sys.exit("not an overlay-app blob (no FAP1 header)")
    code_size = struct.unpack_from("<I", blob, 8)[0]
    asset_size = struct.unpack_from("<H", blob, 60)[0]
    code = blob[HDR_SIZE:HDR_SIZE + code_size]
    assets = blob[HDR_SIZE + code_size:]
    if not code or len(code) != code_size or len(assets) != asset_size:
        sys.exit("blob sizes do not match its header")
    return blob[:HDR_SIZE], code, assets


def main():
    ap = argparse.ArgumentParser(description="Install a .app blob in a slot over USB serial.")
    ap.add_argument("port", help="the radio's serial port")
    ap.add_argument("app", nargs="?", help=".app blob to install")
    ap.add_argument("--slot", type=int, default=BIG_FIRST,
                    help=f"physical slot 0-{SLOT_COUNT - 1} (default {BIG_FIRST}, the first big slot)")
    ap.add_argument("--force", action="store_true", help="replace another app in the slot")
    ap.add_argument("--verify", action="store_true", help="read the slot back before validating")
    ap.add_argument("--info", type=int, metavar="SLOT", help="show what a slot holds and exit")
    args = ap.parse_args()

    if args.info is None:
        if not args.app:
            ap.error("give a .app blob, or --info SLOT")
        header, code, assets = split_blob(open(args.app, "rb").read())
        slot = args.slot
        big = slot >= BIG_FIRST
        code_max = pa.BIG_CODE_MAX if big else pa.OVERLAY_MAX
        if not 0 <= slot < SLOT_COUNT:
            sys.exit(f"slot {slot}: 0 to {SLOT_COUNT - 1}")
        if len(code) > code_max:
            sys.exit(f"{len(code)} B of code: a {'big' if big else 'classic'} slot takes {code_max} B"
                     + ("" if big else f"; use a big slot ({BIG_FIRST}-{SLOT_COUNT - 1})"))
        if len(assets) > pa.ASSET_MAX:
            sys.exit(f"{len(assets)} B of assets: the header sector takes {pa.ASSET_MAX} B")

    radio = Radio(args.port)
    print(f"radio: {radio.hello()}")

    if args.info is not None:
        st, hdr = radio.info(args.info)
        print(f"slot {args.info} (menu {args.info + 1}): {status_text(st)}"
              + (f", {describe(hdr)}" if hdr[:4] == pa.MAGIC else ""))
        return

    st, old = radio.info(slot)
    if st == 1:
        sys.exit(f"this firmware has no slot {slot}: flash a firmware with big slots first")
    if old[:4] == pa.MAGIC and old[20:36] != header[20:36] and not args.force:
        sys.exit(f"slot {slot} holds {describe(old)}: --force to replace it")

    print(f"installing {describe(header)} in slot {slot} (menu {slot + 1})")
    st = radio.erase(slot)
    if st:
        sys.exit(f"erase: {status_text(st)}")
    parts = [(code, CODE_OFFSET), (assets, ASSET_OFFSET)]
    total, done = len(code) + len(assets), 0
    for part, base in parts:
        for off in range(0, len(part), CHUNK):
            chunk = part[off:off + CHUNK]
            st = radio.write(slot, base + off, chunk)
            if st:
                sys.exit(f"write +0x{base + off:x}: {status_text(st)}")
            done += len(chunk)
            print(f"\r  {done * 100 // total:3d}%  {done}/{total} B", end="", flush=True)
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
        print(f"installed: Apps menu entry {slot + 1}")
    elif st in INCOMPATIBLE:
        print(f"installed, but this firmware refuses it: {status_text(st)}")
    else:
        sys.exit(f"validate: {status_text(st)}")


if __name__ == "__main__":
    main()
