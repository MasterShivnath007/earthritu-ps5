# AI brief — fix hangs, zoomed-in isobar labels, and contour smoothness

You are a senior real-time graphics engineer working on **Nimbus / EarthRitu**, a native
PS5 homebrew app (`PPSA99060`) written in C++17 against **OpenGL 3.3 (Mesa on the
console)**. There is no web stack: no JS, no DOM, no WebGL, no workers. Ignore any
generic web/WebGL advice.

**Your job is to fix three defects and prove each one with measurements.** Do not
report back until all three pass the verification gates in §7. A build that "should
help" is a failure. A claim without a number is a failure.

---

## 0. Ground truth you must not rediscover

- Build: `cmake --build build-desktop -j8` (desktop, macOS host) and
  `bash ps5/fast.sh` (build on the `ps5build` Lima VM + install to the console over FTP).
- Console: `192.168.29.175:2121`, `anonymous`/`codex`. App dir `/data/homebrew/PPSA99060`,
  data dir `/data/nimbus`. After installing a new `contentVersion`, upload
  `sce_sys/param.json` (the FTP asset list in `ps5/fast.sh` compares sizes).
- Logs on the console, readable over FTP from `/data/nimbus`:
  - `nimbus-trace.log` — 1 Hz summary, event breadcrumbs, and once every 30 s a
    `[watch] … gpu=…MB/N pool=… starved=… fbo=…` line.
  - `nimbus-stalls.log` — one line per frame slower than 24 ms with the full stage
    breakdown, plus `hang no frame for N ms, stuck in <stage>` lines written by a
    watchdog while the frame is still stuck.
  - `crash.log` — event breadcrumbs + `CRASH signal=… addr=… last=…` from a signal handler.
- Desktop reproduction data dir: `/tmp/nimbus-fb` (has a warm GFS cache).
- Label verification: `bash tools/check_view.sh LAT LON ALT TAG` renders the normal
  frame and a contour-only reference, then `tools/verify_isobar_labels.py` prints, per
  label: perpendicular **offset** (px), **tilt** (deg), **gap leak** (px), and whether
  the line is present. Acceptance: offset ≤ 2.5 px, tilt ≤ 12°, leak = 0.
- `NIMBUS_PERF=1` prints the label list to stderr; `NIMBUS_NO_ISOBAR_GAPS=1` and
  `NIMBUS_NO_ISOBAR_TEXT=1` produce the reference frame; `NIMBUS_TEX_LOG=1` logs every
  texture allocation with its size.

### Facts already measured (do not re-derive, but do re-check if a fix changes them)

- Render averages **15.7 ms** at 60 Hz (budget 16.7). Breakdown at rest: earth 7.9 ms,
  sky 1.6, ui 0.6–2, composite 0.1, present 1.
- GPU texture memory: **~300 MB** at 1000 km (was 337 before this work: sky dome
  6000×3000→3000×1500, satellite cloud frames halved, boot artwork released).
- Tile pool starvation was measured at **`starved=659`** in one session; pool raised to
  512 with a forced-LRU reclaim. **Verify `starved=0` in the next trace.**
- The weather pass used **16 texture taps per pixel** for pressure and 16 for cloud
  (Catmull-Rom); Beta29 replaced both with one hardware bilinear tap.
- **A 4K reproduction of the label bug exists**: at 3840×2160 the label pass produces
  **zero** labels on the desktop (`--width 3840 --height 2160`), while at 1920×1080 the
  same camera verifies 17/18 labels. This is unexplained and is the strongest lead.

### Things that have already been tried and did NOT fix it (do not repeat)

- Removing `glFinish()` from data updates; deferred texture deletion; double-buffered
  field textures; pooled tile textures; staggering satellite image uploads one per
  frame; moving the grid texture upload out of the fetch drain; bloom and flare only
  when the camera is settled; uniform caching; reducing the tile level aim; cutting
  satellite frame resolution; `render_scale` 1.25 → 1.0.
  Each of these helped the numbers slightly and left the felt experience broken.

