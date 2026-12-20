# RF Log

RF Log shows the RX/TX log of the firmware: one row per reception or
transmission, newest first. Each row has its number (1 = the newest), the
channel name or the frequency (bold for a transmission), `RX` or `TX` and a
detail. A horizontal line marks a session: a power-on, or `RfLog` switched on.

The **RF LOG** side-key action opens it (shortcut `rflog`). When RF Log is not
installed, the action shows `N/A`, as it always does in the Service edition,
which has no overlay apps.

The firmware logs while `RfLog` (Radio menu) is `ON`; it is `OFF` by default.
The app shows the log and can clear it whatever that setting; `OFF` in its
status bar says nothing new is being logged. Nothing is logged while the app
runs.

| Key | Action |
| --- | --- |
| `UP` / `DOWN` | scroll one row (held: repeat) |
| `F` then `UP` / `DOWN` | first / last row |
| `*` | detail: duration, S-meter peak (RX) or power (TX), lowest battery voltage |
| `MENU` | filter: ALL, RX, TX (the status bar shows it) |
| long `MENU`, twice | clear the log (`CLEAR LOG` / `SURE?`), any other key cancels |
| `EXIT` | quit |

The firmware keeps the log (1024 entries in external flash, the oldest
overwritten first) and exports it to UV Studio. The app reads it through
`rflog_ctl` (API level 7): `APP_RFLOG_OLDER` / `APP_RFLOG_NEWER` walk the
entries slot by slot and give the 512 newest RX/TX rows, with the channel name
resolved in the config bank the row was logged in; `APP_RFLOG_CLEAR` erases
the log. The app never knows where the log lies in flash (it differs between
the UV-K10 Pro and the UV-K1), and it rebuilds its page from the newest row at
each move: a walk of the whole log takes a few tens of milliseconds.
