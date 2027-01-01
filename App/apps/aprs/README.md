# APRS — unified application

`APRS.app` brings together in a single application the features previously
split between APRS RX, APRS TX, APRS Edit and APRS DIGI, and adds APRS
messaging with acknowledgement tracking.

It can:

- receive and browse the frames recorded by the resident decoder;
- transmit a position beacon;
- compose an APRS message and wait for its `ackNN`;
- edit the station callsign (`MyCall`), SSID, fallback position, path, symbol and comment;
- repeat `WIDE1-1` (and optionally `WIDE2-1`) frames as a fill-in digipeater;
- silently provide the periodic beacons and automatic ACKs requested by the
  firmware in the background.

The application is **paged**. The former `APRS RX.app`, `APRS TX.app`,
`APRS Edit.app` and `APRSDIGI.app` applications are no longer required. GeoNav
remains optional; APRS RX uses it only to open a received position on a map.

## Resident settings

Four firmware settings, in the Radio menu, complement the application:

| Setting | Function |
|---|---|
| `MyCall` | The station callsign, up to 10 characters (`A`-`Z`, `0`-`9`, `/`), shared by the apps. The APRS EDIT `Call` line edits the same setting |
| `AprsRx` | Listen for and log APRS frames in the background, even while the application is closed |
| `AprsAk` | Automatically acknowledge numbered messages addressed to the station |
| `AprsBn` | Continue in the background using the beacon interval saved by APRS TX |

Opening APRS RX starts the decoder even when `AprsRx` is disabled. After the
application closes, however, listening continues only when `AprsRx` is
enabled.

## General navigation

The three operational screens form a cycle. APRS Edit and APRS DIGI are modal
screens opened from the current one.

The UV-K1 has no `A/B`, `BAND` or `V/M` key: its side keys stand for them, and
work the same way on the UV-K10 Pro. `SIDE1` is `A/B`, a short press on `SIDE2`
is `BAND`, and holding `SIDE2` for about half a second is `V/M`. The side keys
do nothing else in the application. A side key still held from the shortcut
that opened the application is ignored.

| Key | Function |
|---|---|
| `A/B` (`SIDE1`) | APRS RX → APRS TX → APRS MSG → APRS RX |
| `BAND` (short `SIDE2`) | Open APRS Edit from RX, TX or MSG |
| `V/M` (long `SIDE2`) | Open APRS DIGI from RX, TX or MSG |
| `EXIT` from the APRS Edit index | Return to the screen that opened the editor |
| `V/M` (long `SIDE2`) or `EXIT` from APRS DIGI | Stop the digipeater and return to the opening screen, or RX after a restart |
| `EXIT` from RX, TX or the MSG index | Close APRS completely |
| `PTT` | No APRS action; PTT never starts a transmission |

`A/B`, `BAND` and `V/M` are disabled inside APRS Edit and inside a field of
APRS MSG; `A/B` and `BAND` inside APRS DIGI. While editing a field, first
confirm or cancel it to return to the index.

## APRS RX

APRS RX displays frames from the resident log, with the newest frame numbered
`1`. A new frame is shown immediately from its first row. The body can use the
normal or compact character view.

The screen decodes Mic-E positions and uncompressed APRS positions. It shows,
when available, the source, destination and path, position, speed and course,
the 20×20 symbol, frequency and frame RSSI. An overlay without a dedicated
bitmap uses its alternate-table base glyph with a framed 3×5 qualifier in the
top-left corner; dedicated combinations such as `E0` and `YY` stay unchanged.

| Key | Function |
|---|---|
| Hold `UP` / `DOWN` | Scroll vertically through the frame body |
| `UP` at the first row | Show the newer frame |
| `DOWN` at the last row | Show the older frame |
| `*` | Toggle the normal/compact view |
| `1` | Enable or disable the speaker, automatically gated by the squelch |
| `2` | Immediately erase the complete resident APRS log |
| `M (MENU)` | Open the displayed frame's decoded position in GeoNav, when usable |
| `A/B` (`SIDE1`) | Switch to APRS TX |
| `BAND` (short `SIDE2`) | Edit the profile in APRS Edit |
| `EXIT` | Close APRS |

The normal/compact choice and speaker state survive screen changes within
APRS, but are not retained after the application closes completely.

## APRS TX

APRS TX builds an AX.25 beacon from the current profile. A recent GPS position
temporarily replaces the fallback position but never modifies the profile.
Without a usable GPS position, the latitude and longitude configured in APRS
Edit are used.

`M (MENU)` is the only manual transmit key. `F` reverses the action of the next
`1`, `2` or `3` key. Pressing `F` a second time cancels that state.

