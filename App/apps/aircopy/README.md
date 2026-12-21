# AirCopy overlay

AirCopy is a paged Fusion overlay. Its compact root owns persistent state and
selects a ready-screen leaf or one of eight transfer leaves. Normal AIR and
K-PLUG reception each use separate HASH and DATA leaves; their TX paths and
both FULL-FLASH directions use one leaf each. The progress renderer is stored
once in the root, leaving the paged leaves to the transfer protocols. The
ready-screen UI remains a replaceable leaf, so its ergonomics consume no
active RAM during a copy. This is important for a full-Flash copy: the receiver
replaces the rest of the app pool while its root and RX leaf continue from
overlay RAM. Its own header and every page from its validated map are
preserved, and its packed UI texts are preloaded into stack RAM before the
transfer.

Controls:

- `1`: switch between receive and send
- `2`: switch between AIR and K-PLUG
- `UP` / `DOWN` (UV-K1: `LEFT` / `RIGHT`, through `nav_dir`/SetNav): memory
  bank, settings and all; LINK also adds the complete external Flash to the
  cycle
- `MENU`: open and start the selected RX or TX transfer screen
- `EXIT`: cancel a running transfer; after a completed or failed transfer, the
  first press returns to the option screen and a second press leaves AirCopy.
  After a successful full-Flash reception, the first press restarts the radio
  immediately so the cloned persistent state is loaded

The status line keeps only the compact AirCopy title and the battery. The body
is deliberately sparse. `RX`/`TX` and `AIR`/`LINK` capsules sit above the
bottom-left range capsule. The fixed `434.50000` frequency, or `UART 460800`,
is right-aligned on the bottom line in Beacon's small frequency font. `MENU`
replaces the selection screen with the dedicated transfer screen.
Before a full-Flash reception, a dedicated destructive-action screen names the
operation, states that restart happens after the copy and gives balanced
`EXIT CANCEL` / `MENU CONFIRM` actions.

AIR always uses the historical Service AirCopy frequency, `434.50000 MHz`,
with narrow bandwidth, and forces `LOW1` for every frame. It never inherits or
changes the user's selected VFO. K-PLUG runs at 460800 baud. On the UV-K10 Pro the resident serial bridge powers down
the GNSS module while the app owns USART1, then restores its earlier state.
When `Settings` or `All` changes persistent settings, the receiver displays a
power-cycle indication because the live resident copy is then older than Flash.
Once a full-Flash receiver has started replacing sectors, it instead requires a
restart. AirCopy itself remains reloadable because all its mapped pages are
preserved. After a successful full clone, `EXIT` restarts the receiver and loads
the newly copied settings and firmware assets. An incomplete clone still
returns to the option screen so it can be attempted again.

During a transfer the progress display deliberately reproduces Service
AirCopy's gauge: unprocessed columns stay empty, already-common blocks are
hatched and blocks actually written are solid. A centred state capsule sits
above the percentage, which is the main 16-pixel information. The `ER`/`RT`
counter only appears, in its own capsule, after the first error or retry. The
lower capsules retain the role, link and selected range. In `All` mode the
range remains identified as `ALL MEM+SET`.
The wire protocol follows the proven resident Service strategy: one HASH frame
compares 24 blocks at once, the receiver returns their difference bitmap in an
eight-word ACK, and each DATA frame carries up to three adjacent 64-byte blocks.
Only different blocks cross the link, and a repeated frame is acknowledged
without being written twice. Both radios therefore draw the same common/copied
map. Full Flash applies the same 24-at-a-time HASH exchange to complete sectors
and sends data only for sectors whose CRC differs.

On normal RX, the reserved 4 KiB transaction sector is erased when the first
different block of a destination sector arrives. Unchanged gaps are copied
from the destination and received blocks are written into that transaction
image in address order. Once the sector image is complete it is verified,
committed to the destination with one erase, and verified again. Intermediate
DATA frames are acknowledged immediately; the final ACK for a sector is sent
only after that atomic commit.

Full Flash gets the capacity and every model-specific sector flag from the
resident firmware. On the UV-K1 that preserves the RF-calibration sector at
`0x010000` and AirCopy's transaction workspace at `0x017000`. Bytes that a
resident flags as belonging to one radio (`APP_FLASH_SECTOR_KEEP`: none on the
UV-K1, the BatCal record of each config bank on the UV-K10 Pro) read as `0xFF`
in the sector CRCs and the DATA frames, and the receiver keeps its own. AirCopy also
preserves the receiver's running installation: the resident service captures
its header sector and every code/assets/log page in its validated page map before launch,
and the RX treats those physical sectors as already common. Protecting only
the header would not be sufficient for this paged app. The raw Flash service
refuses writes to these pages as a second line of defence. Full Flash still
requires a second `MENU` confirmation and freezes the current screen before
replacing a region flagged as resident UI assets. The receiver disarms the
overlay resume journal because the rest of the app pool has been cloned and
its former slot numbers may now identify different apps. The first HASH frame
also carries the physical sector count, so a 2 MiB/4 MiB cross-model clone is
refused before any erase. Use the same firmware build and AirCopy app version
on both radios; `EXIT` restarts the receiver after a successful full clone.

The app requires overlay API level 5 with the `serial` and `flashrw`
capabilities. Compilation and hardware validation are intentionally left to
the project owner. An older development build whose `flash_ctl` lacks the
sector-layout flags can still launch AirCopy, but full-Flash operation is refused
before any erase; installing the current Fusion build enables it.
