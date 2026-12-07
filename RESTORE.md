# RESTORE.md — Nimbus Screensaver restore points

## Restore points

| Version | Tag | Branch | contentVersion | Notes |
|---------|-----|--------|----------------|-------|
| v1 (baseline) | `screensaver-v1-final` | `backup/screensaver-v1-final` | `01.100.009` | Original screensaver build |
| v1.1 | `screensaver-v1.1-final` | `backup/screensaver-v1.1-final` | `01.100.009` | Crash fix (pre-created surfaces) + smooth scrim + widget size + labels option |
| v1.2 | `v-01.100.010` | `backup/01.100.010` | `01.100.010` | Crash reporter, saver dismissal, saver isobars, map-matched widget, pressure field orientation + bilinear labels |
| v1.3 | (no tag) | `screensaver-v1.1` | `01.100.014` | Credits heart centred and beating (0.80 s lub-dub, 1.35x peak) + refresh memory bound (HTTP reserve, deferred images, tile queue, halve_image, 384 MiB GL heap) + cached MSLP adopted at any age |
| v1.4 (current) | `v-01.200.000` | `backup/01.200.000` | `01.200.000` | Final freeze of the above: build `01.000.026`, daily-refresh memory fix, cached MSLP contours, crash reporter, crash-free saver, centred beating heart |

## How to restore

### v1.4 (current — 01.200.000, build 01.000.026)
```bash
git checkout v-01.200.000
# or: git checkout backup/01.200.000
bash ps5/fast.sh
curl -T sce_sys/param.json "ftp://192.168.29.175:2121/data/homebrew/PPSA99060/sce_sys/param.json" --user anonymous:codex
```
From the bundle: `git clone ../01.200.000-<stamp>.bundle <dir> --branch v-01.200.000`.

### v1.3
```bash
git checkout screensaver-v1.1   # tip at the 01.100.014 build; or the 01.100.014 commit
bash ps5/fast.sh
curl -T sce_sys/param.json "ftp://192.168.29.175:2121/data/homebrew/PPSA99060/sce_sys/param.json" --user anonymous:codex
```

### v1.2
```bash
git checkout v-01.100.010
# or: git checkout backup/01.100.010
bash ps5/fast.sh
curl -T sce_sys/param.json "ftp://192.168.29.175:2121/data/homebrew/PPSA99060/sce_sys/param.json" --user anonymous:codex
```

### v1.1
```bash
git checkout screensaver-v1.1-final
# or: git checkout backup/screensaver-v1.1-final
bash ps5/fast.sh
curl -T sce_sys/param.json "ftp://192.168.29.175:2121/data/homebrew/PPSA99060/sce_sys/param.json" --user anonymous:codex
```

### v1 (baseline)
```bash
git checkout screensaver-v1-final
# or: git checkout backup/screensaver-v1-final
bash ps5/fast.sh
curl -T sce_sys/param.json "ftp://192.168.29.175:2121/data/homebrew/PPSA99060/sce_sys/param.json" --user anonymous:codex
```

### Rebuild from scratch (any version)
```bash
git clone <repo-url> && cd Weather-App
git checkout <tag-name>
bash ps5/fast.sh
```

## Verify a restored build

On screen:
- Press **Circle** twice from globe: first hides labels/HUD, second enters screensaver.
- **Any input** exits; exiting input is swallowed until all released + 200 ms. 400 ms grace after entry.
- Panel (bottom-left, 5% / 80px safe area): city, time (12/24h), date, animated weather icon, temperature, condition, feels-like, wind (arrow + compass + unit), "Updated HH:MM", 6 hourly columns, 3 daily rows with low-high bars.
- Vignette is a smooth bottom-left gradient with **no visible circular edge**.
- Settings > Screensaver: "Widget size" (Large/Medium/Small), "Show map labels during screensaver" (Off/On).
- `nimbus-trace.log` must show `[pressure] field loaded 1440x720 precision 16` and `labels field: hi_res=1 values=1036800`.

## Build fingerprints

### v1.4 (current — 01.200.000)
- Commit/tag: `v-01.200.000`, branch `backup/01.200.000`, build version `01.000.026`,
  contentVersion `01.200.000`.
- Release zip `releases/PPSA99060-01.000.026.zip`, 60,408,201 bytes, SHA-256
  `18858f391fd6a168a54f09beaba43c164130f4fcabe01085d7932d07311c2189`.
- Installed on console 2026-12-07 13:33: `eboot.bin` 24,328,944 bytes SHA-256
  `610793877831fa62aaec6b2be1ec06b3fa27ff396c2f1d369a42d180e105e730`,
  `sce_module/libc.prx` unchanged 1,335,962 bytes SHA-256
  `7e82ce9a4259…` (12-char prefix printed by the installer), `sce_sys/param.json`
  readback `contentVersion 01.200.000`; `app init begin 01.200.000` and
  `EarthRitu 01.200.000` present in the installed eboot (`strings`).
- Desktop `./build-desktop/nimbus_tests` → `nimbus tests passed` (6563 cities,
  258 countries).
