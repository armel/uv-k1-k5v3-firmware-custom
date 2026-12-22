# PMR446

The 16 analogue PMR446 channels in one screen: scan, listen, talk, CTCSS/DCS per
channel, decoding of the received code, and an emergency key for channel 7
code 7. UV-K1 and UV-K5 V3, Fusion v8 (API level 5). Everything is in the app: the
resident firmware is unchanged.

> Ported from the UV-K10 Pro, where it was tested on 22 December 2026 (version
> 0.7). Not tested yet on a UV-K1 or a UV-K5 V3.

> PMR446 is reserved for approved handhelds with a fixed antenna and at most
> 500 mW ERP. The UV-K1 and the UV-K5 V3 have a removable antenna and are not
> approved for it: receiving is the normal use, transmitting is the operator's
> responsibility.
> The channels are held to the 500 mW step; the emergency key and the Konami
> code go well above it.

## Screen

Channel number and frequency; RX and TX codes; level (dBm) and power; state and
last code received; then one column per channel, 1 to 16 from the left: a dot
until it is measured, then its last level above the noise (4 dB per pixel),
solid when a carrier was heard since the scan started. The current channel is
underlined. One receiver: only the tuned channel is measured. CTCSS tones show their PMR446
number and frequency (`07 85.4`), DCS codes their octal value (`D023N`).

`RX`: audio on. `CODE?`: a carrier without the RX code, muted. `TX OFF`: the TX
lock or the battery forbids transmitting.

## Keys

| Key | Action |
|---|---|
| UP / DOWN (UV-K1: LEFT / RIGHT, as `SetNav`) | previous / next channel, with SCAN between 16 and 1, or change the selected field |
| 1 to 9, then 0 to 6 after 1 | channel (1 then 2: channel 12) |
| `*` | scan on / off; on a code: OFF, CTCSS, DCS normal, DCS inverted |
| MENU | select: channel, RX code, TX code, power |
| `#` | sync: the code received becomes the RX and TX code of the channel; with none measured, the RX code is copied to TX |
| PTT | talk, 180 s at most |
| SIDE1 | monitor: audio on whatever the squelch and the code |
| SIDE2 (blue side key on the UV-K10 Pro) | emergency: channel 7, TX 85.4 Hz (code 7), RX without code, full power (High, about 5 W); again to go back |
| EXIT | stop the scan, leave the emergency, the field, then the app |

Konami code: `2 2 8 8 4 6 4 6 SIDE1` offers every power step up to High
(about 5 W) on all channels and selects High, until the app is left. Select the
power field first (MENU three times), or these keys change the channel. The TX
lock and the 180 s time-out still apply.

The emergency key only changes the channel: it does not transmit until PTT.

During a scan, `*`, MENU, EXIT or PTT stay on the current channel; the arrows
go to channel 16 or 1. The scan stops on a carrier, stays 3 s after it ends, and passes after 2 s if
the channel has an RX code and the carrier does not carry it.

Settings (channel, power, codes of the 16 channels) are saved.

The received CTCSS/DCS code needs no key: it is measured whenever a carrier
opens the squelch, once per carrier, and shown on the state line.

## How it works

- `beam_prepare` gives a temporary VFO at 434.5 MHz, whose squelch and PA
  settings serve at 446 MHz (same band). The user's VFO is not touched.
- The app writes the frequency (REG_38/39) and subtone registers (REG_51, 07,
  08) itself, with the firmware's values.
- TX: `tx_prepare` sets the transmitter up at 434.5 MHz with PA_ENABLE off; the
  app cuts the PA bias, moves to the channel, then turns the PA on. A short
  leak at 434.5 MHz is possible in between: to be measured.
- `tx_state` would judge 434.5 MHz, so the app reads the radio's TX lock and
  refuses when it forbids 446 MHz. The lock numbers are those of the Fusion
  preset. A per-channel TX lock does not apply here.
- The chip checks one code or measures an unknown one, not both: with an RX code
  set, a carrier without it is measured after 0.8 s.
- An inverted DCS code is received as the normal code it is equivalent to.

Power steps are the firmware's nominal values, set at 434.5 MHz.

## Build and tests

    ./compile-app.sh pmr446
    clang -o /tmp/t App/apps/pmr446/test/test_css.c App/dcs.c && /tmp/t
    python App/apps/pmr446/test/sim_app.py    # unicorn, pyelftools, built Fusion

`test_css.c` compares the code helpers with `App/dcs.c`. `sim_app.py` runs the
app on the built firmware with a model of the radio chip, and checks that no
carrier leaves the 16 channels.
