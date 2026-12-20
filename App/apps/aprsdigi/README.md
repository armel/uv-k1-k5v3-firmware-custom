# APRS DIGI: WIDE1-1 / WIDE2-1 digipeater

APRS DIGI is a lightweight Fusion overlay application. It receives validated
AX.25 UI frames from the firmware's resident Bell 202 decoder and repeats
eligible frames with its small local AFSK transmitter. It no longer embeds a
second demodulator, HDLC decoder or cosine tables.

Version 0.3 starts as a `WIDE1-1` fill-in. Key `1` switches between:

- `W1`: only `WIDE1-1` is accepted;
- `W12`: both `WIDE1-1` and `WIDE2-1` are accepted.

The selected mode is shown in a 3x5-font capsule in the status bar. It is not
saved: the app always starts in `W1`. In either mode:

- the first unused path address must be `WIDE1-1`, or `WIDE2-1` in `W12`;
- it is replaced in place by the digipeater callsign with SSID 3 and the H bit;
- source, destination, remaining path and information bytes are preserved;
- the FCS is recalculated;
- the eight most recent logical packets are suppressed for up to 30 seconds,
  ignoring path and FCS;
- a frame already containing this digipeater callsign with its H bit is dropped;
- resident APRS RX is stopped immediately before transmission, then restarted
  cleanly after the restored discriminator has settled for 50 ms;
- only one frame may wait for transmission.

`WIDE2-2` and all higher hop counts remain unsupported.

The app remains a classic 4 KiB overlay. It uses the APRS receiver already in
the firmware, whether or not the `AprsRx` background setting is enabled. Its
polls preserve APRS RX's unread-frame and direct-message badges.

## Requirements

- Fusion firmware with overlay ABI 1, API level 5 and resident APRS support;
- a plain 1-6 character callsign in the radio's `MyCall` setting (Radio menu,
  or the APRS Edit `Call` line). Without one the state capsule reads
  `Set MyCall` and nothing is relayed;
- FM on the selected VFO;
- a non-zero squelch setting. The channel must remain squelch-closed for a
  randomized 100-227 ms before transmission. A pending frame is dropped after
  3 seconds. Hearing the same logical packet from another digipeater during
  that wait cancels the queued copy.

The digipeater identifies as the radio's `MyCall` callsign with SSID `-3`, so
it never shares the beacon's address. It does not need the `APRS` app. EXIT stops it.
The screen shows accepted AX.25 UI frames (`RX`) and transmitted frames (`DIGI`)
on its second row, then logical duplicates (`DUP`) and all other drops (`DROP`)
on its third row. A dotted separator and the large receive frequency match the
APRS RX and APRS TX layout. Under the frequency, the RSSI of the most recently
decoded frame remains displayed until another valid frame is received.

## Bench test

Use three devices when possible: a source, the radio running APRS DIGI, and an
independent APRS receiver. Start at minimum power on a lawful test frequency,
not on the live APRS channel.

The existing Flipper files in `../aprsrx/test/flipper` provide useful cases:

| File | Expected result |
|---|---|
| `aprs_pos.sub` | repeated once as `MYCALL-3*` |
| `aprs_msg.sub` | repeated once |
| `aprs_long.sub` | repeated as `MYCALL-3*,WIDE2-2` |
| `aprs_status.sub` | dropped: no path |
| `aprs_digi.sub` | dropped: first unused hop is `WIDE2-1` |
| `aprs_badfcs.sub` | rejected before the digipeater logic |

Sending the same eligible frame repeatedly inside 30 seconds must produce only
one transmission. After 30 seconds it may be repeated again.

Run the same reception once with `AprsRx` disabled: Digi must still receive and
repeat it. After leaving Digi, APRS RX's unread badge must still include frames
heard during the Digi session. A successful repeat must return to `WAIT` and
decode the next frame, which validates the RX stop/restart around AFSK TX.

In `W12` mode, `aprs_digi.sub` is instead repeated once as
`F1ZZZ-10*,MYCALL-3*`. Press `1` to return to the default `W1` mode.

`test/model.py` checks path replacement, FCS, payload preservation, loop
prevention, resident-log delivery order and the negative cases without
compiling the firmware.
