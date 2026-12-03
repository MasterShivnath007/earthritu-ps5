# DEEPSEEK TASK BRIEF — Nimbus/EarthRitu: fix 4 defects, verified, on a PS5 native app

You are a senior real-time graphics engineer. You are handed a codebase and four
defects that a previous engineer worked on for a full day without closing them. Your
job is to close them, with measurements, and not report back until each passes its
acceptance gate. Builds that "should help" are worthless here — the user has received
eight of them and is justifiably furious. Every claim you make must carry a number from
the app's own logs or from the verification harness.

---

## 1. What this project is (do not assume anything else)

- **Native PS5 homebrew app** (`PPSA99060`), C++17, **OpenGL 3.3 via Mesa** on the
  console. macOS desktop build exists for development.
- **There is no JavaScript, no DOM, no WebGL, no workers, no package manager.** Ignore
  all generic web performance advice. It does not apply.
- It is a live-Earth weather app: a 3D globe, streaming map tiles (Esri imagery /
  terrain), weather filter layers (temperature, rain, pressure with isobar contour
  lines and inline contour labels, wind streaks), city/country labels, satellites,
  flights. The user cares intensely about the visual quality — **do not degrade the
  look**.
- Repo root: `/Users/Shared/Weather App`. Current branch: `perf/stability`.
  Baseline restore: tag `pre-perf-20261203-1504`, branch `backup/pre-perf-20261203-1504`,
  verified `restore.sh` at the repo root.

### 1.1 Build / deploy / test loop

- Desktop build: `cmake --build build-desktop -j8` (Release-ish; uses system OpenGL).
- Console deploy: `bash ps5/fast.sh` — rsyncs to a Lima VM (`ps5build`), builds with the
  PS5 SDK, installs over FTP. Round trip ≈ 10 minutes.
- Console FTP: `192.168.29.175:2121`, user `anonymous`, pass `codex`.
  - App: `/data/homebrew/PPSA99060`
  - Data/logs: `/data/nimbus`
- **You cannot launch the app on the console yourself.** The user launches it. Plan
  experiments so one user run produces all the data you need.
- After a build that changes `sce_sys/param.json` `contentVersion`, upload that file too
  (the FTP installer compares sizes; `cities.tsv`/`countries.tsv` were once silently
  never uploaded because they were missing from the asset list in `ps5/fast.sh` —
  check that list when you touch assets).

### 1.2 Logs (read them over FTP; they are the only console telemetry)

All in `/data/nimbus/`:

- `nimbus-trace.log` — 1 Hz line: `frames, upd, rnd, prs, poll, uploads, umax, queue,
  tiles, lvl, holds, pauses, hub stages...`. Plus event breadcrumbs
  (`ev ...`). Plus every 30 s: `[watch] tiles=a/b tex=N(+d) gpu=…MB/N pool=… starved=… fbo=…`.
- `nimbus-stalls.log` — one line per frame slower than 24 ms with full stage breakdown
  (`total upd rnd pres pre post sky earth comp ui hub tiles-prepare/upload` and state
  `tiles up umax q lvl tex h`). Plus `hang no frame for N ms, stuck in <stage>` lines
  written by a watchdog thread **while a frame is stuck** (survives crashes).
- `crash.log` — event breadcrumbs + `REG rip=… rsp=… rbp=…` + `CRASH signal=… addr=… last=…`
  from a signal handler.

### 1.3 Verification harness (labels)

- `bash tools/check_view.sh LAT LON ALT TAG` — renders the normal frame and a
  contour-only reference (env `NIMBUS_NO_ISOBAR_GAPS=1 NIMBUS_NO_ISOBAR_TEXT=1`), runs
  `tools/verify_isobar_labels.py` which prints per label: perpendicular **offset (px)**,
  **tilt (deg)**, **gap leak (px)**, line-present.
- Env flags: `NIMBUS_PERF=1` (prints label rects to stderr), `NIMBUS_TEX_LOG=1`
  (every texture allocation), `NIMBUS_PROFILE=1` (per-scope timings to profile.log),
  `NIMBUS_PRESSURE_PRECISION=8|15|16` (force field texture format).