| Key | Function |
|---|---|
| `M (MENU)` | Immediately transmit the displayed beacon |
| Hold `UP` / `DOWN` | Scroll through the frame preview |
| `1` | Increase the modulation level by 4, from 10 to 127 |
| `F`, then `1` | Decrease the modulation level by 4 |
| `2` | Increase the twist, up to `+8` |
| `F`, then `2` | Decrease the twist, down to `-4` |
| `3` | Cycle through `OFF`, 1, 5, 15, 30 and 60 minutes, then back to `OFF` |
| `F`, then `3` | Disable the periodic beacon immediately |
| `*` | Toggle the normal/compact preview |
| `A/B` (`SIDE1`) | Switch to APRS MSG |
| `BAND` (short `SIDE2`) | Edit the profile in APRS Edit |
| `EXIT` | Close APRS |

The upper capsule shows the selected interval (`1m`, `5m`, etc.) and displays
`TRANSMIT` during transmission. The bottom row shows the level, twist and
number of frames sent since launch.

The interval runs while the TX screen remains open. After the application
closes, the firmware continues it silently only when `AprsBn` is enabled. The
level, twist, display mode and interval are persistent and shared by visible
and silent transmissions.

## APRS MSG

APRS MSG composes a message addressed to an APRS callsign. It is laid out and
driven as APRS Edit: an index of three entries, `To`, `Text` and `Send`, with
the selected one shown on the right. The destination accepts up to nine
characters in `CALL` or `CALL-SSID` form, the message body 67 characters.

### Index

| Key | Function |
|---|---|
| `UP` / `DOWN` | Select an entry; hold to repeat |
| `M (MENU)` on `To` or `Text` | Open the field |
| `M (MENU)` on `Send` | Send the message |
| `A/B` (`SIDE1`) | Return to APRS RX to browse complete frames |
| `BAND` (short `SIDE2`) | Edit the profile in APRS Edit |
| `V/M` (long `SIDE2`) | Open APRS DIGI |
| `EXIT` | Close APRS |

`Send` shows the destination, the transmit frequency and, in the bottom
capsules, the message identifier (`ID 07`) and the attempts made (`TRY 2/3`),
or `Set To` / `Set Text` when one is missing.

### Editing a field

| Key | Function |
|---|---|
| `M (MENU)` | Confirm the field, then return to the index |
| `EXIT` | Discard the changes to the field, then return to the index |
| `UP` / `DOWN` (`LEFT` / `RIGHT` on the UV-K10 Pro) | Move the cursor, wrapping at both ends; hold to repeat. `LEFT` goes back and `RIGHT` forward; on the UV-K1 the direction follows `SetNav` |
| `0`…`9` | Multi-tap or numeric input, depending on the current mode; hold for the digit |
| `*` in `To` | Toggle between `ABC` and `123` |
| `*` in `Text` | Cycle through `ABC`, `abc` and `123` |
| `F` | Erase the character before the cursor |

A character is inserted at the cursor, which stays on a multi-tap character
until it settles. As in `Call` and `Comm.` of APRS Edit, the character under the
cursor is in bold; a space or the end of the text shows an underline. The bottom
capsules show the length and the input mode.

The multi-tap keypad uses these groups:

| Key | Characters |
|---|---|
| `0` | space `(` `)` `/` `:` |
| `1` | `.` `,` `?` `!` `-` |
| `2`…`6` | `ABC`, `DEF`, `GHI`, `JKL`, `MNO` |
| `7`…`9` | `PQRS`, `TUV`, `WXYZ` |

The destination must contain uppercase letters, digits and at most one dash,
which cannot be the first or last character. On the destination, `1` types the
dash directly and `0` does nothing in `ABC` mode. A wrong destination cannot
be confirmed (`Invalid value`).

While a key is down or a character is settling, the keypad takes priority over
the receiver: a frame arriving at that moment may be lost.

Each message receives a two-digit identifier from `01` to `99`. It is sent up
to three times with the same identifier, 30 seconds apart, stopping as soon as
a matching `ackNN` arrives. After the third transmission, another 30 seconds
without an acknowledgement changes `WAIT ACK` to `NO ACK`. Opening a field,
sending again or leaving Messages cancels the pending retries and advances the
identifier; browsing the index does not. An `ackNN` frame addressed to our
callsign and matching the latest identifier changes the state to `ACK`.

The state shows in a capsule in the status bar: `TRANSMIT`, `WAIT ACK`, `ACK`,
`NO ACK`, `Set MyCall` when the radio's `MyCall` is empty or not a valid AX.25
source callsign (1-6 letters or digits, no `/`), or `NOT SENT` for an emission
failure.

