#!/usr/bin/env python3
# Pack an overlay-app raw binary into a .app blob: 64-byte header + code
# [+ read-only assets]. The host installer gives the app the pages of the app
# pool it needs (app_overlay.h: its header page, then the code, the assets past
# the header page and the record log, in sectors of 4 KiB), writes the code at
# logical offset 0x1000 and the assets (the bytes after code_size) at
# APP_ASSET_OFFSET, then in their own sectors past the code.
# Header layout mirrors app_overlay.h : app_header_t (little-endian, packed).
# The format/version constants (magic, header + ABI/API levels, overlay budget) are
# read straight from the C headers the firmware itself compiles, so there is a
# SINGLE source of truth - the packer can never silently drift from the loader.
# CRC-32 is zlib/PKZIP (init 0xFFFFFFFF, poly 0xEDB88320, final XOR) to match
# the firmware's mb_ext_image_crc32 / mb_crc32_bytes.
#
#   ./pack_app.py breakout/breakout.bin breakout/breakout.app --name Breakout \
#       --ver 1.0 --vma 0x20000280 --api-min 1
#   ./pack_app.py game.bin Game.app --name Game --vma 0x20000280 --api-min 2 \
#       --assets levels.bin      # served to the app by api->asset_read()
#
# A paged app (API level 5) passes its root image as infile and its
# leaf images, in leaf-id order, with --leaf, plus the window size it was
# linked with; the window ends the 4 KiB overlay:
#   ./pack_app.py root.bin Demo.app --name Demo --vma 0x20000280 --api-min 5 \
#       --win-size 0x600 --leaf leaf0.bin --leaf leaf1.bin
# The code area is then: FLV1 directory, leaf table, root, leaves (see
# app_leaf_dir_t in app_overlay.h); code_size and code_crc32 cover all of it.
import argparse, os, re, struct, zlib, sys

HERE = os.path.dirname(os.path.abspath(__file__))

def cdefine(header: str, name: str) -> int:
    """Value of a `#define <name> <int-literal>` in a sibling C header.
    Accepts a decimal or 0x-hex literal with optional u/U/l/L suffixes. Keeps the
    blob format tied to the firmware's own headers (single source of truth)."""
    pat = re.compile(r"^\s*#define\s+" + re.escape(name) +
                     r"\s+(0[xX][0-9a-fA-F]+|\d+)[uUlL]*\b")
    with open(os.path.join(HERE, header)) as f:
        for line in f:
            m = pat.match(line)
            if m:
                return int(m.group(1), 0)
    sys.exit(f"{header}: #define {name} not found")

