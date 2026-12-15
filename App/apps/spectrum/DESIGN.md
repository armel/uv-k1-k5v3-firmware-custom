# Spectrum as a paged overlay app: implementation notes

Port of `App/app/spectrum.c` (Fusion build: F4HWN_SPECTRUM, SCAN_RANGES,
no BYP/RAW, K5VIEWER) to a paged app in the app pool. It requires API level 5:
paging, and the radio operations, its resident RX-state and settled-RSSI ones
included. Built and checked on the radio.

## Why the split matters

The per-tick hot path (key poll, one scan step, one LCD page) and the curve
render (every 20 ticks) together exceed the 4 KiB overlay. A leaf swap costs
~1-2 ms/KiB (copy + bitwise CRC), so the steady state must not swap.

## Split

- **Root** (resident, target <= 2512 B with a 1584 B leaf window): `app_main`
  (state on its stack, LIFE leaf in and out), tick loop, key polling (counter
  3/16, MENU short on release / long at 16), scan engine (Scan, SetFScan,
  GetRssi, SetRssiHistory, interlace, UpdateScan, peak collection), the listen
  countdown (`listenT`, with the 1 ms delay only there, as the original),
  ToggleRX, RelaunchScan / RearmRuntimeState / ResetBlacklist, Rssi2PX + iSqrt
  (shared), render dispatch, blit_page one page per tick, viewer_update after a
  render, division trampolines, memset/memcpy.
- **Big state on app_main's stack** (~1 KiB, ~4.8 KiB free in Fusion):
  rssiHistory[128], peakHoldY[128], peakHoldAge[64], text cache (fb lines 0,
  1, 6 = 384 B), status-line channel-name bitmap (73 B), blacklist[15].
- **Leaves** (window 0x630, `LEAF_WIN_SIZE` in build.sh; 0x5B0 left the curve
  leaf 8 B):
  0. CURVE: BuildTopY/Interpolate/Smooth/CalcCrest/DrawSpectrumCurve/
     DrawTicks/DrawArrow/trigger line, then OR of the text cache. Stays loaded
     while scanning: no swap in the steady state.
  1. TEXT: DrawF + DrawNums into the text cache, channel name (api->mr scan,
     cached by frequency, looked up while listening only) and the status line
     (name, battery). `sp_text_update` does both in one load: the labels when
     they changed, the status line when redrawStatus is set or after 4096
     ticks, as the original.
  2. KEYS: OnKeyDownCommon + OnKeyDown + ResetSpectrumToDefaults.
  3. STILL: RenderStill (RSSI meter, gain menu).
  4. INPUT (aux): OnKeyDownStill, frequency input render + keys.
  5. LIFE: the whole start-up (defaults, cfg_load or, on the first run, the 8
     bytes at 0x00A148 read with sys_storage_read, register backup, the
     original init order ToggleRX(false) -> RADIO_SetModulation ->
     SetFilterBandwidth -> RearmRuntimeState), then on exit cfg_save, register
     restore and DeInit. Keeping it out of the root leaves the root its margin.
  6. RUNTIME: scan restart, peak/auto-trigger decision, completed-sweep
     finalization, listen measurement (squelch close, CSS tail). These are
     cold transitions; the per-measurement scan loop remains resident.

## Assets

`gen_assets.py` (step 1 of `build.sh`) writes `spectrum_assets.bin`, packed
in the slot's header sector, and `spectrum_assets.h`, the offsets the sources
include through `spectrum_app.h`. The 102 B hold what the TEXT and STILL
leaves printed from their own tables: the modulation and bandwidth labels
(`sp_mode_labels`, both leaves), the automatic-mode label of the status line,
and the gain menu, one record per item (its name, then the dB of each value of
its REG_13 field). Each is read with `asset_read` into the buffer it is
printed from. The small numeric tables (`scan_steps` in the root, the margins,
S-meter limits and REG_43 values) stay in the code: a read costs more code
than they take.

## API additions (level 5, unreleased)

`int32_t (*radio_ctl)(uint8_t op, uint32_t arg, void *out)`, one multiplexed
service like `mr()`, for what depends on the radio model or resident state:
`APP_RADIO_INFO` (fills `app_radio_info_t`: scan range start/stop, band-table
f_min/f_max, dBm correction, VFO modulation, modulation count, BLTime),
`APP_RADIO_RX_PATH` (PickRXFilterPathBasedOnFrequency, REG_33 is mirrored in
RAM), `APP_RADIO_MODULATION` (RADIO_SetModulation), `APP_RADIO_AGC`
(RADIO_SetupAGC), `APP_RADIO_FILTER` (BK4819/BK4829 SetFilterBandwidth differ),
`APP_RADIO_BRIGHTNESS` (BACKLIGHT_SetBrightness min/max). Everything else goes
through bk_read/bk_write, rx_freq (the loader pins RX to the TX VFO), ticks_ms.
`APP_RADIO_SPECTRUM_RX` (Spectrum's resident RX state) and
`APP_RADIO_RSSI_SAMPLE` (a settled raw RSSI) complete it.

## Behaviour notes

- Toggle GPIO6 through the resident driver like Spectrum does: on the K10,
  where that pin is BT_EN, the BK4829 driver lights the green RX LED instead
  (BK4829 GPIO2).
- get_key turns the backlight on at every poll while a key is held: apply the
  SIDE2 brightness toggle on key release.
- backlight_update consumes the 500 ms timeslice: the >128-step refresh uses
  ticks_ms instead. BLTime now applies inside the spectrum (it did not before).
- Resume after power-off is the overlay journal's, not CURRENT_STATE 4/5.
- UP/DOWN go through `nav_dir`: on the UV-K1 they follow the SetNav setting,
  as the resident `GetDirection()` did; the K10 loader keeps them fixed.
- No `--screensaver`: the resident analyser has none, and the saver would draw
  over the page the root blits every tick.
- REG_43 while scanning gets the low byte of `scanStepBWRegValues`, as the
  resident `uint8_t GetBWRegValueForScan()` writes it (leaf6 and the
  `APP_RADIO_SPECTRUM_RX` table both). Writing the full 16-bit values would
  change the scan filter for steps >= 5 kHz: one table each to revert.
- 8.33 kHz step: frequencies are normalised like `FREQUENCY_RoundToStep(f,
  833)` (aviation channel grid), not by a plain modulo.
- The resident unlock of the keys after 500 ms on sweeps over 128 steps is not
  ported: the interlaced passes clear `preventKeypress` every ~128 steps.

## Firmware glue

- `APP_SHORTCUT_SPECTRUM` (0x05, position 5) is registered in the loader and
  packer. `ACTION_Spectrum()` selects the resident implementation when it is
  built, otherwise the overlay shortcut; K1 F+5 (after the NOAA branch) and
  K10 key 8 use it, and the help strings follow the same condition.
- Fusion has `ENABLE_SPECTRUM=false`; the resident analyser is no longer linked.
