# POCSAG BK

Receives **POCSAG** pager transmissions at **2400, 1200 or 512 bauds** with
the BK4829's own FSK modem (the chip demodulates, clocks the bits and finds
the sync codeword; the app reads its FIFO), and shows the pages: address
(RIC), text, function, rate, level and age. Two settings, apart: the
**rate** (key 5) and the **dialect** (key 6), how function 0 is read. The
pages are kept in the app's record log (two log sectors), across EXIT and a
switch-off. It needs a firmware of API level 5 (`rec_log`). Unlike POCSAG
RX, which decodes the audio, it reaches 2400 bauds.

## Quick start

1. Tune the VFO to the paging channel before the launch: the app does not
   tune (that would turn the modem's rate generator off). The modulation
   does not matter: the app sets FM itself, the VFO keeps its own.
2. Launch POCSAG BK.
3. Key 5 chooses the rate (2400, 1200, 512), key 6 the dialect (DAPNET,
   ASTRID); both are saved. The first time: DAPNET at 1200.
4. MENU shows the keys and their current values.

## Screen and keys

```
AS2400  (bell)  (spk/marks)  battery
1234567                 12  3/40
text, 18 characters a row,
rows 1-5: a page of 80
characters fits, no scroll
(or 32 tiny characters a row:
key *)
-89dBm  f3  2400  2m15
```

The title is the dialect (`DP` DAPNET, `AS` ASTRID) and the rate. The address
in bold, at its right the pages received and "page shown / pages kept" (1 =
newest), the text under it, and the bottom line: level (at the frame's sync),
function (0-3), the rate the page came at, time since it came, in minutes and
seconds. A page from an earlier power-on (from the flash) has no age. A lost
character is `?`; a page without text shows `Tone Only` (an address alone) or
`Text Lost` (characters came, none was read). The marks in the status bar
show that UP / DOWN has more text or another page to show.

Until a first page, and with key 3, the bottom line gives way to the
counters, on two tiny rows (with a page the text keeps rows 1-4). Until a
first page `MENU: keys` is shown as well.

```
S12 ok4500 fx40 bad12
st0 sl0 tr0 ck+42
```

| Counter | Meaning |
|---|---|
| `S` | Sync codewords the modem found (a frame each; false ones, first four codewords past help, included) |
| `ok` / `fx` / `bad` | Codewords right as read / put right (one wrong bit) / past help |
| `st` | All-0 or all-1 codewords, or the codeword 4 back again (8 FIFO words, the FIFO's size), idle words aside: a network's filler, or the old words an over-read FIFO returns |
| `sl` | Slip: a batch's next sync codeword 1 or 2 FIFO words early (words lost) or 1 late (a word read too many). The frame ends there |
| `tr` | Truncated: a frame ended by its length (30 batches) with the next batch's sync still there |
| `ck` | The word period as calibrated, against the rate's at 48 MHz, in 0.01 % (+: the MCU clock is fast) |

MENU shows the help, the keys and their current values; 4, 5, 6, 7 and *
act in it and the values follow. UP/DOWN, 2 and 3 do nothing there; EXIT
or MENU closes it (EXIT does not quit then):

```
[KEYS]                    battery
5 Rate        2400
6 Dialect   ASTRID
4 Tone-only    off
7 Filter      wide
* View      normal
2 Clear  3 Counters  UP/DN Pages   (tiny)
EXIT/MENU Back
```

| Key | Action |
|---|---|
| UP / DOWN | Scroll the text a row when it overflows (normal view); at either end, the newer / older page. UV-K1: RIGHT / LEFT (`nav_dir`) |
| * | Normal view / compact view (32 tiny characters a row); saved |
| 2 | Clear the pages (in flash too) and the counters. Only between transmissions (no frame for 1.2 s) |
| 3 | The page's bottom line / the counters |
| 4 | Keep the pages without text on / off (saved, off by default). While on, a bell sits next to the title |
| 5 | Next rate: 2400, 1200, 512 (saved). The modem is set up again at it. Ignored while a frame is read; a frame left on to its done is dropped |
| 6 | Dialect: DAPNET / ASTRID (saved), from the next page on |
| 7 | REG_43 `7E2C` (default) / as the VFO left it; saved. On an AM VFO "as the VFO left it" is the AM filter |
| MENU | The help: the keys and their current values (above); MENU or EXIT closes it |
| EXIT | Quit (the pages still in RAM go to the flash); in the help: close it |

## Dialects

| Dialect (key 6) | Function 0 |
|---|---|
| `DP` DAPNET (default) | numeric, as POCSAG specifies |
| `AS` ASTRID | text when its 7-bit view reads as text (at most one control character in 16, NUL aside, and a letter in 4), else numeric: for networks that send their text pages as function 0 |

Functions 1-3 are text in both dialects. The rate is the network's, whatever
the dialect (DAPNET is 1200). Both settings are kept in one cfg
byte, dialect x 4 + rate; the six titles are in `gen_assets.py`.

## How it works

**The modem, per rate.**

| Item | 2400 | 1200 | 512 |
|---|---|---|---|
| REG_72 | `60CA` | `3065` | `14A6` |
| REG_58 | `00C9` (2.4K) | `00C1` (1.2K) | `00C1` (1.2K) |
| FIFO word (cycles at 48 MHz) | 320 000 | 640 000 | 1 500 000 |
| A frame (30 batches) | 6.8 s | 13.6 s | 31.9 s |
| Left on to its done, at most | 7.5 s | 15 s | 35.2 s |

The rest is the same at every rate: REG_70 `00AC` (the rate generator), the
sync codeword `7CD215D8`, REG_5C `5625` (the chip's CRC off), REG_5D `F7E0`
(a frame of 2040 bytes: 30 batches, each with the next batch's sync
codeword), REG_5E `3204` (almost full at 4 words), REG_43 `7E2C`, a 16-byte
preamble, the RX chain re-cycled (REG_37, REG_30) at launch, the idle FIFO
clear once a second. The set-up is POCSAG RX 1.0's at 1200 bauds (Ferrite's
for the RT-950, also a BK4829). At launch the app calls
`radio_ctl(APP_RADIO_MODULATION, FM)`: on an AM or USB VFO the demodulator,
filters, AFC and AGC are FM's; the loader's `RADIO_SetupRegisters` on exit
puts the VFO's back.

**The FIFO, read by time.** The FIFO holds 8 words of 16 bits: 53 ms at
2400. Its almost-full interrupt is not always raised, and reading it empty
returns its old words again, which are valid codewords. So the app reads
each word when it falls due by the 48 MHz cycle counter, never ahead: 4.5
words behind the modem, 3.5 words of slack either way. While a frame is read
nothing else runs but the keys (a redraw takes 11-15 ms, two words at 2400);
the screen, the battery and the flash wait for the frame's end.

**Calibration.** The MCU clock is not the chip's (about 1 % apart). Each
almost-full interrupt re-anchors the next word's deadline and trims the word
period, and a whole frame (sync to done, 1020 words) trims it too, both
bounded to 3 %. The period starts uncalibrated at each launch and each key 5
(not kept: no room). Until a first trim, a frame that ends early is left on
to its done interrupt for that measure (deaf meanwhile, once).

**Pages and BCH.** A batch is 16 codewords and the next batch's sync, which
tells the polarity (the modem syncs on either); without it the transmission
is over and the batch's idle codewords tell the polarity. One wrong bit per
BCH (31,21) codeword is corrected and the parity detects a second; a codeword
past help marks its characters `?` and three in a row end the page. A frame
whose first four codewords are all past help was a false sync. An address
opens a page, its message codewords fill it, an idle codeword, another
address or a stale word closes it. A page with more characters lost than read
is dropped.

**The function-0 rule.** Function 0 is assembled both as 4-bit digits and as
7-bit text; the dialect picks (above).

**History in flash.** The newest 10 pages are in RAM, the record log's queue;
they go to the app's two log sectors once no frame has run for 1.2 s (an
erase can take 300 ms, far past the FIFO's slack), and on EXIT. Older pages
are read back from the flash and browsed with UP / DOWN.

**USB debug build.** Built with `USB_DUMP=1`, the app is `POCSAG BK USB`
(version `0.3d`, `POCSAGBKUSB.app`, 4096 B): while a PC holds the USB-C port
open, every batch the modem read goes to it as well, raw, and
`test/usb_dump.py` decodes it, every codeword with its state and each page
in both readings, to compare with another decoder (multimon-ng). The normal
build has no serial call at all. `compile-app.sh` does not pass the variable
into Docker, so build it from the repository root, after
`./compile-app.sh pocsagbk` has built the image once:

```sh
docker run --rm -u "$(id -u):$(id -g)" -v "$PWD":/work \
  -w /work/App/apps/pocsagbk -e PATH=/opt/toolchain/bin:/usr/bin:/bin \
  -e USB_DUMP=1 uvk1-uvk5v3 bash ./build.sh
# -> App/apps/pocsagbk/POCSAGBKUSB.app (the next normal build removes it)

python3 test/usb_dump.py /dev/ttyACM0 --log raw.bin    # needs pyserial
python3 test/usb_dump.py --replay raw.bin
```

From the first batch sent until EXIT the USB build holds the USB-C port: the
K5Viewer mirror and the serial commands wait for the main screen.

## Limits

- **Frequency from the VFO only**, no tuning in the app; no automatic rate.
- **One modem frame is 30 batches** (6.8 / 13.6 / 31.9 s); a longer
  transmission is truncated (`tr`).
- **Redraws wait for the frame's end.** At 512 a frame shows nothing for up
  to 32 s, then its pages.
- **10 pages a frame.** Nothing is written to the flash during a frame: when
  more than 10 pages come in one, the oldest of them are lost.
- **Fillers.** All-0 and all-1 codewords are idle words. A network filling
  with another repeating codeword (one that passes BCH) sees it taken as
  text of the page before it, or as an address, until the 5th in a row in a
  batch, from where it is stale (`st`) and closes the page (`test/emu_rx.py`,
  case `repfill`).
- **Polarity.** The next batch's sync codeword tells it; for the last batch
  the idle codewords do. A one-batch transmission without idle codewords in
  the inverted polarity is read inverted.
- **`st` and `sl` are heuristics.** A numeric page of 25 or more equal digits
  repeats a codeword 4 back (`st`, and the page ends). A slip of 3 words or
  more looks like the end of the transmission.
- **Binary pages** (control characters, base64: some networks send them)
  show as digits: neither reading is text.
- **Size.** 4044 B of the 4 KiB app area (52 B free, Docker GCC 13); the USB
  build takes the rest, 4096 B.

## Tested / Not tested

**Tested in the emulator** (`test/emu_rx.py`, below), both builds, at the
three rates, 0 failures:

| Build | 2400 | 1200 | 512 |
|---|---|---|---|
| normal (`POCSAG BK` 0.3, 4044 B) | 123 passed | 124 passed | 123 passed |
| USB (`POCSAG BK USB` 0.3d, 4096 B) | 124 passed | 125 passed | 124 passed |

The normal build skips the `usb` case and fails on any serial call; 1200 has
one case more (DAPNET's function 0).

The model locks on REG_72 and ignores REG_58: the passes at 1200 and 512
test the app's timing, not the chip.

**Tested on air, 2400 bauds** (ASTRID, 169.625 MHz, UV-K1, 2026-12-25): the
USB build (`POCSAG BK USB` 0.3d, 2400, ASTRID dialect) side by side with
multimon-ng on an RTL-SDR, the same channel at the same time.
`test/compare_multimon.py` counts pages; it prints no address and no text.

```sh
python3 test/usb_dump.py /dev/ttyACM0 --log raw.bin > radio.txt &
rtl_fm -f 169625000 -s 22050 -g 40 | \
    multimon-ng -q -a POCSAG2400 -f alpha -t raw /dev/stdin > multimon.txt
# both started together at 14:48:13; stopped by hand after about 75 s
python3 test/compare_multimon.py raw.bin multimon.txt
```

```
radio:     19 frames, 1296 codewords: 1296 right, 0 put right, 0 past help
radio:     264 pages (40 with text)
multimon:  500 pages (35 distinct with text)
text pages multimon-ng decoded, the app identical: 32 of 35
text pages multimon-ng decoded, the app missed:    3
address-only pages multimon-ng decoded, the app had the address: 110 of 195
addresses the app decoded that multimon-ng did not: 2
```

The radio's stream was stopped 13 s before multimon-ng's (raw.bin last
written 14:49:26, multimon.txt 14:49:39): two of the three missed text pages
came in those 13 s, so over the time both ran the app had 32 of the 33,
every codeword right as read. The 85 address-only pages multimon-ng printed
and the app did not are all in one run of steadily increasing addresses
the network sends between pages: filler codewords, not pages.

**Not tested on air:**

- **1200.** POCSAG RX 1.0 (commit `037d9e86`, later reverted) decoded 1200
  on air with the same REG_72 and REG_58, but with REG_70 `00C3`, no REG_43
  write and no RX re-cycle; this app keeps 2400's `00AC`, `7E2C` and the
  re-cycle.
- **512.** Nobody has shown the BK4829 receiving 512; REG_58 `00C1`
  (the 1.2K RX mode) at 512 is an inference from the datasheet and Ferrite's
  code.
- **An AM or USB VFO** forced to FM (`radio_ctl`).
- **UV-K5** hardware.
- **The MENU help screen and the 5-row layout** (emulator only).
- **The normal build** on air: it differs from the USB build only by the
  dump code (`#ifdef USB_DUMP`).

## Emulator (`test/emu_rx.py`)

The built app runs in Unicorn against a model of the BK4829 FSK modem
(`test/bk4829_fsk.py`), fed with transmissions built by `test/pocsag.py`.
The rate comes from the environment, the app's rate saved to match, with
the ASTRID dialect. Besides the decoding matrix (18 cases x 3 MCU clock
skews x almost-full interrupts all / half, no AF at all, key 4, the normal
view, the flash log, keys 2 and 7, noise): key 5 through the three rates
(REG_72, REG_58, the titles, saved), key 6 from erased flash (DAPNET 1200,
the dialect toggled, saved, the modem untouched), key 5 inside a frame
(ignored), at 1200 DAPNET's function 0 (numeric), the normal view's 5 rows
(4 with key 3), and MENU: the help's values from erased flash and with the
tests' settings, keys 5 and 6 in it, EXIT and MENU closing it, the
`MENU: keys` hint until a page. Without `USB=1` any serial call is a
failure (the normal build); with it, the `usb` case decodes the raw batches
with `test/usb_dump.py` to the pages shown and checks nothing is written
without a host.

```sh
python3 -m venv /tmp/emu && /tmp/emu/bin/pip install unicorn
./compile-app.sh pocsagbk                     # from the repository root
cd App/apps/pocsagbk
/tmp/emu/bin/python test/emu_rx.py            # 2400
BAUD=1200 /tmp/emu/bin/python test/emu_rx.py
BAUD=512 /tmp/emu/bin/python test/emu_rx.py
# the USB build (above), then:
USB=1 BAUD=2400 /tmp/emu/bin/python test/emu_rx.py
```

## Files

- `pocsagbk_app.c`, `gen_assets.py`, `build.sh`, `app.ld`: the app.
- `test/pocsag.py`: the format (encode, decode), self-tested.
- `test/bk4829_fsk.py`: the BK4829 FSK modem model.
- `test/emu_rx.py`: the built app against that model.
- `test/usb_dump.py`: the USB build's raw batches, decoded (`--log raw.bin`
  keeps them, `--replay raw.bin` decodes them again).
- `test/compare_multimon.py`: those batches against multimon-ng's output for
  the same channel and time, counts only.

Changes: 0.1 the rates (key 5) and dialects (key 6) on the 2400-only
decoder; 0.2 no frequency, 5 text rows, the MENU help; 0.3 the USB raw-batch
stream as a separate debug build.
