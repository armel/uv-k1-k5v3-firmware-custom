# KISS TNC architecture

Internals of the KISS TNC app: the signal chain, the receive and transmit
paths, the KISS protocol, the USB layer and the memory budget. For operation
see [README.md](README.md); for test coverage see [TESTING.md](TESTING.md).

The demodulator is APRS RX's and the modulator APRS TX's. Their design is
documented in [`../aprsrx/README.md`](../aprsrx/README.md) (the demodulator
section) and [`../aprstx/README.md`](../aprstx/README.md); only what makes this
app a TNC is repeated here.

## Signal chain

Receive: PA4 → 9.6 kHz ADC → band-pass → 1200 / 2200 Hz correlators → AGC →
three slicers → DPLL → NRZI → HDLC → FCS. Transmit: KISS data frames → HDLC →
NRZI → BK4829 tone generator (1200 / 2200 Hz) → FM deviation. The USB serial
link carries KISS in both directions.

## Receive path

- **Demodulator**: the APRS RX one (PA4 sampled at 9.6 kHz, band-pass,
  1200 / 2200 Hz correlators, AGC, three slicers with their DPLL, NRZI, HDLC,
  FCS), with slicer weights 5:6, 1:1 and 6:5 (about -1.6, 0 and +1.6 dB; APRS
  RX has 2:3, 1:1 and 3:2, outside the range a UV-K1's RX audio decodes best
  in).
- **DPLL**: second order, unlike APRS RX's. Each tone change corrects the
  phase by 1/4 of its error and the bit rate by 1/1024 of it (at most
  +-2.4 %), and the bit is sampled at mid-bit. The MCU runs on its RC clock:
  a sender and the radio can be 0.4 % apart each way, and at a fixed rate a
  6-bit run of one tone (5 ones and the stuffed 0, back to back in 0xFF fill)
  then lost a bit; binary data such as a flash dump did not get through.
- **Output**: every AX.25 frame with a good FCS goes to the host as a KISS data
  frame, FCS stripped. The copy a second slicer gives is dropped.
- **No APRS-only check**: unlike APRS RX, a TNC passes every AX.25 frame,
  including the 17-byte U and S frames of connected mode (two addresses and a
  control byte, no PID).
