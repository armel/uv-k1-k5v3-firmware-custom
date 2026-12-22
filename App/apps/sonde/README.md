# Sonde

Receive-only radiosonde decoder: Meteomodem **M10** and **M20**, **MRZ-N1 /
MP3-H1** and Vaisala **RS41** in one paged app, with an automatic search
that finds which one is on the air. It replaces the four 4 KiB apps Sonde M10,
Sonde M20, Sonde MRZ and Sonde RS41, which were each at 99 % of the overlay.

It requires API level 5 (paged apps) and the app pool: its code takes as
many 4 KiB pages as it needs. For a firmware without paging, keep the four
former apps.

## Status

Version 1.0: the four former apps' decoders, unchanged, behind one screen.
Each type keeps its former app's receive path, sample-loop timing and
screen. Built and checked on the radio.

New compared with the former apps:

- the type is chosen in the app (`0`, `UP` / `DOWN`), and saved;
- `Auto` tries M10, M20, MRZ and RS41 in turn, 2.5 s each, until one
  decodes; it stays on that one while frames come and for 10 s after the last
  one, then searches again. The type that decoded is saved, so the next
  launch starts the search with it;
- `7` (QR Map) works with every type (RS41 only before).

## Radio setup

1. Tune the VFO to the sonde's frequency in FM wide mode (400-406 MHz for
   operational weather sondes).
2. Launch **Sonde**. The title shows the mode and the decoder in use:
   `Sonde RS41` for a chosen type, `Auto M10` while the search tries or holds
   M10.
3. If a nearby sonde overloads the receiver, use key `3` for more front-end
   attenuation.

The receive path is the former apps' one, the same for the four types:

```
RF -> BK4829 RAW, wide IF (REG_43 0x7E2C) -> AF bypass (REG_47 0x6942)
   -> PA4 ADC at 19.2 kHz -> decoder of the chosen type -> telemetry
```

## Keys

| Key | Action |
|---|---|
| `0` / `F`+`0` | Next / previous mode: M10, M20, MRZ, RS41, Auto, saved |
| `UP` / `DOWN` | Next / previous mode, as `0` / `F`+`0`, in the direction of `nav_dir` (UV-K1: LEFT/RIGHT, according to `SET_NAV`) |
| `1` | Speaker on/off, saved |
| `2` / `F`+`2` | Tune +5 / -5 kHz, up to +/-50 kHz, saved |
| `3` / `F`+`3` | Cycle attenuation forward / backward (0, 6, 15, 27 dB, two bypass gains), saved |
| `4` | Restore the VFO frequency |
| `5` | Decode beep on/off, saved |
| `7` | Show the position as a QR code in QR Map once a position is decoded; its `EXIT` starts Sonde again, with an empty screen |
| `MENU` | Open GeoNav once a position is decoded; its `EXIT` comes back here with the last frame |
| `F` | Arm/disarm the reverse action for the next key |
| `EXIT` | Quit |

## Screen

The former apps' screen. Title: the mode and the decoder. Body, four fixed
rows, a missing field leaving its row blank:

1. the position, 4 decimals (about 11 m), or `no position`;
2. `ALT …m VS±…` (altitude, vertical speed);
3. `HS …m/s HDG …` (horizontal speed, heading);
4. the sonde's own sensors: `T …C RH …%` (M10, M20, MRZ) or `BAT …V` (RS41).

The serial number is in bold on the top line, above these rows. The footer
gives the frequency and offset, the RSSI, the frame count and the
attenuation. Each valid frame flashes the green LED twice and, with key `5`,
beeps once.

What each decoder reads, and what it leaves out (M10+ frames, RS41
Reed-Solomon and PTU, ...), is unchanged: see the former apps' READMEs,
[sondem10](../sondem10/README.md), [sondem20](../sondem20/README.md),
[sondemrz](../sondemrz/README.md) and [sonders41](../sonders41/README.md).

## Design

The 4 KiB overlay holds a resident root and one of five leaves at a time, in
a window at its end (`LEAF_WIN_SIZE` in `build.sh`):

- **root** (`sonde_app.c`): radio set-up and restore, configuration, the
  sample loop (one 19.2 kHz sample, the key poll, the redraw decision), and
  the radio services the keys use (tune, attenuation, audio path). The
  loaded decoder's state (860 B at most) is on its stack.
- **leaf 0** (`leaf0.c`): the keys and the whole screen.
- **leaves 1-4** (`leaf1.c` to `leaf4.c`): one decoder each, M10, M20, MRZ,
  RS41. Each leaf includes the former app's decoder source as is
  (`../sondem10/decm10.c` ...) and adds what the former app did around it:
  the M10 and M20 sensor conversions, and the conversion of M20's flags and
  of RS41's layout to the common one (`sonde_fix_t`, GeoNav's 32 bytes).

A decoder leaf opens with its `sonde_ops_t` (init, rearm, push, state,
parse), which `app.ld` places first, so the root finds whichever decoder is
loaded at the window's address. While it samples, the window holds the
decoder: no leaf is loaded per sample. A redraw loads leaf 0 then the decoder
again (a few milliseconds each). The former apps stopped sampling for their
redraws as well and rearmed their decoder after it, so the decoders see the
same gaps, slightly longer.

The per-type timing of the former loops is kept in the root's `timing`
table: a key poll every 40 ms (RS41 20 ms), a redraw every 240 ms without
frames (MRZ 2 s), no key poll around the next expected M10 / M20 header, and
the RS41 key polls inside a frame where a held sample is harmless (its
`state` is `SONDE_HOLD` there). MRZ now stops its periodic redraw while
frames come, as the three others did.

Configuration: speaker, beep, attenuation, offset, mode and decoder, 12
bytes. The former apps' settings are not imported: they were per app, and
the defaults (attenuation 27 dB, no offset, speaker and beep off, Auto) are
theirs.

## Build

From the repository root (performed by Armel):

```bash
./compile-app.sh sonde
```

Built alone, the report details the root and each leaf against the window
and the code area, and gives the range of `LEAF_WIN_SIZE` that fits. The
decoders' host tests stay in the former apps' folders and cover the same
sources.

UV Studio installs it in any free slot of the app pool, with the pages its
code needs (over 4 KiB). From the command line:

```bash
python3 App/apps/install_app.py /dev/cu.usbmodemXXXX build/Apps/Sonde.app --verify
```

## Version

Current: **v1.0**.