- Desktop data dir with warm GFS cache: `/tmp/nimbus-fb`.
- **Harness bugs to fix before trusting it**: its pixel thresholds (offset ≤ 2.5 px,
  tilt ≤ 12°) are absolute; at 4K everything is 2× bigger, so scale thresholds by
  `image_width/1920`. The `BRIGHT` luminance cut is also resolution-sensitive (see
  `box_mean` contrast mask in the script).

---

## 2. THE FOUR DEFECTS

### DEFECT 1 — App freezes/hangs while navigating and zooming, worst with a filter on

**Symptom:** with pressure (or any filter) + wind, panning and zooming stutter
constantly; occasional 0.5–5 s freezes. No-filter navigation is comparatively smooth.
After switching a filter off, the app remains laggier than before it was applied.

**Measured facts (console, ~24-min run, Beta28):**

| metric | value |
|---|---|
| render avg | **15.7 ms** (budget 16.7 at 60 Hz) |
| earth pass avg / max | 7.9 ms / 1428 ms |
| fps median / min | 60 / 19 |
| stall lines | 474 in 24 min |
| worst single stalls seen (earlier builds) | upd=2888 ms, comp=4951 ms, earth=8663 ms |
| **periodic stall** | **exactly every 5.0 s: `earth=37.5 ms`, no uploads (`up=0`), `tiles=0.3/0.0`** — undiagnosed |
| GPU textures | ~298–337 MB, 408–424 textures — flat across the session (no leak) |
| tile pool | was starved=659 in one session (fixed: pool 384→512 + forced-LRU reclaim; verify `starved=0` now) |

**Leads, ranked, with the experiment that confirms each:**

1. **The 5-second periodic stall is strongly correlated with a throttled `fprintf(stderr)`
   inside the render path.** `EarthRenderer::draw_weather` contains
   `if (t_now - last_log > 5.0) { last_log = t_now; fprintf(stderr, "[pressure] draw tex=%u h=%.0f\n", ...); }`
   — exactly every 5 s, inside the earth stage where the 41 ms stall lands.
   The project's own notes say: *"on that driver stderr is a slow shared sink, and one
   line per frame turned an 80 ms upload into a 700 ms one"*.
   **Experiment:** delete/route-to-trace ALL `fprintf(stderr)` in per-frame code
   (`draw_weather`, `prepare_tiles`, `pump_uploads`, watch lines), rebuild, and check
   whether the 5.0 s periodic stall disappears from `nimbus-stalls.log`. This is the
   single highest-value experiment remaining.
2. **GPU-bound frame (H1):** if stalls appear in `pres`/`comp` while CPU stages are
   small, the GPU queue is deep and the fix is GPU work, not CPU code. Measure
   `present` vs `earth` ms correlation over 30 s of console log.
3. **Overdraw (H3):** the pressure filter draws a scrim pass AND a field pass over the
   whole sphere. Time the filter with the scrim disabled; if it's a large fraction,
   merge scrim into the field pass (one draw) — verify identical output by screenshot
   diff before/after.
4. **Upload stalls (H4):** `umax` reaches 100–160 ms while panning. Tile textures are
   pooled and recycled after a **3-frame** delay; the driver may still be reading one.
   Raise the reuse delay 3→6 frames and re-measure `umax` distribution.
5. **Filter-off lag persists:** compare `[watch]`/stall lines before any filter, after
   filter on, and after filter off, in one run. If `earth` ms or `gpu=` stays elevated
   after off, find what stayed resident/enabled (`set_weather_layer` only stores an int;
   check the basemap pin, wind visibility, LUT textures).

**Acceptance gate:** console run with pressure + wind, scripted navigation:
p95 ≤ 25 ms, p99 ≤ 33 ms; zero frames > 100 ms in 5 minutes; `starved=0` in every watch
line; the 5 s periodic stall gone; filter-on→off leaves `earth` ms and `gpu=` within ±5 %.

---

### DEFECT 2 — Isobar contour labels misaligned at zoomed-in levels