The destination, the text and the identifier are kept in the application's own
record log: they survive `EXIT` and a switch-off, but not an update of the
application. They are saved when a field is confirmed and when a message is
first sent, so that the next launch does not reuse its identifier.

### Automatic acknowledgements

With `AprsAk` on, a numbered message addressed to the station is acknowledged
while APRS RX or APRS MSG is open, without leaving the application: the ACK
goes out once the channel has been clear for 300 ms and no key is down. The
transmission takes under a second, then the screen carries on; APRS MSG keeps
the field being typed and a pending `WAIT ACK`. The ACK is given up 30 seconds
after the message, the sender's next repeat asking for it again. On APRS TX
and APRS Edit the receiver is off; APRS DIGI does not send it, the firmware does
if the application is closed in time.

## APRS DIGI

APRS DIGI is a deliberately limited fill-in digipeater on the firmware's APRS
receiver, which it runs whether or not `AprsRx` is enabled. The first launch
uses `W1`. Press `1` to switch modes. The status bar shows the current choice.

- `W1` accepts only `WIDE1-1`.
- `W12` accepts both `WIDE1-1` and `WIDE2-1`.

Switching the radio off in DIGI resumes the digipeater on power-up with the
saved mode. Only newly received frames can be repeated. To stop DIGI, press
`EXIT` or `V/M` (long `SIDE2`). After a restart this returns to RX. The next
ordinary launch opens RX and keeps the mode for the next visit to DIGI.
Switching off in RX, TX, MSG or Edit reopens RX.

The firmware may take two seconds to log a change. If the resume journal
fills up, close APRS normally to commit the latest settings. Holding a key
or PTT at power-up skips automatic launch for that boot. The next manual
launch can still open DIGI because the saved setting remains active.

Both modes follow the same rules.

- the first unused path address must be `WIDE1-1`, or `WIDE2-1` in `W12`;
- it is replaced in place by the digipeater callsign with SSID 3 and the H
  bit; source, destination, remaining path and information are kept, and the
  FCS is recalculated;
- the eight most recent logical packets are suppressed for up to 30 seconds,
  ignoring path and FCS;
- a frame already carrying this digipeater callsign with its H bit is dropped,
  as is a frame longer than 255 bytes;
- only one frame waits for transmission. The channel must stay squelch-closed
  for a randomized 100-227 ms first, so set a non-zero squelch; the frame is
  dropped after 3 seconds, or cancelled when another digipeater is heard
  repeating it meanwhile.

The digipeater identifies as the radio's `MyCall` callsign with SSID `-3`; the
profile SSID is
ignored, so it never shares the beacon's address. Repeats use the APRS TX
level and twist, and do not count in its `sent` figure. Frames heard while
the digipeater runs stay unread for APRS RX.

The screen shows the digipeater callsign, the accepted UI frames (`RX`) and
transmitted repeats (`DIGI`), then logical duplicates (`DUP`) and every other
drop (`DROP`), the receive frequency and the RSSI of the last decoded frame.
The state capsule reads `WAIT`, `HOLD` (a frame waits for a clear channel),
`TX`, `DENIED` (transmission refused) or `Set MyCall` (no usable callsign: the
page then only waits for `V/M` or `EXIT`).

| Key | Function |
|---|---|
| `1` | Switch between `W1` and `W12` |
| `V/M` (long `SIDE2`) / `EXIT` | Stop the digipeater and return to RX, TX or MSG |

`WIDE2-2` and all higher hop counts remain unsupported. The bench tests in
`../aprsdigi/README.md` apply unchanged.

## APRS Edit

APRS Edit has a seven-entry index: `Call`, `SSID`, `Lat`, `Lon`, `Path`,
`Symbol` and `Comm.`. It modifies the profile owned by `APRS.app`; no separate
APRS Edit application is required.

### Index

| Key | Function |
|---|---|
| `UP` / `DOWN` | Select a field; hold to repeat |
| `M (MENU)` | Open the selected field |
| `EXIT` | Return to RX, TX or MSG, depending on the originating screen |

### Editing a field

| Key | Function |
|---|---|
| `M (MENU)` | Confirm and save the field, then return to the index |
| `EXIT` | Discard all changes to the current field, then return to the index |
| `UP` / `DOWN` | Move the cursor or cycle through values, depending on the field |
| `F` | Erase the character before the cursor in `Call` or `Comm.`, or clear a symbol overlay |
| `*` | Change the input mode or hemisphere, or cycle a symbol overlay |
| `0`…`9` | Enter a character or value, or jump through the symbol list |

