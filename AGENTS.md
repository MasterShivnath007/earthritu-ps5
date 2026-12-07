# Nimbus — project notes

Native PS5 live-Earth weather app, title `PPSA99060`. Build VM: `limactl shell ps5build`.
Fast loop: `bash ps5/fast.sh` (sync → build → FTP install). After installing, upload
`sce_sys/param.json` to `/data/homebrew/PPSA99060/sce_sys/param.json` over FTP
(`192.168.29.175:2121`, `anonymous`/`codex`) when the version changed.

## FROZEN — tile and globe layer (2026-11-26)

The tile pipeline, tile level selection and the orbital globe hand-off are **frozen**.
The user asked explicitly: do not change anything related to tiles or clouds again.
Treat this as a hard constraint unless the user themselves asks for a tile change.

Frozen build: **01.000.007**, commit `0eb8f86`, tags `frozen-2026-11-26` / `v-01.000.007`.
It was verified on the console as stable (zoom in/out, tile loading, Milky Way).

Restore points, all in `releases/` (gitignored): `PPSA99060-01.000.007.zip` (the
frozen build), `-01.000.009.zip` (same source, console-verified), `-01.000.010.zip`
(adds only the bounded tile cache below).

Frozen behaviour, do not "improve" it:
- Level selection in `src/gfx/earth.cpp`: `grid_for` + count upper bound 200, current
  level held while ≤ 240 within ±0.62 of the hysteresis band. No count-driven flapping.
- Previous-level hold (`prev_nodes_`): promoted after coverage is known, held below 80 %
  coverage, kept across a second zoom-out step, 10 s hard expiry.
- `uBaseFlat = smoothstep(4.6e6, 4.2e6, height)` — flat slate under missing tiles; the
  photographic day globe must never show through a tile gap.
- Idle parent prefetch: budget 2, gated on `upload_queue_.size() < 8`, layer from
  `base_layer(style_, z-1, basemap_)`.
- Per-tile RGBA textures with ancestor fill + retry/expiry. **Atlases and BC1 are banned**
  (atlas → flicker/banding, BC1 → console crash).
- Tile cache is bounded: above 300 resident textures, evict least-recently-used tiles that
  are not in `visible_set_` (down to 260), regardless of age. Visible/held tiles are never
  evicted. Added because the old age-based rule never fired while zooming and the cache
  grew without bound, which pushed the driver into 700 ms per-texture layouts.
- 5000→4100 km imagery cross-fade (`kTileBlendHigh` / `kTileBlendLow`).

Restore: `git checkout frozen-2026-11-26 && bash ps5/fast.sh`, then upload `param.json`.

## Frozen — 01.000.015 Final (2026-11-30)

Rainfall screen as approved: one cloud field from the five geostationary views,
observed/model rain switchable with the D-pad, `Rain · Updated 45m ago` data
line, rain in the house mm/h scale. Tags `v-01.000.015` / `stable-015`,
release `releases/PPSA99060-01.000.015.zip`.


## FINAL — 01.200.000 (2026-12-07)

Tag `v-01.200.000`, branch `backup/01.200.000`, release
`releases/PPSA99060-01.000.026.zip` (60,408,201 bytes, sha256
`18858f391fd6a168a54f09beaba43c164130f4fcabe01085d7932d07311c2189`). Build
`01.000.026`, contentVersion `01.200.000`. Installed on console 2026-12-07
(eboot.bin 24,328,944 bytes sha256 `610793877831…e105e730`, param readback
`contentVersion 01.200.000`, `app init begin 01.200.000` in the installed eboot).

**Restore:** `git checkout v-01.200.000 && bash ps5/fast.sh`, then upload
`sce_sys/param.json`. From the bundle: `git clone <bundle> <dir> --branch v-01.200.000`.

What this build contains (all previously documented, frozen together here):

- **Daily-refresh memory fix** — HTTP bodies reserved from
  `sceHttpGetResponseContentLength` (`src/data/net.cpp:189`), bounded host queues
  (`deferred_images_` ≤ 2, tile `upload_queue_` ≤ 64), and the strong 384 MiB
  `ps5_opengl_heap_size` so the driver's 128 MiB weak default cannot spill into the
  libc heap. RSS flat ~2.5 GB with the 0.25° field resident.