- Contents: only version strings changed from 01.100.014 — the daily-refresh
  memory fix (content-length reserve, bounded queues, 384 MiB Mesa arena), cached
  MSLP adopted at any age with contours on the 0.25° field, crash reporter with
  decoded trapframe/RSS, screensaver that opens without a crash, and the centred
  beating-heart Credits icon.

### v1.3
- Commit: tip of `screensaver-v1.1` at the 01.100.014 build (no tag yet; the branch
  advances with later builds), build version `01.000.025`, contentVersion `01.100.014`.
- Installed on console 2026-12-07: `eboot.bin` 24,328,944 bytes SHA-256
  `66b04b430ba1fc46b5da1563d2207221861bf4baa1117dccce8ce3699eae1700`,
  `sce_module/libc.prx` unchanged 1,335,962 bytes, `sce_sys/param.json` readback
  `contentVersion 01.100.014`; `app init begin 01.100.014` present in the installed eboot.
- Credits heart centred and beating: the classic heart curve filled as a 64-segment
  triangle fan with a radial glow, pulsed by a two-thump lub-dub envelope on
  `wall_time_` (period 0.80 s, up to 1.35x at peak).  Do not go back to the old
  lobe-and-stroke construction.
- Console session on 01.100.012 (same base): 144 s+, 0.25° field applied
  (`labels field: hi_res=1 values=1036800`), RSS flat 2503 MB, no crash; screensaver
  opened (`saver=1 mode=2`) without a crash.
- Rules that must not regress:
  - HTTP bodies are reserved from `sceHttpGetResponseContentLength` when it reports a
    length under the 12 MB cap (`src/data/net.cpp:189`). The inverted `known == 0` test
    grew the 11.6 MB GFS body by doubling; its 16/32 MB realloc peaks trapped at
    `eboot+0x4001a9` (`ud2` in `operator new` after a null malloc).
  - The cached 0.25° MSLP field is adopted at any age (`src/data/hub.cpp:1766`); a 24 h
    window blanked the layer for a whole session once the live fetch had failed.
  - `gfx::SceneGlass` and the saver are not the crash cause (the failing session was
    `mode=1 saver=0`). Do not "fix" the saver for this.
  - Host memory stays bounded: `deferred_images_` ≤ 2 (`hub.cpp:766`), tile
    `upload_queue_` ≤ 64 (`earth.cpp:1569/1599`), `halve_image` releases the full-size
    frame before copying (`earth.cpp:747`).
  - `ps5_opengl_heap_size` stays a strong 384 MiB definition (`src/main.cpp:29`); the
    driver's 128 MiB weak default spilled into the libc heap and the console reported
    `Internal Memory is running out`.
  - The 1 GiB process heap stays (`ps5/build_ps5.sh`); raising it alone did not fix the
    crash (RSS was already flat at 2.25 GB, the failing allocation was a transient spike).
- Observed RSS baseline on console: ~2.5 GB with the 0.25° field resident, flat.

### v1.2
- Commit/tag: `v-01.100.010`, branch `backup/01.100.010`
- Desktop binary SHA-256 `b5be3754f159811150b0be4ec74e20bff41577889d01b13e30165c392300d56a`
- Tests SHA-256 `53c1bca1a3ccc76ee656f29780c214e619885aac22bf347fb53d37c1585203a8`
- Console release zip `releases/PPSA99060-01.000.021.zip` (58 MB) SHA-256
  `23f16b11eb211c48861f6d45983e918bd15cfe34da68bf51556a4aa88c2832ce`; build version `01.000.021`,
  contentVersion `01.100.010`.  The PS5 link is not byte-reproducible (same source rebuilds differ by
  ~10 KB), so the shipped archive is the one built from the tagged tree in the final run.
- Installed on console 2026-12-07 10:24 (PKG `PPSA99060`): `eboot.bin` 24,328,944 bytes
  SHA-256 `a6dee2149923aab5544a576d7ed64b51edfe29291a35077064b6dda4863967cf`
  (SHA-1 `b2cc5717a0c41574986a3f7dd7324ede647ca452`), `sce_module/libc.prx` unchanged
  1,335,962 bytes, `sce_sys/param.json` readback `contentVersion 01.100.010`.  ftpsrv converts the
  SELF to an auth-wrapped ELF on upload, so the installed ELF is larger than the archive's
  `eboot.bin` (23,794,893 bytes, SHA-256 `bbde16797c371d99867921e0e91f8030556d380535be3b392e89d3b37c7f23cc`).