- **No stall while a frame comes in**: the receiver samples in software, so
  any pause longer than about one sample (0.104 ms) loses the frame; a sample
  0.17 ms late is 135 degrees off at 2200 Hz.
  - A decoded frame is KISS-encoded at once (about 0.1 ms) into a 660 B output
    buffer (AX.25's longest frame, every byte escaped). The sampling loop
    writes it to USB 32 bytes every 4th sample (about 0.1 ms a write), before
    the slicers. The buffer is empty again within 10 ms, so a frame goes out
    while the next one comes in, and a key-up may hold any number of frames.
  - Housekeeping (keys, TX, screen: 0.3 ms, a redraw 15 ms) runs only after
    two 50 ms slots without DCD, never inside a frame or between two. A
    channel busy for 3 s with no frame coming in gets it anyway, for the keys.
- **Inter-frame time fill**: any number of flags between two frames is
  accepted (AX.25 3.1 and 3.11 set one shared flag as the least, no most).
  Real senders fill for milliseconds; the tests cover 1, 2, 3, 8, 32 and 150
  flags. Fill or a preamble of 3 s or more is a busy channel without a frame:
  housekeeping runs once in it (0.3 ms, a pending redraw 15 ms more), and a
  frame whose opening flag comes within about 20 ms after that pass can be
  lost. A KISS TXDELAY is at most 2.55 s, short of it.
- **Audio registers**: while the app runs, the demodulated audio is 6 dB up
  (`REG_43` bit 2) and the RX 300 Hz high-pass is off (`REG_2B` bit 10). The
  high-pass's phase shift moves the 1200 Hz tone's edges against the 2200 Hz
  tone's: on narrow a UV-K1 then decoded every long frame from another radio,
  about three in four without. The firmware sets both registers again at each
  key-up and when the app ends.

## Transmit path

- **Queue**: KISS bytes are read from USB at every sample into a 1 KiB queue
  (2 bytes of length a frame): 7 frames of 128 B of information, 4 of up to
  238 B (224 B with two digipeaters), 3 of AX.25's longest. A key-up sends
  what is queued when it starts (USB is not read while the bits play); a frame
  with no room is lost, so a MAXFRAME 4 window of 256 B frames (4 x 274 B)
  loses its 4th. The queue stays at 1 KiB: a larger one costs stack (see
  [Resources](#resources)), and MAXFRAME 3 with PACLEN 256 fits.
- **Clear channel**: the queue waits for no slicer inside a preamble or a
  frame, and no carrier (the squelch open, as the radio's SQL setting has it;
  at SQL 0 the squelch is always open, so there the DCD alone holds the queue).
- **Host quiet**: then, once the host has been quiet for 20 ms. A window
  written in more than one go stays one transmission if the writes are under
  20 ms apart.
- **p-persistence**: KISS P (default 63, 64 draws in 256, one chance in four;
  P 0 is one draw in 256, P 255 always) once per KISS SLOTTIME (default
  100 ms; checked on the 50 ms housekeeping slot, and the first one is due at
  once).
- **Key-up**: every queued frame goes out in the same key-up with the APRS TX
  modulator. The key-up adds no time of its own: `tx_prepare` (no firmware
  waits, the PA off), the tone and TX link set, then the PA on and straight
  into TXDELAY flags (KISS TXDELAY x 1.5, 8 at least and 255 at most, 53 ms to
  1.70 s; 40 flags = 267 ms by default), so the host's TXDELAY is all the
  lead-in.
- **Framing**: each frame is bit-stuffed with its FCS, two flags between two
  frames (`GAP_FLAGS`, 1 to 3: AX.25 2.2 allows one shared flag, §3.1, and
  fills the time between frames with flags, §3.11), TXTAIL flags after the last
  (KISS TXTAIL x 1.5, 3 at least and 255 at most, 20 ms to 1.70 s; 3 flags by
  default), then back to RX.
- **Tone gains**: by the VFO's bandwidth (`REG_43` bits 5:4, read before each
  key-up), 2200 Hz 6 dB louder than 1200 Hz, as a voice path's pre-emphasis
  leaves it: narrow 47 / 80 for 1.0 / 2.0 kHz of deviation, 2.3 kHz at the
  peak; wide 35 / 68 for 1.5 / 3.0 kHz, 3.2 kHz at the peak (a UV-K1 on an SDR;
  the firmware doubles the deviation on wide, and the gain is not linear above
  66). A narrower VFO (6.25 kHz, the NFM option) does not send packets: its
  frames count as lost.
- **Timing**: interrupts are masked while the bits play, so nothing delays a
  tone switch; the frames are in RAM before key-up, so a USB problem during TX
  cannot cut them.

## KISS protocol

The app is a generic KISS TNC. APRSdroid is one client; LinBPQ uses ACKMODE,
TFKISS uses plain KISS (`kisstype 0`), a client can query `TXBUF:` to pace
frames, and any other KISS host gets the same port.

Port 0 only: frames for other ports are skipped.

- **Data (0x00)**: an AX.25 frame to transmit, or one received from the air.
  A data frame is sent if its AX.25 frame has 15 to 328 bytes (two addresses
  and a control byte at least, AX.25's longest without the FCS); an ACKMODE
  frame's 2 id bytes come before it, so its AX.25 frame also stops at 328.
  Shorter frames are dropped without counting as lost, longer ones count as
  lost.
- **TXDELAY (0x01)**: 10 ms units converted to 1.5 HDLC flags each, clamped to
  8 flags at least and 255 flags (1.70 s) at most.
- **P (0x02)**: the p-persistence parameter, a draw of `rand32()&255 <= P`
  (KISS's `P = p*256 - 1`: 0 is 1/256, 255 always). Default 63.
- **SLOTTIME (0x03)**: 10 ms units, checked on the 50 ms housekeeping slot.
  Default 100 ms.
- **TXTAIL (0x04)**: 10 ms units converted to 1.5 HDLC flags each, clamped to
  3 flags at least and 255 flags (1.70 s) at most.
- **SetHardware (0x06)**: answers Dire Wolf's two queries. `TNC:` gets
  `TNC:KISS TNC <app version>`, the version taken from `build.sh`'s
  `APP_VER`; `TXBUF:` gets the frames' bytes still queued, payload
  only (no 2-byte length, no FCS; `TXBUF:0` when all is sent), so the USB link
  can be checked without RF.
- **ACKMODE (0x0C)**: the frame's 2 id bytes come back as `C0 0C id id C0`
  once it is on the air.
- **RETURN (0xFF)**: quits the app.

FULLDUPLEX is ignored: a simplex radio cannot receive while it sends.

Commands share the 1 KiB queue with the frames: with less than a command's
length free (about 1017 bytes queued) a parameter or a `TXBUF:` query is
dropped, counted as lost, and gets no answer until the queue has gone out.

## USB layer

`serial_read` / `serial_write` / `serial_ctl` on `APP_SERIAL_USB`.

- A KISS frame goes out in writes of 32 bytes from the sampling loop (see
  [Receive path](#receive-path)).
- A write the host does not take within 50 ms ends that frame: the next one
  starts with FEND, so the host drops the cut frame and resyncs.
- Host bytes are read 8 a sample (parsing takes about 3 us a byte on the
  radio, the USB interrupt about 0.1 ms a 64-byte packet): a 1 KiB window
  comes in over about 13 ms, beside the samples. Read until empty, it stopped
  the sampler for 3 ms and lost the frame coming in meanwhile.
- The port's receive flow control holds the host back while the 256-byte ring
  is full, so nothing is lost, also while the TNC transmits or draws the
  screen. On firmware without it, a burst the ring cannot hold is counted as
  lost (`APP_SERIAL_LOST`), not dropped silently: there, use MAXFRAME 1.
- The port state and events are polled about once a second: `APP_SERIAL_HOST`
  drives the `USB` / `NO USB` capsule, `APP_SERIAL_LOST` adds to `LOS`, and
  `APP_SERIAL_TIMEOUT` / `APP_SERIAL_ENUM` are ignored.

## Resources

An overlay app gets no stack of its own: it runs on the MSP, 4,876 B from
`_ebss` to `_estack`, with no heap in this build. That room is measured on
this build, not promised by the firmware: a firmware with more bss leaves
less, so the app keeps a margin rather than using it up.

| Item | Size |
|---|---|
| Held by the firmware when `entry` is called | 664 B |
| `app_main` | 1,728 B (the 1 KiB queue and the 660 B output buffer are on its frame) |
| `listen` | 1,312 B (the three slicers, the demodulator) |
| Deepest API call | 424 B |
| Nested USB, flash-DMA and SysTick interrupts | 268 B |
| **Worst case** | **4,396 B, 480 B left** (below APRS RX's 4,536 B) |

Code size: 3,976 B + 112 B of bss in the 4,096 B overlay (8 B free) + 326 B
of assets. The bss sits behind the code, zeroed by the loader, so it costs no
blob, but it counts against the overlay. The queue (1 KiB) and the KISS output
buffer (660 B) live on `app_main`'s stack, as in APRS RX.