# Single source of truth: the C headers the firmware also compiles.
MAGIC          = cdefine("app_overlay.h", "APP_MAGIC").to_bytes(4, "little")  # 0x31504146 -> b"FAP1"
HDR_VERSION    = cdefine("app_overlay.h", "APP_HDR_VERSION")
ABI_MAJOR      = cdefine("app_api.h",     "APP_ABI_MAJOR")
API_LEVEL      = cdefine("app_api.h",     "APP_API_LEVEL")
OVERLAY_MAX    = cdefine("app_overlay.h", "APP_OVERLAY_MAX")   # 4 KiB overlay budget
ASSET_MAX      = cdefine("app_overlay.h", "APP_ASSET_MAX")     # header-sector asset area
API_ASSETS     = cdefine("app_api.h",     "APP_API_ASSETS")    # first level serving assets
FLAG_COMMITTED = cdefine("app_overlay.h", "APP_FLAG_COMMITTED")
FLAG_SCREEN_SAVER = cdefine("app_overlay.h", "APP_FLAG_SCREEN_SAVER")
FLAG_EXIT_TO_MAIN = cdefine("app_overlay.h", "APP_FLAG_EXIT_TO_MAIN")
FLAG_SAVE_SCREEN = cdefine("app_overlay.h", "APP_FLAG_SAVE_SCREEN")
SCREEN_SAVE_LEN = cdefine("app_overlay.h", "APP_SCREEN_SAVE_LEN")
FLAG_SHORTCUT_SHIFT = cdefine("app_overlay.h", "APP_FLAG_SHORTCUT_SHIFT")
FLAG_PAGED     = cdefine("app_overlay.h", "APP_FLAG_PAGED")
FLAG_LOG_SHIFT = cdefine("app_overlay.h", "APP_FLAG_LOG_SHIFT")  # record log sectors
LOG_SECTORS_MAX = cdefine("app_overlay.h", "APP_LOG_SECTORS_MAX")
FLAG_SILENT_SERVICE = cdefine("app_overlay.h", "APP_FLAG_SILENT_SERVICE")
SECTOR_SIZE    = cdefine("app_overlay.h", "APP_SECTOR_SIZE")   # a page of the app pool
MAP_MAX        = cdefine("app_overlay.h", "APP_MAP_MAX")       # sectors per app past its header page
LEAF_MAGIC     = cdefine("app_overlay.h", "APP_LEAF_MAGIC")
LEAF_MAX       = cdefine("app_overlay.h", "APP_LEAF_MAX")
API_LEAVES     = cdefine("app_api.h",     "APP_API_LEAVES")   # first level with leaf_load
LEAF_DIR_SIZE  = 20   # app_leaf_dir_t, pinned by a static assert in app_overlay.c
LEAF_ENTRY_SIZE = 12  # app_leaf_t (FLV2: 32-bit offsets)
ASSET_SIZE_MAX = 0xFFFF   # app_header_t.asset_size
SHORTCUTS = {
    "none": 0,
    "fm": cdefine("app_overlay.h", "APP_SHORTCUT_FM"),
    "foxhunt": cdefine("app_overlay.h", "APP_SHORTCUT_FOXHUNT"),
    "beacon": cdefine("app_overlay.h", "APP_SHORTCUT_BEACON"),
    "beam": cdefine("app_overlay.h", "APP_SHORTCUT_BEAM"),
    "tonecall": cdefine("app_overlay.h", "APP_SHORTCUT_TONECALL"),
    "spectrum": cdefine("app_overlay.h", "APP_SHORTCUT_SPECTRUM"),
    "aprs": cdefine("app_overlay.h", "APP_SHORTCUT_APRS"),
    "rflog": cdefine("app_overlay.h", "APP_SHORTCUT_RFLOG"),
}
CAPABILITIES = {
    "fm": cdefine("app_overlay.h", "APP_CAP_FM"),
    "beam2": cdefine("app_overlay.h", "APP_CAP_BEAM2"),
    "sysinfo": cdefine("app_overlay.h", "APP_CAP_SYSINFO"),
    "cfgproxy": cdefine("app_overlay.h", "APP_CAP_CFG_PROXY"),
    "serial": cdefine("app_overlay.h", "APP_CAP_SERIAL"),
    "flashrw": cdefine("app_overlay.h", "APP_CAP_FLASH_RW"),
}

def field(s: str, n: int) -> bytes:
    b = s.encode("ascii", "strict")[: n - 1]
    return b + b"\x00" * (n - len(b))

def align4(n: int) -> int:
    return (n + 3) & ~3

def sectors(n: int) -> int:
    return (n + SECTOR_SIZE - 1) // SECTOR_SIZE

def storage(code_size: int, asset_size: int, log_sectors: int):
    """Sectors of the app pool past the header page: code, assets past the
    header page, record log (app_overlay.h, the page map's count)."""
    return sectors(code_size), sectors(max(0, asset_size - ASSET_MAX)), log_sectors