- Proof: `releases/v-01.100.010-proof/` (screensaver, dismissal, fresh contours, crash report).
- Fixed here:
  - 0.25° GFS temperature/pressure/cloud fields were folded into UV space 180° out of phase
    (source column 0 is longitude 0, the sphere's u=0 is −180°).  Every daily refresh moved the
    synoptic pattern under the map.  All three conversions now shift by half a globe.
  - The label sampler modelled Catmull-Rom while the shader samples one bilinear tap; labels are
    now sampled with the same bilinear kernel, so fresh fields no longer re-roll offsets.
  - Leaving the screensaver reset `idle_seconds_`/`ambient_`/`hud_visible_`; the swallowed exit
    press used to leave the idle timer over its threshold and re-enter on the next frame.
  - Screensaver draws the shared isobar overlay (labels + H/L) when "Show map labels" is on,
    with the card reserved so neither numbers nor badges print through the glass.
  - Widget temperature, wind speed and wind direction come from the same map field as the pills
    (and the hourly/daily/feels temperatures are shifted by the map-vs-point delta).
  - Crash reporter: per-session header, live state heartbeat, SIGSEGV/ABRT/BUS/ILL/FPE/SYS/TRAP
    handling on an alternate stack with a 24-event ring, registers, frame-pointer backtrace and
    stack scan, plus previous-run promotion into `crash.log` when the process is killed without
    a signal.

### v1.1
- Commit: `screensaver-v1.1-final` (code `e04df84`, docs on top)
- Desktop binary: SHA-256 `112542c52d4da58825dd6f88508c7f2fc637e07a194b532eccbdef70969141e7`
- Tests: SHA-256 `6cee8c923359defbb0f17b8cc03ca6db54284f151e50b95fc29ad609834c292a`
- Source zip: `releases/screensaver-v1.1-final.zip` (SHA-256 in `screensaver-v1.1-final.zip.sha256`)
- Console release zip: `releases/PPSA99060-01.000.020.zip` SHA-256 `72a892e87c15d0985538a1022e66ee54b0d57a6d8e1699d45832697a894b5e21`
- Installed eboot.bin 24322536 bytes, sha1 prefix `f9c0c5754ac6`
- Crash fix: all tile/field surfaces pre-created in `init()` (`tile pool pre-created 384 surfaces`), no
  `glTexImage2D` after init in any data path; `update_*` refuse to reallocate on size mismatch;
  `glGetError` drained before the R16 upload. Screensaver scrim is one smooth C1 pass.

### v1
- Binary: `build-desktop/nimbus` SHA-256 `3557e8ebffabc3ca0e64da4eb83728ac25c04c9bac52f9eec5e0077689cbb517`
- Tests: `build-desktop/nimbus_tests` SHA-256 `0dd8796759f8cc3ad9fd53832afea7e2de0e4de52c723333edeb40478772341d`
- Source zip: `screensaver-v1-final.zip` SHA-256 `774b99fb0323689eec028d619ecf640b3cad562534b140c5f617811bced2a9e8`

## Settings defaults (old settings files safe)
- `saver_size`: 0 (Large) if missing
- `saver_show_labels`: false if missing
- Older builds ignore unknown keys; new build defaults missing keys.

## Screensaver v1.1 acceptance numbers (measured on desktop, 2026-12-05)
- Scrim luminance step, gradient-only render (`NIMBUS_VIGNETTE_PLOT=1`):
  max **0.39 % per pixel at 1080p, 0.39 % at 4K** on 3 horizontal lines and the BL→TR diagonal.
  Alpha is 0 with zero slope toward the top-right; peak opacity 0.35 at the bottom-left.
- Widget sizes: Large 1.00×, Medium 0.80×, Small **0.72×** (raised from 0.65× to keep the
  9.5 px caption above the ~7 px floor; text is re-rasterised, box bottom-left anchored, the
  80 px safe-area margin does not scale).
- Labels: excluded over the clock/date/card by a soft rect; capital/state-capital marker dots
  are point-tested against it (they used to show through the frosted card).
- Frame time (1920×1080, NIMBUS_PERF): normal **10.3 ms**, saver **10.0 ms**, saver+labels **10.2 ms**
  (all ≥ 60 fps, saver within noise of normal).
- Memory: RSS flat 194–196 MB from t=25 s to t=130 s; no growth. Boot peak ~592 MB
  (384 pre-created tile surfaces + day/night). ASan+UBSan 60 s run clean, no reports.

## Screensaver v1.2 acceptance numbers (measured on desktop, 2026-12-06)
- Fresh 0.25° MSLP, `tools/verify_isobar_labels.py`: Delhi 5/6 labels on line (max offset
  0.2 px), Europe 11/12 (0.1 px), Pacific 21/21 (0.1 px); tilt ≤ 4.3°.  The two "fails" are
  the documented 7 px bright-basemap leak beside map lettering, not contour offset.
- Widget vs map at New Delhi (same `weather_grid.bin`): map 12.13 °C / 3.216 m/s from 302.6°
  → widget 12 °C / 12 km/h / WNW.  Panel feels-like 14 °C, hourly 13/13/13/12/10/10 °C.
- Dismissal: idle pre-loaded to the saver threshold, synthetic press at t=2.3 s, screenshot at
  t=7 s still on the normal map; no re-entry.
- Crash reporter: deliberate SIGSEGV at t=3.3 s produced a full report (session, state, ring,
  registers, 5-frame FP backtrace, 256-word stack scan); next run wrote
  `PREVIOUS RUN DID NOT EXIT CLEANLY` and marked its own exit `clean=1`.
- Large→Medium→Small every 0.7 s for 40 s under ASan+UBSan: exit 0, no reports.  Unit tests pass
  in normal and ASan builds.
