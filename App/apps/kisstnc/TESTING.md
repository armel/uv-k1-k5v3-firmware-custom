# KISS TNC testing

## Host test

`test/test_tnc.py` builds `kisstnc_app.c` for the computer against a mock API
(`test/host_tnc.c`) and mock MCU registers (`test/host_hw.h`), then checks both
directions with APRS RX's channel model
([`../aprsrx/test/model_rx.py`](../aprsrx/test/model_rx.py)). It needs Python 3
and a host C compiler (`cc`, `clang` or `gcc`).

From this directory:

```sh
python3 test/test_tnc.py
```

From the repository root:

```sh
python3 App/apps/kisstnc/test/test_tnc.py
```

The last run: **137 checks, all pass**. They exercise the KISS paths a LinBPQ
port uses (parameter frames, ACKMODE, connected-mode U/S frames, MAXFRAME
windows) and a TFKISS port uses (plain KISS, `kisstype 0`); no APRS-only
filtering is applied.

## Coverage

| Area | Checks | Covers |
|---|---|---|
| RX | 35 | Demodulation through the radio audio path, field errors, stuffing, U/S frames, length limits, bursts, time fill, the host writing meanwhile |
| USB timeout | 3 | A refused write cuts one frame; parsing resyncs on the next; a host that stops reading |
| TX | 30 | Bit stream and flags, TXDELAY / TXTAIL, tone gains, key-up sequencing, LEDs, frame sizes |
| KISS | 47 | Queue, ACKMODE, ports, SetHardware, carrier sense, persistence, framing, limits, the USB ring |
| Screen and LEDs | 12 | Counts, station line, `DEC`, `BAD`, key lock, green LED |
| Loopback | 10 | Modulator → channel model → demodulator, including 4-frame bursts |
| **Total** | **137** | |

### RX

- Five good frames (position, digipeated, message, 200 B, status) plus one
  bad-FCS frame through the radio audio path (RAW and STD) at 0, 1500 and
  3000 Hz of noise: exactly the frames the Python reference decoder finds,
  never the bad one.
- One bit flipped in each field (destination, source, repeater, control, PID,
  info, FCS) is rejected.
- 32 x 0xFF pass through the bit stuffing byte exact.
- 17-byte U and S frames (SABM, UA, RR, DISC: two addresses and a control
  byte, no PID) pass, for AX.25 connected mode.
- 330 B (8 repeaters, 256 B of info) and a 312 B information field pass; 331 B
  and 313 B are dropped.
