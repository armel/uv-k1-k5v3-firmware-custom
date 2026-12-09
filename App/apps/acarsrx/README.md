# ACARS RX

Receive-only VHF ACARS overlay for the Fusion firmware. Its presentation and
controls follow APRS RX: a compact status bar, the tuned frequency, signal
level, scrollable payload text and a message history, kept in flash across
`EXIT` and a switch-off when the app is installed in a big slot (see "History
in flash"). It needs a firmware of API level 5 or later.

## Use

1. Select an AM channel on a local ACARS frequency.
2. Launch **ACARS RX** from Apps.
3. Use **UP/DOWN** to scroll a long message and browse the messages kept,
   **\*** to switch between the normal and compact views, **1** to enable or
   mute the speaker, **F** to switch between decoded and raw payloads, **2** to
   clear the history (in flash too) and counters, and **EXIT** to leave. The
   selected display size and speaker state are saved within 2 s of a change,
   even if the radio is then switched off in the app. To avoid noise bursts
   while waiting, the speaker opens only after a complete ACARS header is
   recognized.

For Paris, start with **131.525 MHz**, then try **131.725 MHz** and
**131.825 MHz**. Reception depends on local traffic, antenna and obstructions.

The normal view uses the regular 18-character font and shows three payload
rows. The compact view uses the 32-character tiny font and shows four rows, as
in APRS RX. The header shows the aircraft address and flight identifier and,
once several messages are kept, a capsule such as `2/30`: the message shown
and those kept, 1 being the newest. A leading `.` used to pad a
six-character registration to the seven-character ACARS address field is
hidden. The label and printable application text follow
below. On downlinks, the four-character message sequence and duplicated flight
identifier are hidden; short blocks are shown from their first payload byte.
ACARS payloads are terse operational messages; many are not intended to be
human-friendly.

Once a message has been received since launch, the bottom line shows the
signal level of the message shown, `RX` for the total number of valid frames
received since launch and `FIX` for the subset that required parity-bit repair
before passing the BCS check.

The decoded view identifies link tests (`Q0`), Media Advisory (`SA`), MIAM
(`MA`) and ARINC 622 ATS payloads (`A6`, `AA`, `B6`, `BA`). For `H1`, it also
extracts the standard sublabel and optional Message Function Identifier, for
example `SUB M1 MFI B6`, before showing the remaining application data. Unknown
labels fall back to their raw payload. This deliberately does not claim to
decode proprietary airline fields or the complete ASN.1 ARINC 622 payload.

While no valid message has been received since launch, the row below the
frequency reports the ADC audio peak-to-peak level and three counters (the
payload area shows the last message kept in flash, if any, else stays
clear): `SYN` for detected ACARS headers, `CRC` for checksum failures and
`PAR` for parity failures. Counters above 99 are displayed as `99+` so the
line always fits. A changing ADC value with `SYN 0` means audio reaches the
application but the modem has not locked.

## History in flash

The last three messages wait in RAM, and the app reads every message through
the firmware's record log (`rec_log`, API level 5, see `app_api.h`). Installed
in a big slot (16 KiB), the app leaves two 4 KiB sectors free behind its 4 KiB
of code, and the log keeps the messages there:

- a message takes the room its text needs: 29 bytes of address, label,
  flight, sublabel, MFI, direction, level and length, then its characters,
  rounded up to 4, behind an 8-byte tag (the power-on it came in and the bytes kept, then an
  end mark written last). The text of a block is 220 characters at most
  (ARINC 618); a downlink's first ten, its sequence number and flight, are
  not kept, as before:

  | Characters | Bytes in flash | Messages a sector | In the two |
  |---|---|---|---|
  | none | 40 | 102 | 204 |
  | 50 | 88 | 46 | 92 |
  | 100 | 140 | 29 | 58 |
  | 220 (the most) | 260 | 15 | 30 |

- the messages go there while the modem waits for a pre-key, never inside a
  block: about 2 ms a message. Until then they wait in RAM and are shown
  first;
- when the next message does not fit in the newest sector, it erases the
  other one first (35 ms typically, 300 ms at worst) and that sector's
  messages, the oldest, are dropped at once: about half of the history. The
  capsule shows it, then climbs again;
- the messages survive `EXIT` and a switch-off (those in RAM are written on
  `EXIT`; a switch-off loses only those not written yet). Reinstalling or
  updating the app erases the slot, its history with it.

The app is packed with `--big-slot` (`APP_FLAG_BIG_SLOT`): UV Studio installs
it in a free big slot, else in a classic one, where it keeps its three
messages in RAM only, lost on `EXIT`. An update stays in the slot the app is
in: to move a copy installed in a classic slot to a big one, delete it, then
install it again.

## Decoder

The BK4829 supplies AM audio but does not decode ACARS. The overlay samples PA4
at 19.2 kHz, mixes the 1800 Hz MSK centre to complex baseband and applies a
half-sine matched filter.

- **Carrier loop.** The MCU runs from its internal RC oscillator, so the sample
  clock may be 1 % off and the tones appear up to 18 Hz away. The loop is wide
  and its integrator fast until the text starts, then both narrow.
- **Bit clock.** The pre-key is a pure tone and carries no bit timing. Once
  data starts, the quadrature rail of each decision is compared with the
  symbols on either side of it; its sign tells an early clock from a late one
  and steps the clock by 1/6 sample before the text, 1/24 sample inside it.
- **Synchronization.** The receiver slides bit by bit onto `SYN SYN` in either
  polarity, which leaves `+` and `*` for the bit clock to settle, then expects
  `SOH`. It accepts ETX and ETB endings and checks odd parity and the complete
  16-bit BCS. Up to two parity-marked bit errors are repaired only when the
  corrected message also has a valid BCS.
- **Slot work.** A leaky run counter follows the pre-key: noise decays to
  zero, the tone ramps up. While it is up, or a block is being received,
  nothing else runs. The key scan costs about four samples, so it waits for
  the modem only; the screen and the battery also wait one second after the
  BK4829 reports an open squelch, unless a key asked for a redraw. Nothing
  waits longer than three seconds.

`test/model_rx.py` mirrors the receiver line for line and is the place to try
any change first. Its tests cover every sample offset of the bit clock against
eight carrier phases, a sample clock from -1.5 % to +1.5 % on a full-length
block, a weak signal, a frame after one second of open-squelch noise, parity
repair, BCS rejection, and the share of idle slots the modem claims.

```sh
python3 -B test/model_rx.py
```

The model and the Flipper files share one transmitter, written from the ACARS
description. A block received off the air has not been checked against them
yet.

## Flipper Zero bench frames

`test/flipper_acars.py` generates Sub-GHz RAW files in `test/flipper/`. The
stock Flipper cannot transmit on the 118-137 MHz aeronautical band, so the bench
files use **433.650 MHz** and OOK. The keyed carrier follows the sign of the
ACARS MSK waveform; the radio's AM detector recovers the square-wave audio and
its audio filter keeps the useful fundamental. The bench waveform uses a
32-byte pre-key to tolerate the extra distortion introduced by OOK; the host
decoder tests continue to cover the standard 16-byte pre-key.

1. Copy the six `.sub` files from `test/flipper/` into `subghz/` on the
   Flipper Zero.
2. Tune the radio to **433.650 MHz AM** and launch ACARS RX.
3. Open `Sub-GHz > Saved` on the Flipper and send one file at a time.

| File | Expected result |
|---|---|
| `acars_basic.sub` | Displays `FLIPPER ZERO ACARS TEST` |
| `acars_long.sub` | Displays a scrollable multi-row message |
| `acars_h1_arinc.sub` | Displays `SUB M1 MFI B6`, `ARINC 622` and the remaining data |
| `acars_etb.sub` | Accepts an ETB-terminated block |
| `acars_repair.sub` | Displays after repairing one parity-marked bit |
| `acars_badcrc.sub` | Remains hidden and increments `CRC` |

Regenerate them with:

```sh
python3 -B test/flipper_acars.py test/flipper
```

Use only a frequency permitted by the Flipper's configured region and keep the
test brief and local. The script rejects the live aeronautical band and values
outside the built-in CC1101 operating ranges.