**Symptom:** the inline contour labels (`—— 1013 ——` style, drawn in a gap the shader
cuts in the contour line) sit **off the line and/or wrongly rotated at zoomed-in
levels** (city ~400 km to ~1000 km). At zoomed-out (continental) levels they are
correct. User's screenshots (not viewable by you; take the description as ground truth)
show labels floating beside lines and gaps cut in the wrong place at high zoom.

**Architecture (read this before touching anything):**
- `App::update_pressure_labels` in `src/app/screens.cpp` — runs per frame before the
  pressure pass. Builds anchors in **geographic space** (Newton-snapped onto a
  rasterizer-faithful model of the field the shader draws: 256×128 sphere mesh
  barycentric UV + the same sampling as the shader), rebuilds only on data / interval /
  7°×10° cell / 8 % height / 12 % view-travel change. Then projects anchor + two marched
  chord points per label, derives the angle, and emits up to 48 rotated gap rects in
  **scene pixel space**.
- Gap rects are now derived as `kx = scene_w / vw`, `ky = scene_h / vh` (was
  `ui_scale*render_scale` — that mismatch was a real bug, fixed).
- `assets/shaders/weather.frag` — `uIsobarLabelRect[48]`/`uIsobarLabelRot[48]`, tested
  in `gl_FragCoord` space (origin bottom-left), now gated by a bounding box uniform
  `uIsobarLabelBounds`.
- `App::draw_pressure_overlay` draws the digits with `Ui::text_rotated` in **virtual UI
  coordinates** (`vw≈1920, vh=1080` on both 1080p and 4K; `Ui::scale_` = window_h/1080).
- A `vw < 64` guard was added because the first frames after startup report
  `virtual_width()==2` (labels were being placed with a screen-sized `kx`).

**Facts and pitfalls:**
- Desktop harness at 1920×1080 currently verifies **15/15 labels on their line at both
  400 km and 1000 km** (offsets 0.0–1.8 px). The user's console (4K) still shows
  misalignment. **Therefore the harness is not measuring the failure.** Suspects:
  - thresholds not scaled ×2 for 4K;
  - the harness's line-detection mask (`thin_line_mask`, contrast vs local mean) may
    accept "close enough" placements the eye rejects;
  - something resolution-dependent in the label path itself (e.g. the 48-rect cap
    truncating the anchor list differently, or `hw/hh` rounding at scale 2.0).