- Bursts as a peer sends its window in one key-up (2 x 328, 3 x 328, 2 x 200,
  3 x 216, 4 x 144, 4 x 271, 7 x 144, 3 x 56 B), 1, 2 or 3 flags between the
  frames, preamble 1 s and 0.4 s, 4 phases of the 50 ms slot, squelch closed
  and open: every frame comes back. The largest window, 7 x 328 B (16 s), at
  1 and 3 flags, 2 phases, squelch closed and open: the same. These run with the radio's costs (`run_tnc(...,
  timed=(120, 15))`): the ADC by time (`TIMEADC`), so samples the app misses
  are lost, 120 us per USB write, 15 ms per screen draw, 180 us per key scan
  and 65 us per BK4819 register read (measured on a UV-K1). They fail if
  frames go to the host in one block, or housekeeping or the screen runs,
  while a frame comes in.
- The host writes a 3 x 328 B window while a 3 x 328 B burst comes in, at 7
  moments (preamble, inside each frame, after), 4 slot phases, with the
  radio's read costs (3 us a byte, 0.1 ms a USB packet: `READ`, `PKTUS`):
  every received frame comes back, the window goes out whole after the burst.
- Inter-frame time fill: 3 x 56 B and 2 x 328 B with 8, 32 and 150 flags
  (up to 1 s) between, 4 slot phases, squelch closed and open: every frame
  comes back.

### USB timeout

- The host refuses the 2nd write of a 200-byte frame; that frame arrives cut,
  the next one whole. Fails if the app keeps writing after a refused chunk.
- The host stops reading from 0.3 to 2.0 s (each write waits the 50 ms
  timeout and fails; `HOSTOFF`): the frames after it come back, none garbled;
  with the host never reading, nothing goes out and the app runs on.

### TX

- The bit stream is rebuilt from the tone writes and their timing: 40 flags,
  the frame plus FCS exactly, 1200 / 2200 Hz only.
- KISS TXDELAY 30 -> 45 flags, and the clamps 0/5 -> 8, 6 -> 9,
  170/171/255 -> 255. KISS TXTAIL 30 -> 45 flags, and the clamps 0/1/2 -> 3,
  3 -> 4, 170/171/255 -> 255.
- The tone gains of a narrow and of a wide VFO; nothing sent on a narrower
  one; RX 6 dB up and without the 300 Hz high-pass.
- The key-up goes through `tx_prepare` without `tx_set_params` or `tx_tone`,
  waits 2 ms for the synthesizer between the TX link and the PA, mutes AF for
  the key-up and sets AF FM after `tx_end`, and lights the red LED at key-up,
  off again with `tx_end`.
- The shortest (15 B, SABM) and the longest (328 B: 8 repeaters, 256 B of
  1s) frames go on air with their FCS.

### Loopback

- The modulator's tones, through the channel model, decoded by the
  demodulator, give back the host's frame (STD 0 and 1500 Hz noise, RAW), and
  a burst of 4 frames gives back all 4.
- Built with `GAP_FLAGS` 1, 2 and 3, the burst has exactly that many flags
  between frames, 40 before and 3 after, and all 4 frames come back through
  the demodulator.

### KISS

- **Queue and key-up**: 4 queued frames go out in one key-up, in order; an
  ACKMODE frame's id comes back after it is sent (the mode LinBPQ uses). A
  window of 4 frames (872 B on the wire) through the port's 256-byte ring at
  USB speed with its flow control (`RING=2`), at once or as the host's answer
  to a received frame 55 ms later, goes out whole; without flow control
  (older firmware, `RING=1`) the ring laps and it counts as lost; a window sent in two writes 10 ms apart goes out whole, in
  one key-up. Of 4 long frames 3 wait and the 4th is dropped (`TXBUF:` shows
  the 3). A MAXFRAME 4 window of 256-octet frames fits 3, the 4th counts as
  lost.
- **Persistence and carrier**: P 0 sends on a zero draw only, 255 always, and
  1/63 send only under the draw. SLOTTIME 50 ms and 1 s set the gap between two
  attempts, the first one at once. A carrier (the squelch open) holds the
  queue, one that never ends too, but not at SQL 0. FULLDUPLEX is ignored. The
  draw after the carrier drops happens at the next 50 ms slot, and a failed
  draw waits one SLOTTIME.
- **Length and ports**: 328-byte data and ACKMODE frames go out, 329 and 330
  count as lost; a frame for port 1 is not sent. An ACKMODE frame on a narrower
  VFO, or dropped by a full queue, gets no ack.
- **Framing and commands**: a run of FENDs is one frame and garbage before a
  FEND goes into its own frame, not onto a good one. An escaped parameter value
  (P 192 as `DB DC`) is read, a bad escape ends that frame only, an unknown
  command and a TXDELAY for port 1 change nothing, a parameter frame with no
  value changes nothing, `FF` quits with nothing queued sent. `TNC:` and
  `TXBUF:` are answered, with the app version in the TNC name; a lone `T` is
  not.
- **USB ring**: a burst over the port's 256-byte ring while the TNC transmits
  is held by the port's flow control and goes out in the next key-up; without
  flow control it is counted as lost (the port's `APP_SERIAL_LOST`).

### Screen and LEDs

- The last station's RSSI, its slicers and call on the counts' grid, also a
  9-character call, none of it before a station is heard; no line is longer
  than the 18 characters it has.
- A weak frame shows `DEC -++` through de-emphasized audio, `++-` through flat
  audio (the slicers in their order).
- A packet with a carrier whose middle is lost counts as `BAD 1`; a preamble
  alone and a carrier alone do not; a carrier without a packet is not BAD.
- Every count is in its place from launch and 0 until it counts.
- `#` held 400 ms shows the lock and takes it away again; a tap does not.
- Green LED: off for a preamble alone and in 20 s of noise without a carrier,
  on for a frame coming in and off again after it.

## On-air validation

The on-air validation record (reception, transmission and AX.25 connected
mode) is kept in the [Status](README.md#status) table of README.md. RF behavior
at key-up is covered in [Troubleshooting](README.md#troubleshooting).

## `kiss_host.py`

`test/kiss_host.py` stands in for a KISS client on a Mac or Linux computer: it
prints every frame the radio sends and can send frames. No dependency beyond
`termios`.

```sh
python3 test/kiss_host.py                     # listen only, first /dev/cu.usbmodem* or /dev/ttyACM*
python3 test/kiss_host.py --listen 600        # listen 10 minutes
python3 test/kiss_host.py --call F4XXX-7 --count 1 --info '>test'
```

`--count` more than 0 **transmits** on the radio's VFO: use a licensed
callsign and a free APRS frequency (144.800 MHz) or a dummy load. Pass the port
explicitly if several serial ports are present.