### Hard rules

- **Do not change the visual look.** No colour, opacity, contour width, label size or
  map style changes without asking first. Do not remove features.
- **Never resize or re-encode a large texture at load time on the console.** That path
  has trapped the driver twice (SIGILL at `addr=4001a9`). Bake sizes into the asset.
- **Never create a texture in the same frame as a burst of network completions.**
- The tile *level selection*, hysteresis, cache policy and globe hand-over are frozen
  unless a measurement proves they are the cause; if so, say so before changing them.
- Keep the restore path intact: tag `pre-perf-20261203-1504`, branch
  `backup/pre-perf-20261203-1504`, `restore.sh` (verified OK), work on `perf/stability`.

---

## 1. PRIORITY 1 — hangs while navigating/zooming with a filter applied

Symptom: with pressure (or any filter) + wind on, panning and zooming stutter constantly
and occasionally freeze for 0.5–5 s. With no filter the app is comparatively smooth.

### Method (mandatory)

1. Reproduce on the console with a fixed scripted path — do not rely on "feel":
   cold start → zoom in 4 steps → pan 5 s → zoom out 4 steps → switch filter → repeat ×10.
   The 30 s `[watch]` line and `nimbus-stalls.log` are the record.
2. Build the attribution table before changing anything: for each stall line, which
   stage (`upd`, `pre`, `post`, `sky`, `earth`, `comp`, `ui`, `pres`) and what state
   (`tiles`, `up`, `umax`, `q`, `tex`, `gpu`). Sort by frequency × duration.
3. Only then pick the single largest contributor and change exactly one thing.

### Hypotheses to test, in order (each has a specific measurement)

- **H1 — deferred GPU work surfacing as a stall.** A stall that appears in `pres`/`comp`
  while the CPU work is small means the GPU queue is deep. Measure: sample
  `glGetError`-free timing around `present()` for 30 s and compare with `earth` time.
  If `present` tracks `earth` + uploads with a constant lag, the frame is GPU-bound, not
  CPU-bound. Fix direction: reduce GPU work (fill or texture bandwidth), not CPU code.
- **H2 — texture bandwidth from the weather pass.** The weather sphere samples a large
  LUT and field textures per pixel over the whole screen. Measure: render the pressure
  filter at a fixed camera with the field texture forced to 1×1 (temporary uniform) and
  compare `earth` ms. A large drop proves bandwidth/sampling is the cost. Fix: sample
  the LUT with a smaller table, or bake the ramp into the field texture at upload.
- **H3 — fill from overdraw.** Count full-screen passes in the filter path: the pressure
  branch draws a scrim pass AND a field pass over the entire sphere. Measure: time the
  filter with the scrim pass disabled. If it is a large fraction, merge scrim into the
  field pass (one draw) — visual result must be compared by screenshot.
- **H4 — tile upload stalls.** `umax` in the stall lines is sometimes 100–160 ms. Measure
  the distribution of `umax` while panning. If uploads dominate, the pool reclaim is
  still reusing a surface the GPU reads: add a 6-frame (not 3-frame) delay and re-measure.
- **H5 — per-frame allocations.** `std::vector` churn in the label pass, `place_boxes_`,
  per-tile uniform maps. Measure with `MALLOC` counters or a simple arena; if GC/alloc
  shows up, pool them.

### Acceptance gate for priority 1

On the console, scripted flow above:
- p95 frame ≤ 25 ms, p99 ≤ 33 ms with pressure + wind on;
- no frame > 100 ms in 5 minutes;
- `starved=0` in every `[watch]` line;
- 10 filter toggles leave `earth` ms and `gpu=` unchanged (±5 %) from before the toggles.

---

## 2. PRIORITY 2 — isobar labels off the line at zoomed-in levels

Symptoms: at 1000 km and closer the digits drift off the contour and the gap sits in the
wrong place; at continental zoom they are correct.

