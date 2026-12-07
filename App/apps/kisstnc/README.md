# KISS TNC

KISS TNC turns the radio into a full KISS TNC: Bell 202 AFSK 1200 bauds on the
VFO, KISS over the USB-C cable. The host runs the packet application; the radio
modulates and demodulates.

APRSdroid on a phone is the common case (map, messages, beacons; USB OTG on the
phone side), but the app is not APRSdroid-specific. LinBPQ, TFKISS and any
other KISS client use the same serial port for APRS and AX.25 connected mode;
see [Other KISS clients](#other-kiss-clients).

Needs overlay API level 4 and its serial ports (`APP_CAP_SERIAL`, see
`App/apps/app_api.h`); older firmware refuses the app. Windows of more than
one frame from the host need the port's receive flow control (firmware pull
request #849, `fix/usb-rx-flow-control`): without it a window written at
USB speed overruns the port's 256-byte ring and is lost; use MAXFRAME 1 there.

## Status

| Check | State | Verified |
|---|---|---|
| Reception on the radio | Frames from an FT3D (Mic-E and plain position) reach the computer byte for byte, FCS stripped, KISS escapes right; APRSdroid shows them | 2026-10-19 |
| Transmission on the radio | APRSdroid beacon heard directly by an iGate 32 km away and shown on aprs.fi (UV-K1) | 2026-10-19 |
| USB link at key-up | Holds with a ferrite at the radio end and the antenna away from the cable; can drop otherwise, even at low power (see [Troubleshooting](#troubleshooting)) | — |
| AX.25 connected mode on the radio | 1024 B each way with MAXFRAME 1, 2 and 4 (the host pacing the I-frames: a 4 x 256 B burst does not fit the queue) against another radio's TNC, intact on narrow and wide (UV-K1) | 2026-11-28 |
| Bursts received | Another TNC's key-ups of 4 x 271 B and 3 x 328 B frames (one flag apart) reach the computer complete (UV-K1) | 2026-12-06 |
| Host writing during reception | A 7-frame window (1029 B) written to the radio while another TNC's 3 x 328 B burst comes in: the burst reaches the computer complete (27 of 27 frames), the window goes out whole after it (decoded by Dire Wolf from an SDR) (UV-K1) | 2026-12-06 |
| LinBPQ and TFKISS sessions | LinBPQ (ACKMODE and plain KISS) and TFKISS on the radio against another radio's TNC, either side connecting, MAXFRAME 1 to 4, PACLEN 128 to 256, 1500 to 5000 B each way: 28 sessions, all byte exact (UV-K1, 70 cm narrow) | 2026-12-07 |
| Senders off the bit rate | Frames with runs of up to 100 x 0xFF from two other radios' TNCs, one of them 0.85 % faster than the UV-K1: 70 of 70 decoded; a 1 KiB binary file over a TFKISS connection intact, no resend (UV-K1, 2 m wide) | 2026-12-07 |

## Requirements

- **A USB OTG adapter between the radio and the phone**: the phone is the
  USB host, the radio a USB device. A computer needs no adapter.
- **An RF filter on the cable, at the radio end**, for any power above Low: a
  clip-on ferrite in VHF material (type 31 or 43), the cable looped 2 to 4
  turns through it. Without it, the RF the cable picks up at key-up resets the
  radio's USB port and the phone drops the link (see
  [Troubleshooting](#troubleshooting)). Keep the antenna away from the cable
  and the phone too.

## Install and build

From the repository root:

```sh
./compile-app.sh kisstnc
```

This writes `build/Apps/KISSTNC.app`. Install the app in a free app slot with UV
Studio. Use the `.app` from the same release as the installed firmware, so the
overlay ABI and the required capabilities match. The build fails if the binary
exceeds the 4 KiB overlay.

## Quick start with APRSdroid

1. Set the VFO to the APRS frequency (144.800 MHz in Region 1), FM. Launch
   **KISS TNC**.
2. APRSdroid: Preferences > Connection: protocol **TNC (KISS)**, type **USB
   serial** (the baud rate is ignored), empty KISS init string. Connect the
   radio to the phone through the OTG adapter, start tracking, accept the USB
   permission. APRSdroid's device filter does not list the radio, so the
   connection is started by hand.
3. Stations heard appear on the map; beacons and messages go out on the VFO.

Frequency, power and bandwidth come from the VFO, as in the other apps.

## Other KISS clients

The app is a plain KISS TNC on the radio's USB serial port: it has no
APRS-only filter, passes every AX.25 frame (UI and the U/S frames of connected
mode) and honours KISS TXDELAY, P, SLOTTIME, TXTAIL, ACKMODE, RETURN and Dire
Wolf's `TNC:` / `TXBUF:` queries. `TNC:` reports the app version. The client
owns the callsign, path and AX.25 parameters.

| Host | Example settings |
|---|---|
| LinBPQ / BPQ32 | `TYPE=ASYNC`, `PROTOCOL=KISS`, `COMPORT=/dev/ttyACM0`; `KISSOPTIONS=ACKMODE` for connected mode |
| TFKISS | `device /dev/ttyACM0`, `kisstype 0` (plain KISS); AX.25 Layer 2, AXIP and FLEXNET run above it |
| Any KISS host | the radio's USB serial device, any baud rate |
| `test/kiss_host.py` | listen, or send frames (see [TESTING.md](TESTING.md)) |

LinBPQ, as a port in `bpq32.cfg`:

```ini
PORT
 PORTNUM=1
 ID=KISS TNC
 TYPE=ASYNC
 PROTOCOL=KISS
 COMPORT=/dev/ttyACM0
 SPEED=9600
 KISSOPTIONS=ACKMODE
 MAXFRAME=4
 PACLEN=128
 TXDELAY=300
 PERSIST=64
 SLOTTIME=100
ENDPORT
```

`SPEED` is LinBPQ's serial setting; the radio ignores the baud rate.

**Window size.** The radio queues the host's frames in 1 KiB and sends all
of them in one key-up once the channel is clear. Each frame takes its length
plus 2 bytes, and 2 more with ACKMODE (the frame's id). Settings whose whole
window fits:

| MAXFRAME | PACLEN, plain KISS | PACLEN, ACKMODE |
|---|---|---|
| 3 | 256, any path (up to 8 digipeaters) | 256, any path |
| 4 | 238 with no digipeater, 224 with two | 236 with no digipeater, 222 with two |
| 7 | 128 with no digipeater | 126 with no digipeater |

The 1 KiB is for everything the host has handed over and the radio has not
sent yet, not per window: while the channel is busy, a resend or the next
window that the host queues on top of a waiting one adds to it. A frame that
does not fit is dropped and counted as `LOS`; the host's AX.25 resends it
after a REJ or a poll, which costs time in bulk transfers (MAXFRAME 4 with
PACLEN 256 loses every window's 4th frame). Receiving has no such limit:
frames go to the computer while the next one comes in, however many a key-up
holds.

TFKISS, in `tfkiss.ini`:

```ini
device /dev/ttyACM0
speed 19200
kisstype 0
```

`speed` is ignored by the radio. `kisstype` must be 0 (plain KISS); the SMACK
and RMNC-KISS variants are not implemented. TFKISS provides AX.25 Layer 2,
AXIP and FLEXNET above the radio.

A generic KISS host needs only the serial device and any baud rate; the radio
needs no init string or special mode. For connected mode, use ACKMODE if the
client supports it (LinBPQ's `KISSOPTIONS=ACKMODE`); otherwise pace the frames
with `TXBUF:` queries.

## Screen

| Line | Shows |
|---|---|
| Status bar | Capsule `USB` (host has the port open, DTR) / `NO USB` / `RX ONLY`, polled about once a second (`RX ONLY` takes precedence); the lock while the keys are locked. The red LED lights while the radio transmits |
| 0 | `RX`, `TX`: frames received from the air and sent to the air |
| 1 | `BAD`, `LOS`: packets that did not decode, and frames or bytes lost |
| 2 | The last station heard: `dBm` its RSSI, `DEC` which of the three slicers decoded it, empty before the first |
| 3 | `FRM`: its call (6 characters and an SSID, 9 at most) |
| 4-5 | The RX VFO frequency, drawn as the main screen does |
| 6 | The key legend: `1 Spk 3 Rx # Lock` |

`BAD` counts packets whose frame began (DCD with a carrier over two 50 ms slots
or more, the first call of the address in) and did not decode: a weak or
distorted signal, or a collision. `LOS` counts frames lost, from the host and
not transmitted (RX only, TX not allowed on this VFO, a narrower VFO, the queue
full, longer than 328 bytes; see [KISS protocol](ARCHITECTURE.md#kiss-protocol)),
or host bytes overwritten in the port's 256-byte ring (`APP_SERIAL_LOST`).

`DEC` names which of the three slicers (weights 5:6, 1:1, 6:5) decoded the
frame, one `+` or `-` each: `+++` a clean signal; on a weak one the slicer on
the side of the tones' twist stays (`-++` 2200 Hz strong against 1200 Hz, as
de-emphasized audio has it, `++-` the other way).

Every count has its fixed place and shows from launch, 0 until it counts. The
counts go up to 9999, then start at 0 again.

The green LED lights while the channel is in use: a carrier (the squelch open;
at SQL 0 there is no carrier, so only a frame lights it), or a frame coming in
(from its first call on: noise passes for a preamble or a single address byte
every few seconds).

## Keys

| Key | Action |
|---|---|
| 1 | Speaker on / off (off at each launch) |
| 3 | RX only: frames from the host are counted as lost, never transmitted |
| # (hold 400 ms) | Key lock on / off: while it is on, all keys but `#` are ignored, `EXIT` included; the lock shows in the status bar |
| EXIT | Quit (unlock first if the keys are locked) |

## Troubleshooting

- **USB link drops at key-up.** RF picked up by the cable can reset the radio's
  USB port. APRSdroid then reports "KissReader out of data" (its USB read
  fails) and stops its service at the first error; other clients see the serial
  port disappear. Restart the client and replug the cable. Seen even at low
  power with the antenna near the cable and a cable of about one wavelength
  (2 m at 144 MHz). Cures: a ferrite at the radio end (VHF material, the cable
  looped 2-4 turns), the antenna away from the cable and the phone, a short
  cable.
- **Tone gains and twist are fixed per bandwidth** (measured on a UV-K1); they
  follow the VFO's bandwidth, not a setting.
- **Half duplex**: no reception while transmitting.

## How it works

- **Receive**: the APRS RX demodulator (PA4 at 9.6 kHz, three slicers, DPLL,
  NRZI, HDLC, FCS). Every AX.25 frame with a good FCS goes to the host as a
  KISS data frame, FCS stripped, written while the next frame comes in. Unlike APRS RX
  there is no APRS-only check: a TNC passes every AX.25 frame. See
  [Receive path](ARCHITECTURE.md#receive-path).
- **Transmit**: KISS bytes are read from USB into a 1 KiB queue, which waits
  for a clear channel and then sends every queued frame in one key-up with the
  APRS TX modulator. See [Transmit path](ARCHITECTURE.md#transmit-path).
- **KISS**: port 0 only; Data, TXDELAY, P, SLOTTIME, TXTAIL, ACKMODE, RETURN
  and Dire Wolf's `TNC:` / `TXBUF:` queries. See
  [KISS protocol](ARCHITECTURE.md#kiss-protocol).
- **USB**: `serial_read` / `serial_write` / `serial_ctl` on `APP_SERIAL_USB`,
  32-byte writes, a 50 ms write timeout, 8 bytes read a sample from a 256-byte
  receive ring with flow control. See
  [USB layer](ARCHITECTURE.md#usb-layer).
- **Footprint**: 4,396 B of stack at worst (480 B left) and 3,976 B of code plus
  112 B of bss in the 4 KiB overlay (8 B free). See [Resources](ARCHITECTURE.md#resources).

## Testing

`test/test_tnc.py` builds the app for the computer against a mock API and mock
MCU registers and checks it with APRS RX's channel model: 137 checks, all
pass. From this directory, with Python 3 and a host C compiler:

```sh
python3 test/test_tnc.py
```

See [TESTING.md](TESTING.md) for the detailed coverage. The on-air validation
record is in [Status](#status) above. `test/kiss_host.py` stands in for a KISS
client on a computer.

## Credits and license

- KISS TNC app: Johan Denoyer F4WAT
  ([@jdenoy](https://github.com/jdenoy)).
- Demodulator and modulator from the APRS RX and APRS TX apps: Armel F4HWN
  ([@armel](https://github.com/armel)).
- Apache License 2.0; see the header of `kisstnc_app.c`.