Each field behaves as follows:

| Field | Controls and use |
|---|---|
| `Call` | The radio's `MyCall` callsign (also in the Radio menu), up to 10 characters; `Set MyCall` when empty. MENU writes it for every app. APRS can send only 1-6 letters or digits (the AX.25 limit), so `F4XXX/P` gives `Set MyCall`: use the SSID instead. Uppercase multi-tap input; `*` toggles `ABC`/`123`; holding a number key inserts its digit directly |
| `SSID` | `0`…`9` sets the value directly; `UP`/`DOWN` covers the full 0…15 range |
| `Lat` / `Lon` | Number keys replace the current digit and advance; `UP`/`DOWN` moves the cursor; `*` toggles N/S or E/W. An invalid coordinate cannot be confirmed |
| `Path` | `UP`/`DOWN` cycles through `DIRECT`, `WIDE1-1`, `WIDE1-1,WIDE2-1`, `ARISS`, `WIDE2-2` and `WIDE1-1,WIDE2-2` |
| `Symbol` | `UP`/`DOWN` cycles through the 49 base symbols; `0`…`9` jumps to positions 1, 6, 11…46. On an alternate-table (`\`) base, `*` cycles no overlay, `0`…`9`, `A`…`Z`; `F` clears it. The selected pair and the framed 3×5 tag are previewed exactly as transmitted |
| `Comm.` | 64 editable comment characters; `*` cycles through `ABC`, `abc`, `123`; holding a number key inserts its digit directly |

Each confirmed field is saved independently. `EXIT` inside a field restores
the snapshot taken when it was opened without cancelling fields confirmed
earlier. The preset comments formerly opened with PTT in the standalone APRS
Edit application are not part of the unified application; PTT remains
inactive.

## Silent operation

The resident firmware contains neither a complete APRS frame builder nor an
AFSK transmit modem. It retains:

- the RX demodulator and frame log;
- direct-message detection;
- beacon and ACK deadlines;
- channel access, radio guards and power-save handling.

When a beacon or ACK becomes due, the firmware launches `APRS.app` as a silent
service. The application takes exactly one job, loads its transport bank,
builds the frame, checks transmit permission one last time, modulates the frame
and returns the result to the firmware. No screen, backlight or visible
application change is produced.

The firmware cannot launch it while an application is open. APRS RX and APRS
MSG then take the pending ACK themselves (`APP_APRS_TAKE_ACK`), after the same
channel access and transmit checks. `test/inapp_ack.py` runs that firmware code
on the host. An older firmware refuses the operation and sends the ACK after
the application closes, as before.

## Technical organisation

The paged root owns the single event loop. Seven leaves are loaded in turn:

1. RX display and controls;
2. message composition;
3. TX display and controls;
4. the AX.25 codec and AFSK modem shared by beacons, messages, ACKs and
   digipeated frames;
5. the profile editor's input and validation;
6. the profile editor's renderer, loaded only when a redraw is pending;
7. the digipeater: its policy, duplicate suppression and display.

One workspace is shared by all screens. The large RX, TX, Edit and DIGI
objects form a union on the stack, while leaf-local states share one 48-byte root slot. The
root's state is linked apart (`.app_bss`, NOLOAD): the loader zeroes the
overlay before copying the root in, so it takes no bytes of the image. The
root also holds what several leaves would otherwise each carry: the page
header (UI texts, title capsule, battery), the receiver stop shared by RX and
Messages, and the string copy. The
resident APRS parser exposes the ID of the newest direct ACK, so the Messages
leaf does not duplicate its AX.25 address and frame parsing. The
49 20×20 symbols are stored as exactly 400 bits each and expanded directly
into the framebuffer. Small icons and fixed AX.25 addresses remain in the
assets so they do not consume paged code space. The generic overlay frame is
an APRS asset; its character uses the firmware's existing asset-backed 3×5
print service.

The message draft is one 80-byte record of the application's record log
(`rec_log`), which takes a 4 KiB sector of its own in the app pool: 46 saves
fit before it is erased.

The persistent profile occupies 110 bytes followed by five bytes of settings.
Bits 7 and 6 of the TX view byte store DIGI active and W12 respectively.
The original view values (0 and 14) leave both flags clear. The callsign
comes from `MyCall`. GeoNav can read the profile through the normal
configuration proxy without owning a second copy of the station settings.

The digipeater's state, its queued frame first, takes the page union as is:
it survives the transport bank, which the root loads to send that frame with
the shared modem before resuming the page. The modem therefore sends the
frame that opens the union, `tx.frame` or `digi.frame`.