### The 4K reproduction (start here)

```bash
C="--skip-boot --data /tmp/nimbus-fb --wait 30 --lat 20.5 --lon 76.5 --alt 1000 --tilt 0 \
   --layer pressure --wind off --width 3840 --height 2160"
NIMBUS_PERF=1 ./build-desktop/nimbus --screenshot /tmp/a.png $C 2>&1 | grep "label sx" | wc -l
```

Today this prints **0**, while the same command at `--width 1920 --height 1080` prints
18. Find out which of the four early exits in `App::update_pressure_labels`
(`src/app/screens.cpp`) fires at 4K: `settings_.weather_layer != 2`, `label_fade_ < 0.01`,
`!g.valid`, or an empty anchor set. Instrument all four with `diag::eventf` and read
`nimbus-trace.log`. **Do not proceed until 4K produces labels at all.**

### Then the alignment itself

- The gap rects are now derived from the scene size (`kx = scene_w/vw`), not
  `ui_scale*render_scale`. Verify by A/B: with `NIMBUS_NO_ISOBAR_GAPS=1` the line must be
  continuous through the digits; with gaps on it must be absent inside `[hw-5, hw-1]`.
- The anchor must satisfy `|raster_value(lat,lon) - m| / |grad| / deg_per_px ≤ 1.2`.
  `raster_value` models the 256×128 sphere mesh (barycentric UV + Catmull-Rom). Verify it
  against the *drawn* line at 4K by sampling the reference image, not just the model.
- Verify at four cameras (400, 1000, 1800, 6000 km) × two resolutions (1920×1080,
  3840×2160). Acceptance: offset ≤ 2.5 px, tilt ≤ 12°, leak = 0, at **every** one.

---

## 3. PRIORITY 3 — contours look wavy / stepped

The user wants a moving-average style smoothing pass so the isobars read as clean curves.

- Current pipeline: `DataHub::apply_pressure_field` (`src/data/hub.cpp`) does a bilinear
  row resample of the 721-row source and **three** separable 1-2-1 passes on the 1440×720
  field before upload. The shader samples it bilinearly.
- Measure first: extract a contour polyline from the reference render at a fixed camera
  and compute its curvature spectrum (second difference of the tangent). Record the peak
  wavelength in pixels. Then sweep the number of 1-2-1 passes 2, 3, 4, 6 and the kernel
  (1-2-1 vs a 1-4-6-4-1 binomial), and pick the smallest smoothing that removes the
  measured peak without moving contours more than 1 px.
- Must not shift a contour more than 1 px at 1000 km, must not erase closed cells
  smaller than 3° across, and must keep the label harness passing (labels are re-fitted
  to the same field, so they follow automatically — verify).

---

## 4. Instrumentation to extend (only if a hypothesis needs it)

Existing: stage timings per frame, stall log, hang watchdog, `gpu=` bytes/textures,
`starved`, `pool`, tile queue, upload times, label prep time.
Add only when required, and make it zero-cost when off:
- GPU timer queries if the platform exposes them (fence + `glGetQueryObjectuiv`), else
  document that GPU time is inferred from queue behaviour.
- A per-frame "GL calls issued" counter.
- A dump of the current label set (lat, lon, value, screen pos, angle, hw/hh) when
  `NIMBUS_DUMP_LABELS=1`, so label bugs can be diffed against the reference image.

## 5. Reporting format (only after the gates pass)

For each of the three defects:
1. the measurement that identified the cause (before),
2. the single change made,
3. the same measurement after (p50/p95/p99, ms, px, counts — numbers),
4. the commit hash,
5. a screenshot/verification artefact in `releases/`.
If a change did not improve its number, revert it and say so.

## 6. Failure mode to avoid (this has already happened eight hours running)

Do not ship a build whose justification is "this should reduce cost". Every build must
carry a before/after number from the console's own logs, and the label work must carry a
`verify_isobar_labels.py` table at 4K. If you cannot produce those numbers, you have not
finished.