- An earlier claim "4K produces zero labels" was a **measurement artifact** of the
  engineer's stderr grep, not a real bug. Instrumented exits showed `anchors=43
  drawn=18` at 3840×2160. Do not chase it.
- `NIMBUS_PERF` label lines print per frame; if you need a stable dump, add a
  `NIMBUS_DUMP_LABELS=1` that dumps lat/lon/value/screen pos/angle/hw/hh once per
  rebuild.

**Required work:**
1. Fix the harness: scale `OFFSET_LIMIT`/`TILT_LIMIT_DEG` (and the leak strip geometry)
   by `image_width/1920`; re-run at 1920×1080 **and** 3840×2160.
2. Reproduce at 4K on desktop: `--width 3840 --height 2160` with the same cameras,
   verify at 400 km, 1000 km, 1800 km, 6000 km.
3. If desktop-4K passes but the console fails, diff a console photo against a desktop
   render of the same camera/zoom and find the discrepancy (one candidate: the console
   uses `render_scale` from settings and a different `scene_w`; log `scene_w`, `vw`,
   `kx`, and each rect on the console via `diag::event` and read it from the trace).
4. Check the label count drawn on console vs desktop at the same camera — if the
   48-gap cap truncates differently, the visible bad labels may be a subset never
   verified.

**Acceptance gate:** harness passes (scaled thresholds) at 400/1000/1800/6000 km at BOTH
1920×1080 and 3840×2160 — offset ≤ 2.5 px × k, tilt ≤ 12°, leak = 0 — **and** the user
confirms on console. Do not claim this one from desktop alone.

---

### DEFECT 3 — App crashes when its data is updated (and sometimes at startup)

**Symptom:** after a few minutes of use — and the timing matches the app's **second GFS
data cycle** (initial fetch at ~20 s, refresh at ~90–100 s) — the app dies with console
error `CE-108255-1`. Sometimes at startup.

**All crash dumps ever captured end identically:**

```
CRASH signal=4 addr=4001a9     (SIGILL, constant address → driver-level trap, not a wild pointer)
```

The `last=` breadcrumb varies by build but clusters on the same sequence. One
representative dump:

```
t=90.5  ev net fetch done kind=11 ok=1 bytes=148305     (.das)
t=90.6  ev net fetch begin kind=12                      (GFS field)
t=101.9 ev net fetch done kind=12 ok=1 bytes=3756145
t=101.9 ev gfs temp request      → net fetch begin kind=20
t=101.9 ev gfs pressure request  → net fetch begin kind=21
t=101.9 ev grid finish begin / smooth done / finalize valid=1 / cache write
t=102.0 ev grid texture build begin
t=102.1 ev grid texture queued
t=102.1 ev grid tex applied id=420 err=0
t=110.6 ev [watch] tiles=116/120 tex=419(+1) gpu=298.5MB/408 pool=384 starved=659
CRASH signal=4 addr=4001a9  last=[watch] ...
```

Fetch kinds: 11=WeatherGfs(.das), 12=WeatherGfsField, 20=GfsTemp, 21=GfsPressure,
13/15/16/17/19=GIS satellite images, 14=GisRain, 2=WeatherPoint.

**What has been tried and did NOT stop it** (do not repeat blindly):
staggering satellite image uploads to one per frame; moving the grid texture upload out
of the fetch drain into the next draw; deferred texture deletion (3-frame ring);
double-buffered weather/grid/pressure/temp textures; removing every `glFinish()` from
data paths; pooling tile textures; pre-creating the grid textures at init.

**Observations that matter:**
- The crash follows the **second** data cycle, when several multi-MB fetches complete
  nearly simultaneously and the app immediately: parses a 3.7 MB grid, smooths it,
  finalizes, writes cache, rebuilds the grid texture, and (from the same drain) issues
  two new large requests.
- In that dump, texture id had reached **420** two minutes in, and `starved=659` showed
  the tile pool was thrashing (pool since raised to 512 with forced-LRU reclaim — pull
  the CURRENT logs and check whether `starved` is now 0; if the crash persists with
  `starved=0`, the churn theory is dead).
- One startup crash was **caused by an engineer's change** (runtime half-scaling of a
  6000×3000 texture at load) and fixed by baking the smaller asset. Lesson: never
  resize/re-encode large textures at load on this driver.

**Required experiments (bisection — cheap and decisive):**
1. **Pull the current console logs first.** The user last ran the latest build; the
   current `crash.log` + `nimbus-stalls.log` tell you whether the crash signature
   changed. Compare `last=` against the history above.
2. **Disable the refresh cycle entirely** (env or settings gate: after the first GFS
   cycle completes, do not re-request kinds 11/12/20/21 — one-line gate in
   `DataHub::schedule`). If a 3× longer run never crashes, the crash is inside the
   refresh path; then re-enable pieces one at a time (grid rebuild / temp upload /
   pressure upload / cache write) to find which one.
3. Instrument the exact GL calls around `grid tex applied` with `glGetError` after
   every call (debug only) and an event before/after each; the constant trap address
   means a driver assertion — the breadcrumb immediately before it names the call.
4. Check `update_r8_image`/`update_r16_image` on **double-buffered** textures: confirm
   the back buffer is never the one bound by the previous draw, and that
   `glTexSubImage2D` on a texture created with `create_rgba(..., pixels, ...)` never
   races the first bind. Consider `glPixelStorei(GL_UNPACK_ALIGNMENT, 4)` consistency
   between create and subimage paths.
5. If the bisection points at the *parse/smooth/cache-write* CPU work rather than GL:
   the 3.7 MB parse + 3-pass smoothing + 1.8 MB cache write all run on the main thread
   inside one frame — measure them (`diag::eventf` before/after each), and if any is
   > 16 ms, time-slice it.

**Acceptance gate:** three consecutive console runs of ≥ 10 minutes each, each
including at least one natural data refresh, with zero `CE-108255-1` and no `CRASH`
line in `crash.log`; plus a written explanation of the root cause backed by the
breadcrumb sequence.

---

### DEFECT 4 — Contour lines look wavy / stepped (user wants moving-average smoothing)

**Symptom:** isobars show sharp edges and a step-wave character instead of smooth
curves, especially at zoomed-in levels.

**Current pipeline:** GFS 0.25° MSLP → 721→720 bilinear row resample → **four separable
1-2-1 passes** (was 3; just raised) → R16 texture (1440×720) → shader samples it
**hardware bilinear** (changed from 16-tap Catmull-Rom in Beta29 for performance) →
contour by `fract()` distance with fixed screen-space width.

**Lead hypotheses, in order:**
1. **The bilinear sampling change likely made this WORSE.** Between 0.25° texels the
   field is now piecewise-linear, so a contour is a polyline with a visible joint every
   0.25° — at 1000 km that is roughly every ~28 px on screen. That is exactly a
   "step-wave" look. The Catmull-Rom it replaced was smooth but cost 16 taps.
   **Measure:** extract a contour polyline from a contour-only reference render
   (`NIMBUS_NO_ISOBAR_GAPS=1 NIMBUS_NO_ISOBAR_TEXT=1`) and compute the curvature
   spectrum (second difference of tangent angle vs arc length); record the peak
   wavelength in pixels and its amplitude at several zooms.
   **Fix candidates (pick by measurement):**
   - Upsample the field 2× at upload (1440×720 → 2880×1440 R16 ≈ 8.3 MB, cheap) with a
     good kernel, so bilinear joints are twice as dense and the smoothing passes act on
     a finer grid.
   - 5-tap Catmull-Rom (the classic bilinear-hardware trick) — smooth again at ~1/3 the
     old cost; measure the frame cost before committing.
   - More 1-2-1 passes (5–6) — cheapest, but flattens real gradients; check closed
     cells ≥ 3° survive.
2. Whatever you choose: **no contour may move more than 1 px at 1000 km** (diff
   before/after reference renders), no closed cell smaller than 3° may be erased, and
   the label harness must still pass (labels are re-fitted to the same field, so they
   follow automatically — verify).

**Acceptance gate:** measured curvature spectrum shows the step-wave peak removed
(before/after numbers), contour displacement ≤ 1 px at 1000 km, labels still pass their
gate, and the user confirms on console.

---

## 3. What has ALREADY been tried and did not fix the felt problems

Do not re-ship these as if they were new:

removing `glFinish()` from data paths; deferred texture deletion; double-buffered
field textures; tile texture pooling; staggering satellite uploads; grid-texture
upload moved to the next draw; bloom and lens flare only when the camera is settled;
uniform caching; tile level aim +2→+1; `render_scale` 1.25→1.0; satellite frames halved;
sky dome 6000×3000→3000×1500; boot artwork released; weather sampling 16 taps→1
bilinear; label-gap bbox early-out; anchors rebuild on 8 % zoom and 12 % view travel;
4th smoothing pass; tile pool 384→512 + forced-LRU reclaim; `vw<64` guard.

Each was justified by a number and most improved *a* number. None closed the user's
four defects. Root-causing the remaining ones requires the experiments in §2, not more
broad-strokes optimization.

## 4. Hard rules

1. **No visual changes without asking the user first** — colours, opacity, contour
   width, label size, fonts, map style, layer composition. Nothing gets removed.
2. **Never resize or re-encode a large texture at load time on the console.** It
   trapped the driver (SIGILL `addr=4001a9`) twice. Bake sizes into assets on the host.
3. **Never create a GL texture in the same frame as a burst of network completions.**
4. The **tile pipeline (level selection, hysteresis, cache policy, globe hand-off) is
   FROZEN** by earlier agreement — touch it only with direct evidence it is the cause,
   and say so before changing it. Atlases and BC1 compression are banned (crash/flicker).
5. The pressure **fill ramp / TemperatureScale are frozen** — no colour changes near
   coasts, no shadow/false colour.
6. Keep the restore path intact; commit small, one change per commit, with the
   before/after number in the message.
7. stderr on the console is a **slow sink** — never add per-frame or per-tile prints
   there; route diagnostics to `diag::event` (trace file).

## 5. Method (mandatory)

- Hypothesis → experiment → measurement → keep the change only if its number improved;
  otherwise revert it and say so.
- One change at a time. Console round trips are ~10 minutes and the user launches the
  app by hand — batch what you can, but never ship two coupled changes you can't
  attribute separately.
- Before writing any code: pull the current `/data/nimbus/*.log` and read them. They
  contain the latest crash and the latest stall profile of the exact build the user is
  running. The previous engineer too often coded against stale assumptions.
- After each console run, produce the numbers: p50/p95/p99 frame time, stall-line count
  by stage, `starved=`, `gpu=`, crash breadcrumbs.

## 6. Definition of done (all four gates)

1. Navigation/zoom with pressure+wind: p95 ≤ 25 ms, p99 ≤ 33 ms, no frame > 100 ms in
   5 min, `starved=0`, the 5 s periodic stall gone, filter on→off leaves timing within
   ±5 %.
2. Labels: harness (resolution-scaled) passes at 400/1000/1800/6000 km at 1080p **and**
   4K; user confirms on console.
3. Crashes: three ≥ 10-minute console runs including natural data refreshes, zero
   `CE-108255-1`, no `CRASH` line; root cause identified and explained from breadcrumbs.
4. Contours: measured curvature peak removed, displacement ≤ 1 px at 1000 km, labels
   still pass, user confirms on console.

## 7. Reporting format (only after the gates pass)

Per defect: (1) the measurement that identified the cause — before; (2) the single
change; (3) the same measurement after — numbers; (4) commit hash; (5) artefact
(screenshot/log excerpt) saved under `releases/`. If a gate is not met, say exactly
which one and what blocks it — do not paper over it.

## 8. Key file map

- `src/app/screens.cpp` — `App::update_pressure_labels` (anchors, gap rects),
  `App::draw_pressure_overlay` (digits), `App::draw_city_labels` (`place_boxes_`).
- `assets/shaders/weather.frag` — isobar line, gap mask (`uIsobarLabelRect/Rot/Bounds`),
  filter compositing, bilinear field sampling.
- `src/gfx/earth.cpp` — `EarthRenderer`: `prepare_tiles`, `pump_uploads`,
  `acquire_tile_texture` (pool), `trim_cache`, `draw_weather`, `draw_tiles`,
  `update_weather`, `set_global_pressure`; the 5 s-throttled stderr print lives in the
  pressure draw path here.
- `src/gfx/texture.cpp/.hpp` — `Texture2D`, deferred deletion (`defer_delete`,
  `flush_deferred_deletes`), GPU-byte accounting, `load_texture(path, mips, srgb, max_dim)`.
- `src/data/hub.cpp/.hpp` — `DataHub::update`/`drain_network`, `finish_grid`,
  `apply_pressure_field` (smoothing passes), `apply_deferred_image`, `schedule_gis`,
  GFS request kinds and the 15-minute refresh cycle.
- `src/data/net.cpp` — worker threads, fetch kinds, cache.
- `src/diag/trace.cpp/.hpp` — `event`/`eventf` (trace+crash breadcrumbs), `stallf`,
  stall log, hang watchdog, 1 Hz summary, `[watch]` line.
- `src/main.cpp` — frame loop, stage marks, per-frame stall report.
- `tools/verify_isobar_labels.py`, `tools/check_view.sh` — label harness (fix its
  resolution scaling first).
- `docs/AI-BRIEF-stability-labels-contours.md` — the previous engineer's brief (same
  evidence, less complete).
- `AGENTS.md` — frozen-design notes; read before touching tiles, clouds or the scale.
