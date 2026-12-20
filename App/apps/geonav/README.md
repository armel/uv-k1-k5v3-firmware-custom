# GeoNav

GeoNav is a target-snapshot navigation overlay for the Fusion firmware. It shows the
bearing and approximate surface distance from the current home position to the
last position decoded by a supported receiver application. On the UV-K10 Pro,
the onboard GNSS fix has priority; a recent K5Viewer position is the next live
source. Otherwise the APRS profile position is the fallback home position.
While GeoNav is open it checks the live source once per second, follows a moving
fix, and keeps the last live point across a short loss instead of jumping back
to the stored fallback.

The left half is an azimuth dial, north up: a radial from home ends in an
arrow on the graduation at the target azimuth, and the target sits on it at
scale. The dotted range ring follows a 1-2-5 sequence so the target always
stays inside the dial. The right half shows the distance in large digits,
then `AZ` (whole degrees and 16-point direction), the target altitude, `EL`
(elevation over a flat horizon, for pointing an antenna) and `SCALE`, the
radius of the dotted range ring. The target identifier is shown in the status
line. Altitude and elevation are shown as `--` when the source packet has no
altitude.

## Use

1. Enable the onboard GPS on an UV-K10 Pro, connect a supported GPS to K5Viewer,
   or set fallback latitude and longitude in **APRS Edit**. The stored fields
   belong to the mutable **APRS** profile; GeoNav reads the same profile
   through the configuration proxy and never creates a second home-position
   setting. A live GPS fix is kept in RAM only.
2. Decode a position in **Sonde**, **Sonde RS41**, **Sonde M10**, **Sonde M20**
   or **Sonde MRZ**, or receive a Mic-E or uncompressed position in **APRS RX**.
   Opened from the menu, GeoNav shows `NO TARGET` / `From Sonde/APRS RX`.
3. Press `MENU` in the receiver application to open GeoNav.
4. Press `EXIT` in GeoNav to return to that receiver application.

Only one overlay runs at a time, so GeoNav displays the handed-off snapshot;
the receiver resumes when GeoNav returns to it. GeoNav hands the source message
back on `EXIT`, so a sonde application shows its last frame again. APRS RX keeps
its history in stack RAM, so it resumes with an empty history.