def paged_code_area(root: bytes, leaves: list, win_size: int, entry: int) -> bytes:
    """FLV1 directory + leaf table + root + leaves (app_leaf_dir_t / app_leaf_t)."""
    win_off = OVERLAY_MAX - win_size
    if not 0 < win_size < OVERLAY_MAX or win_size % 4:
        sys.exit(f"--win-size must be a multiple of 4 below {OVERLAY_MAX}")
    if len(root) > win_off:
        sys.exit(f"root {len(root)} B (.bss included) overlaps the window at +0x{win_off:x}")
    if entry > len(root) - 2:
        sys.exit("--entry lies outside the root")
    if not 1 <= len(leaves) <= LEAF_MAX:
        sys.exit(f"a paged app has 1 to {LEAF_MAX} leaves")
    for i, leaf in enumerate(leaves):
        if not 0 < len(leaf) <= win_size:
            sys.exit(f"leaf {i}: {len(leaf)} B does not fit the {win_size} B window")

    root_off = align4(LEAF_DIR_SIZE + LEAF_ENTRY_SIZE * len(leaves))
    body = bytearray(root)
    table = bytearray()
    for leaf in leaves:
        body.extend(b"\x00" * (align4(len(body)) - len(body)))
        table += struct.pack("<IHHI", root_off + len(body), len(leaf), 0,
                             zlib.crc32(leaf) & 0xFFFFFFFF)
        body.extend(leaf)
    head = struct.pack("<IIHHHHB3x", LEAF_MAGIC, zlib.crc32(root) & 0xFFFFFFFF,
                       root_off, len(root), win_off, win_size, len(leaves))
    assert len(head) == LEAF_DIR_SIZE
    area = head + table
    area += b"\x00" * (root_off - len(area)) + body
    return bytes(area)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("infile")
    ap.add_argument("outfile")
    ap.add_argument("--name", default="app")
    ap.add_argument("--ver", default="1.0")
    ap.add_argument("--entry", type=lambda x: int(x, 0), default=0)
    ap.add_argument("--api-min", type=int, required=True,
                    help="minimum append-only firmware API level required by this app")
    ap.add_argument("--vma", type=lambda x: int(x, 0), required=True,
                    help="RAM VMA the app was linked at (must match the firmware overlay)")
    ap.add_argument("--screensaver", action="store_true",
                    help="allow the resident BLTime screen saver while this app is idle")
    ap.add_argument("--exit-main", action="store_true",
                    help="return to the radio screen, not the Apps menu, when the app exits")
    ap.add_argument("--save-screen", action="store_true",
                    help=f"keep the screen left at exit in the last {SCREEN_SAVE_LEN} B of the assets")
    ap.add_argument("--log-sectors", type=int, default=0, metavar="N",
                    help=f"4 KiB sectors of record log (rec_log) the installer gives the "
                         f"app, past its code and assets (0 to {LOG_SECTORS_MAX})")
    ap.add_argument("--silent-service", action="store_true",
                    help="app accepts one-shot resident jobs without entering its UI")
    ap.add_argument("--shortcut", choices=SHORTCUTS, default="none",
                    help="resident quick action advertised by this app")
    ap.add_argument("--require", action="append", choices=CAPABILITIES, default=[],
                    help="resident capability required by this app (repeatable)")
    ap.add_argument("--assets",
                    help=f"read-only asset file served by api->asset_read (<= {ASSET_SIZE_MAX} B; "
                         f"past {ASSET_MAX} B, in sectors of their own)")
    ap.add_argument("--leaf", action="append", default=[],
                    help="paged app: leaf image, in leaf-id order (repeatable); infile is the root")
    ap.add_argument("--win-size", type=lambda x: int(x, 0),
                    help="paged app: leaf window bytes, at the end of the overlay")
    a = ap.parse_args()

    if not 1 <= a.api_min <= API_LEVEL:
        sys.exit(f"--api-min must be between 1 and current API level {API_LEVEL}")

    code = open(a.infile, "rb").read()
    if len(code) == 0:
        sys.exit("empty input")
    if len(code) > OVERLAY_MAX:
        sys.exit(f"code {len(code)} B exceeds overlay budget {OVERLAY_MAX} B")
    paged = bool(a.leaf)
    if paged:
        if a.win_size is None:
            sys.exit("a paged app (--leaf) needs --win-size")
        if a.api_min < API_LEAVES:
            sys.exit(f"a paged app needs --api-min {API_LEAVES} or higher (leaf_load)")
        root_size = len(code)
        leaves = [open(f, "rb").read() for f in a.leaf]
        code = paged_code_area(code, leaves, a.win_size, a.entry)
    elif a.win_size is not None:
        sys.exit("--win-size only applies to a paged app (--leaf)")

    assets = open(a.assets, "rb").read() if a.assets else b""
    if len(assets) > ASSET_SIZE_MAX:
        sys.exit(f"assets {len(assets)} B exceed {ASSET_SIZE_MAX} B")
    if assets and a.api_min < API_ASSETS:
        sys.exit(f"--assets needs --api-min {API_ASSETS} or higher (asset_read)")
    if a.save_screen and not SCREEN_SAVE_LEN <= len(assets) <= ASSET_MAX:
        sys.exit(f"--save-screen needs {SCREEN_SAVE_LEN} to {ASSET_MAX} B of assets "
                 "(the saved-screen block ends them, in the header page)")
    if not 0 <= a.log_sectors <= LOG_SECTORS_MAX:
        sys.exit(f"--log-sectors must be between 0 and {LOG_SECTORS_MAX}")
    n_code, n_assets, n_log = storage(len(code), len(assets), a.log_sectors)
    if n_code + n_assets + n_log > MAP_MAX:
        sys.exit(f"{n_code} code + {n_assets} asset + {n_log} log sectors exceed "
                 f"the {MAP_MAX} an app takes past its header page")
    asset_crc = (zlib.crc32(assets) & 0xFFFF) if assets else 0

    crc = zlib.crc32(code) & 0xFFFFFFFF
    flags = (FLAG_COMMITTED |
             (FLAG_SCREEN_SAVER if a.screensaver else 0) |
             (FLAG_EXIT_TO_MAIN if a.exit_main else 0) |
             (FLAG_SAVE_SCREEN if a.save_screen else 0) |
             (FLAG_PAGED if paged else 0) |
             (a.log_sectors << FLAG_LOG_SHIFT) |
             (FLAG_SILENT_SERVICE if a.silent_service else 0) |
             (SHORTCUTS[a.shortcut] << FLAG_SHORTCUT_SHIFT))
    required_caps = 0
    for capability in a.require:
        required_caps |= CAPABILITIES[capability]
    header = struct.pack(
        "<4sHBBIIHH16s16sIIHH",
        MAGIC, HDR_VERSION, ABI_MAJOR, a.api_min,
        len(code), crc, a.entry, flags,
        field(a.name, 16), field(a.ver, 16), a.vma,
        required_caps, len(assets), asset_crc,
    )
    assert len(header) == 64, len(header)

    with open(a.outfile, "wb") as f:
        f.write(header)
        f.write(code)
        f.write(assets)

    print(f"{a.outfile}: name={a.name!r} ver={a.ver!r} "
          f"abi={ABI_MAJOR} api>={a.api_min} caps=0x{required_caps:08x} "
          f"vma=0x{a.vma:08x} "
          f"code={len(code)} B crc32=0x{crc:08x} assets={len(assets)} B "
          + (f"paged root={root_size} B leaves={[len(l) for l in leaves]} "
             f"window={a.win_size} B " if paged else "")
          + f"pages={1 + n_code + n_assets + n_log} (header + {n_code} code"
          + (f" + {n_assets} assets" if n_assets else "")
          + (f" + {n_log} log" if n_log else "") + ") "
          + f"-> blob {64 + len(code) + len(assets)} B")

if __name__ == "__main__":
    main()