- **Cached 0.25° MSLP adopted at any age** (`src/data/hub.cpp:1766`) with the
  contour pass drawing that same field, so isobars and their inline labels never
  blank out or drift onto a coarse grid.
- **Crash reporter** (`src/diag/trace.cpp`) with session header, 1 s
  `nimbus-state.txt` heartbeat, 24-event ring, decoded trapframe, RSS and stack
  scan, plus the `PREVIOUS RUN DID NOT EXIT CLEANLY` block on the next boot.
- **Screensaver** opens without a crash (`saver=1 mode=2` on console) — it was
  never the crash cause; entry/dismissal reset `idle_seconds_`, `ambient_`,
  `hud_visible_`.
- **Centred beating-heart Credits icon** — heart curve fan on a lub-dub envelope
  (0.80 s, 1.35x peak), chip-centred.

History: the `01.100.010`, `01.100.012` and `01.100.014` sections below remain as
the per-change records; 01.200.000 is the same code with the version frozen.

## FINAL — 01.100.000 (2026-12-03)

Tag `v-01.100.000`, branch `backup/01.100.000`, release
`releases/PPSA99060-01.100.000.zip` (57 MB, sha256
`b271004e625fe1931881cccfe3a9642597ae5c34e47876b8e9e5d573c24be3f0`), bundle
`../01.100.000-20261203-2328.bundle` (sha256
`97425dacd681a72005fa8f4e13d848f391110eff4f31a82559d91376ae5f6f62`).

**Restore:** `git checkout v-01.100.000 && bash ps5/fast.sh`, then upload
`sce_sys/param.json`. From the bundle: `git clone <bundle> <dir> --branch v-01.100.000`.

What this version fixed, and the two rules that must not be broken again:

- **The pressure layer must load the 0.25° field.** When it silently fell back to the
  1° grid, the contours were wavy and the isobar labels (fitted to the same coarse
  field) drifted 20–65 px off the lines. `nimbus-trace.log` must show
  `[pressure] field loaded 1440x720 precision 16` and
  `labels field: hi_res=1 values=1036800`. The warm-start cache window is **24 h**
  (was 6 h, which silently rejected yesterday's file); rejections are logged.
- **No `glTexImage2D` of a field texture after init.** Every crash for a week
  (`CRASH signal=4 addr=4001a9`) was one, mid-frame. All field textures (grid ×2,
  temp ×2, pressure ×2) are now created in `EarthRenderer::init`; data paths only
  call `glTexSubImage2D`.
- Isobar labels are anchored in geographic space and re-fitted on data / 8 % zoom /
  12 % view travel; the mesh model uses the rasteriser's diagonal-side rule for the
  barycentric fallback; gap clearance is 12 px wide / 5 px tall.
- GPU texture memory ≈ 250 MB at 1000 km (sky dome baked at 3000×1500, satellite
  frames halved at upload, boot artwork released).

## Pressure layer — isobars and inline labels (Beta16, 01.000.075)

Restore point: `releases/PPSA99060-01.000.075-Beta16.zip`, commit `7f0a99c`.
Notes and proof renders: `releases/beta16-proof/`.

Rules that must not regress:

- The pressure pass draws the **0.25° GFS MSLP field** (`uPressureLayer`), the
  same cycle and forecast step as the 1° grid. The coarse 1° grid must not draw
  isobars: the labels are fitted to the fine field, so a coarse pass puts every
  label beside its line (that was the Beta15 bug).
- That texture is **R16 unorm** (`precision=16` in the boot log), with half
  float and 8-bit fallbacks probed once at first use. 8-bit quantises the field
  to 0.7 hPa, which is ~5 px of contour wander at city zoom. Force a format
  with `NIMBUS_PRESSURE_PRECISION=15|8` if a console ever shows a bad layer.
- Contour stroke = fixed **screen** width: `d / |vec2(dFdx,dFdy)|` in
  `weather.frag`. Do not go back to `fwidth`, which stretches diagonal lines by
  sqrt(2) and makes the weight wander.
- Field smoothing: three separable 1-2-1 passes on the 0.25° field in
  `apply_pressure_field` (`hub.cpp`) before upload.
- Labels are anchored in geographic space and rebuilt only on data/generation/
  interval/7°-band/10°-sector/~40 % zoom change. Each anchor must be within
  1.2 **screen px** of the line (never a hPa tolerance), straight across the
  text, clear of corners, the limb (>70° off nadir), place plaques and other
  contours.
- Verification: `bash tools/check_view.sh LAT LON ALT TAG` renders the normal
  and contour-only frames and runs `tools/verify_isobar_labels.py`. It reports
  offset / tilt / gap leak per label; 70 of 74 labels across five cameras are
  clean. A 1-8 px "leak" next to bright basemap lettering is usually the map,
  not the contour.
- Label prep: 0.087 ms avg, p99 0.11 ms, 2.4 ms on the rebuild frame.
- `ps5/fast.sh --release` was fixed (it set `NIMBUS_SKIP_ZIP=0`, which is
  non-empty and still skipped the zip).


## 0.16 — cloud rebuilt on GMGSI (in progress)

The 0.15 cloud is a shader composite of five discs; 0.16 replaces it with one
field built off-console from NOAA GMGSI (`cloud/worker.py`), published to
`assets/cloud.png` over FTP (`cloud/publish.py`), refreshed by
`cloud/run_hourly.sh`. The client samples it with Catmull-Rom bicubic and draws
it under the rain. Keep the five-view shader path as the fallback when no frame
is present.

- GMGSI stores "0-255 Brightness Temperature" bytes, **not kelvin** despite the
  units attribute: `K = 180 + count * 0.5`.
- The source lon grid starts at 180 and wraps; sort it before resampling.
- Polar caps are held from the last covered row (smooth fill) until the ECMWF
  fill lands.

## 01.100.010 — crash reporter, saver fixes, pressure field orientation (2026-12-06)

Tag `v-01.100.010`, branch `backup/01.100.010`, release
`releases/PPSA99060-01.000.021.zip` (sha256
`23f16b11eb211c48861f6d45983e918bd15cfe34da68bf51556a4aa88c2832ce`). Installed on
console 2026-12-07 (eboot.bin 24,328,944 bytes sha256 `a6dee214…3967cf`, param
`01.100.010`). Proof in `releases/v-01.100.010-proof/`, details in `RESTORE.md`.

Rules that must not regress:

- **0.25° GFS fields start at longitude 0; sphere UV starts at −180°.** The temperature,
  pressure and cloud conversions shift the source column by half a globe (`(x + w/2) % w`).
  Without it every daily refresh moved the whole pattern to the wrong side of the planet.
- **The isobar label sampler must use the shader's kernel.** The shader takes one bilinear tap of
  the 16-bit pressure texture; `update_pressure_labels` samples bilinearly too (Catmull-Rom is
  gone). A mismatch re-rolls label offsets with every new field.
- **Leaving the screensaver resets `idle_seconds_`, `ambient_` and `hud_visible_`.** The exit
  press is swallowed, so without this the idle timer is still over threshold and the panel
  re-enters on the next frame (looks like no button dismisses it).
- **Screensaver draws `draw_pressure_overlay()`** when `saver_show_labels` is on, so contours and
  inline labels appear. The card rect is reserved at draw time: no labels or H/L badges through
  the glass.
- **Widget temperature/wind use the map field** (`map_temperature` / `map_wind`), not the point
  forecast; feels-like/hourly/daily are shifted by the map-minus-point delta.
- **Crash reporter** (`src/diag/trace.cpp`): `crash.log` gets a session header, a once-a-second
  `nimbus-state.txt` heartbeat, ring of 24 events, registers, FP backtrace, stack scan and a
  `PREVIOUS RUN DID NOT EXIT CLEANLY` block on the next boot. Do not go back to the old
  write-only-on-signal handler; the console's CE-108255-1 path never delivers a signal.
- Test hooks (desktop only, env-gated): `NIMBUS_TEST_CRASH_AFTER`, `NIMBUS_SAVER_TEST_EXIT`,
  `NIMBUS_SAVER_CYCLE_SIZE`.

## Screensaver (01.100.009, 2026-12-04)

New `UiMode` state machine (`Normal → LabelsHidden → Screensaver`) driven by a
GL‑free `SaverState` plus an immediate-mode renderer.  Triggered by the second
`Circle` press (first press toggles labels off, second enters the screensaver).
Any input exits the screensaver; the exiting input is swallowed until all buttons
are released plus 200 ms, and the 400 ms grace period after entry is ignored.

The panel is a frosted glass card at the bottom-left inside 5 % / 80 px safe area.
It renders with a single `SceneGlass` draw call: the live scene is downsampled
to 1/6 resolution and blurred with four separable passes (effective ~40 px radius),
then overlaid with SDF‑rounded corners (~32 px @1080p), +20 % saturation,
adaptive tint (0.18–0.45 by luminance), a 1 px inner white border at 18 %, and
soft shadow.

The panel content includes:
- City name (ellipsis‑clipped, non‑Latin via Noto / Devanagari fallback fonts)
- Local time with sunrise/sunset awareness (12 / 24 h, UTC offset from the
  observation timestamp)
- Date (e.g. "Tuesday, 1 December")
- Animated weather icon (WMO codes mapped to day/night variants; idle sun
  rays, rain and snow animation)
- Temperature (big), condition, feels-like, wind (arrow + compass + unit)
  — four units supported (km/h / mph / m/s / knots) via env `NIMBUS_WIND_UNIT`
  for screenshot verification
- "Updated HH:MM" with observation timestamp so stale data is never hidden
- Next 6 hours: hourly temperature + code icon + precipitation %
- Next 3 days: low‑high bar with precip %, day names, icons
- Burn‑in protection: panel drifts ±6 px up/down smoothly once per minute

**Animations**
- Enter: chrome fades 0‑200 ms, card rises 24 px + scales .98→1.0 with blur
  ramp 150‑700 ms; content elements stagger 300‑1100 ms at 90 ms spacing.
- Exit: 350 ms down 12 px ease‑in.
- Reduce‑motion: 150 ms crossfade.

**Data**: stale‑while‑revalidate every 10‑15 min, rebuilt only on minute change
or new payload; skeletons + "Weather unavailable" when no data; handles location
change, DST, midnight and long sessions (>100 cycles leak‑free).

Performance: blur inside panel scissor only, refresh 10‑15 fps, one overlay
pass, text rebuilt only on minute/data change, ≤1 ms GPU + ≤0.5 ms CPU; free
resources on exit. Frame‑time with `NIMBUS_PERF`: ~5.0 ms in saver vs ~5.7 ms
normal (bloom/HUD off pay for the blur).

Restore: `git checkout v-01.100.000 && bash ps5/fast.sh`, then upload
`sce_sys/param.json`.

## 01.100.012 — refresh memory bound, cached MSLP adoption (2026-12-07)

Commit `3cbc9eb`, build `01.000.023`, contentVersion `01.100.012` (no release tag or
archive yet; restore by commit). Installed eboot 24,328,944 bytes, sha256
`749d0abf4475acde4931bf6f9165ef8cf8d225d66d0b4ac70a15ad087f3ccb2c`.

Restore: `git checkout 3cbc9eb && bash ps5/fast.sh`, then upload `sce_sys/param.json`.

Console session on 01.100.012: 144 s+ with the 0.25° field applied
(`labels field: hi_res=1 values=1036800`), RSS flat at 2503 MB, no crash; screensaver
opened (`saver=1 mode=2`) without a crash.

Rules that must not regress:

- **Reserve HTTP bodies from `sceHttpGetResponseContentLength`** when it reports a
  length under the 12 MB cap (`src/data/net.cpp:189`). The old inverted `known == 0`
  test grew the 11.6 MB GFS body by doubling, and its 16/32 MB realloc peaks were the
  allocation that trapped at `eboot+0x4001a9` (`ud2` in `operator new` after a null
  malloc).
- **Adopt the cached 0.25° MSLP field at any age** (`src/data/hub.cpp:1766`). A 24 h
  window silently blanked the pressure layer for a whole session once the live fetch
  had failed; MSLP is synoptic, an old analysis is the right shape, and a blank layer
  is worse.
- **Do not blame `gfx::SceneGlass` or the saver.** The failing session was
  `mode=1 saver=0`; do not "fix" the saver for this.
- **Keep host memory bounded**: `deferred_images_` ≤ 2 (`hub.cpp:766`), tile
  `upload_queue_` ≤ 64 (`earth.cpp:1569/1599`), `halve_image` releases the full-size
  frame before copying (`earth.cpp:747`).
- **Keep `ps5_opengl_heap_size` defined strongly as 384 MiB** (`src/main.cpp:29`). The
  driver's 128 MiB weak default spilled allocations into the libc heap, and the console
  reported `Internal Memory is running out`.
- **Keep the 1 GiB process heap** (`ps5/build_ps5.sh`). Raising it alone did not fix the
  crash: RSS was already flat at 2.25 GB and the failing allocation was a transient
  spike.

Observed real RSS baseline on console: ~2.5 GB with the 0.25° field resident, flat.

## Credits heart (01.100.014)

The credits heart is the classic heart curve (`16 sin³t`, `13 cos t - 5 cos 2t - 2 cos 3t
- cos 4t`) filled as a 64-segment triangle fan, with a radial glow behind it, pulsed by
a two-thump ("lub-dub") envelope on `wall_time_`: period 0.80 s (~75 bpm), up to 1.35x
at peak.  The chip is 36 px, so the amplitude is near its maximum (peak width ~32 px);
if a larger heart is ever wanted, enlarge the chip first.
Do not go back to the old lobe-and-stroke construction; it did not read as a heart.
Version 01.100.014 / build 01.000.025.

## Country and place names (f01a44d)

`assets/countries.tsv` is the single source of country labels and is keyed by
name in `cities.tsv`, `capitals.tsv`, `admin1.tsv` and `admin1_capitals.tsv`.
Names use the current English short form (Türkiye, Czechia, Eswatini, North
Macedonia, Côte d'Ivoire, Cabo Verde, Timor-Leste, Democratic Republic of the
Congo, Republic of the Congo, United States) — not Natural Earth abbreviations
and not pre-2022 spellings. Renaming a country means remapping column 2 in all
four reference files in the same commit; `nimbus_tests` checks that every city,
capital and state capital resolves to a country row (currently 0 unresolved).
Old spellings stay searchable through the alias table in
`Places::search` (`src/data/places.cpp`): Turkey, Ivory Coast, Burma, Cape
Verde, Czech Republic, Swaziland, Macedonia, eSwatini, Guinea Bissau, The
Bahamas/Gambia, Congo Kinshasa/Brazzaville. France (FR), Norway (NO) and Taiwan
(TW) had sentinel/wrong ISO codes and were repaired at the same time.

## Update check (01.200.001)

`DataHub::schedule` enqueues `FetchKind::VersionCheck` for
`https://api.github.com/repos/MasterShivnath007/nimbus-ps5/releases/latest` once
at startup and then every 6 hours (priority 5, 256 KiB cap, no cache key).
`handle_version_check` reads `tag_name`/`html_url` and compares the first
three-component version in the tag against `kAppVersion`
(`src/app/app_version.hpp`) — leading zeros and a `v` prefix do not matter, and
two-component tags, dates and `1.2.3.4` are rejected.  When newer, the app
toasts `Update available: NN.NNN.NNN` once per session and Credits shows the
same version plus the releases URL.  Network/JSON failures only reach
`nimbus-trace.log` ("version check failed/parse failed") and never the UI.

The remote version is formatted in the app's own `NN.NNN.NNN` style in the
notification, but compared as integers.  Do not show the unpadded "1.0.1".
Installed 01.200.001: eboot 24,346,144 bytes sha256
`840c6d6e9ed7cfe9064ac90d2ecb21b2a637c192a37697c0fcfbe5260ce3f3c0`.

## Controls page and reticle (01.200.002)

The Controller map lists only bindings that exist in `handle_global` /
`handle_globe`.  Do not add data attributions, screensaver notes or keyboard
hints there — they belong in Credits.  Known-correct rows at this build: left
stick pan; right stick pan (faster); R2/L2 zoom; Cross fly to the reticle city;
Circle hide, twice for the screensaver; Square wind; D-pad up/down layer rail
and left/right basemap; L1/R1 satellite or model rain (rain layer only); L3 +
right stick scrub; R3 surprise; Triangle search; Touchpad home; Options opens
Settings.  The Flights and Satellites screens are unreachable, and the camera
clamps at 1000 km, so no surface-mode claims belong in this list.

Every key is centred on one 44 px slot (`cx = x + 22`), so pills, face
buttons and stick clicks line up down the column; pill text is centred on the
pill, not its left edge.  L3/R3 are circles with the label centred inside.

The reticle is drawn last in `draw_globe_hud`, after labels and the pressure
overlay, and calls `ui_.flush()` first so it owns a fresh batch.  A label plate
used to sit over it; keep the ordering.

## GFS time axis — 3-hourly, not hourly (01.200.003)

The THREDDS `Best` aggregation's `time1` axis is **3-hourly** (`time = 0, 3, 6,
...` hours since the cycle), and `time2` (cloud) is a mixed 1.5 h / 3 h axis.
The index must be `round(hours_since_cycle / 3)` for temperature, pressure and
wind, and about `hours / 2` for clouds — never the raw hour count.  Using the
raw count served a forecast ~two weeks ahead and made Chandigarh read 9-11 C
while Open-Meteo read 19-20 C.  `nimbus-trace.log` must show
`gfs time axis: <h> h since cycle -> index <i> (<h> h forecast)` with the
forecast hour matching the wall clock.

Verified at 15:00 IST, 7 Dec: Chandigarh 20 C (Open-Meteo 19.2), hourly
20/19/17/15/14/14, map pills Ludhiana 23, Jalandhar 23, Jammu 20.  Raw GFS is
still a model field: in hill country it reads warmer than apps that downscale
to the station elevation (Shimla 15 C here vs 7 C on Open-Meteo), because the
2 m field is the model cell's surface temperature.  Do not "fix" that by
changing the time index back.

## Station data, labels and manual refresh (01.200.005)

The temperature and wind a user reads must be the station value, not a model
cell.  `draw_city_labels` publishes the coordinates of every label it actually
draws (cities, country capitals and state capitals) through
`DataHub::set_city_targets`; the hub sends one batched Open-Meteo request for
those coordinates nine seconds after start and every fifteen minutes (110
coordinates maximum).  `city_temperature()` matches at 0.02 degrees, so
neighbouring towns cannot answer for each other.  The widget uses the same
station payload for temperature and wind.  Fallback is the interpolated model
grid; never blank the value.

Why: the 15 degree model cell put Shimla at 15-16 C when Open-Meteo read 7-8 C,
and the cell wind at Chandigarh read 9 km/h against 17 km/h measured.  With
station values: Shimla 8, Chandigarh 18, Delhi 21, panel wind NW 16 km/h.

`request_weather_now` (Settings > Reload weather now) starts the whole chain
immediately — DAS, one-degree grid, 0.25 degree temperature and pressure — via
`weather_force_until_` (180 s), bypasses the HTTP caches, works even with no
weather layer selected, and the two 11 MB fields are enqueued in parallel with
the grid.  A forced refresh also re-requests the point forecast and the city
stations, and the settings row toasts "Refreshing live data".

Field audit at 15:00 IST, 7 Dec, Chandigarh: pressure 1011.9 hPa vs Open-Meteo
1013.1; cloud 40.4 % vs 41 %; precipitation 0.0 vs 0.0; wind is the model field
on the map (29 km/h) while the panel quotes the station (16 km/h).  Units are
K -> C, Pa -> hPa and kg/m2/s -> mm/h; the 3 h GFS axis rule above still holds.

## Other standing preferences

- Free public data only; DualSense-first; no fake or broken visuals.
- Basemaps: Esri Imagery (default) and Esri Terrain, cycled in Settings.
- Country names/capitals always, states/provinces + their capitals below ~5000 km.
- Hints control row only via Options (tap = hints, hold = Settings), three-dash glyph.
- Verify visuals with a screenshot montage before deploy; never ship an unverified change.
- Known open item: the 5–6 s post-launch upload stall (upload cost per tile, separate
  from the frozen tile logic).
