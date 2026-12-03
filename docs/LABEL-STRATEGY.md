# STRATEGY — isobar labels off the contour line at ~1800 km zoom

Nimbus/EarthRitu, PS5 native app (`PPSA99060`), C++17, OpenGL 3.3 via Mesa on the
console. Desktop build available for reproduction. This is the label-placement
defect only: the inline contour labels (`—— 1015 ——`) sit correctly on the lines at
continental zoom and drift 20–65 px below/left of the contour at ~1800 km and
closer, with the displacement growing toward the screen edges. Some labels near
screen centre are correct. The user's TV is 1080p; the fix must be
resolution-independent.

Follow this in order. Do not report until the gate in §6 passes.

---

## 1. The bug, stated precisely

At zoom-out the digits sit inside a gap cut in the contour. At ~1800 km some
labels sit **below** the drawn line by 20–65 px, and the gap in the line appears
somewhere other than around the digits. The error is **systematic, not random**:
near the screen centre labels are mostly correct, and the displacement grows
toward the edges. That pattern — zero at centre, growing outward — is the
signature of either (a) the labels being computed against a *different field*
than the one the shader draws, or (b) a *radial/interpolation* error in the CPU
model of the sphere mesh, largest at quad centres and screen edges.

## 2. Verified facts (do not re-derive; re-check only if you change the code)

- The harness (`bash tools/check_view.sh LAT LON ALT TAG`) passes at
  1920×1080 on the desktop at 400 / 1000 / 1800 / 2504 km: 20–22 of ~21–25
  labels on the line, offsets 0.0–0.2 px. **The same code misplaces labels on
  the console at the same zoom.** The desktop and console therefore differ in
  state, not in code.
- The sphere mesh is `make_sphere(1.0f, 256, 128)` (`src/gfx/mesh.cpp`) with UV
  `u = lon/360+0.5`, `v = 0.5−lat/180`, triangles (A,B,C) and (A,C,D) per quad —
  exactly what `raster_value` in `src/app/screens.cpp` models. The geometry
  model is not wrong.
- A diagnostic build (Beta35, `01.000.094`) is already installed on the console.
  On the first label build it writes one line to `/data/nimbus/nimbus-trace.log`:
  `labels field: hi_res=? values=? step=? pmin=? pmax=?` plus three sample
  anchors (lat/lon/value/chord). **Read this line first.** `values` must be
  `1036800` (1440×720). Pull it over FTP
  (`192.168.29.175:2121`, `anonymous`/`codex`, file `/data/nimbus/nimbus-trace.log`).
- The pressure layer draws from the 0.25° GFS field (`uPressureLayer` pass,
  16-bit R16 texture) when `pressure_hi_res_` is true; the label pass samples
  the same floats only when its own `hi_res` flag (`earth_.pressure_hi_res() &&
  hub_.gfs_pressure_values().size() == 1440*720`) is true. **These two flags can
  disagree.**

## 3. Hypotheses, ranked, each with the experiment that confirms or kills it

### H1 (most likely) — the labels are fitted to the coarse 1° field while the shader draws the 0.25° field

The two fields' contours differ by up to ~1 hPa, which at synoptic gradients
(~1 hPa/degree) displaces a contour by 0.5–1° ≈ **25–50 px at 1800 km** — exactly
the observed 20–65 px. At zoom-out the two fields' contours nearly coincide, so
the error is invisible — matching "works zoomed out, breaks zoomed in".

Ways the flags can disagree on the console while agreeing on the desktop:
`gfs_pressure_values_` is only filled by `apply_pressure_field` (live fetch or
`load_cached_pressure` warm start). If the console's cache file
`/data/nimbus/cache/gfs/pressure_0p25.txt` is stale (>6 h) or fails to parse,
`values` stays empty → label `hi_res` = false → labels use the 720×360 `uData`
grid. Meanwhile `pressure_hi_res_` on the renderer side may still be true from an
earlier live fetch, or false-but-then-true, so the *drawn* line switches to the
fine field while the anchors were built against the coarse one and are only
rebuilt when the generation counter moves.

**Experiments (in this order):**
1. Read the Beta35 diagnostic line from the console trace. `values=0` or
   `hi_res=0` confirms it immediately.
2. If the line is ambiguous, reproduce on the desktop by forcing the mismatch:
   set an env `NIMBUS_LABEL_COARSE=1` that makes the label pass use the coarse
   sampler while the draw keeps `uPressureLayer=1`, render at 1800 km, and
   measure the offsets with the harness. If the offsets match 20–65 px growing
   toward the edges, H1 is proven and you have a local reproduction.
3. Check `/data/nimbus/cache/gfs/pressure_0p25.txt` on the console: size and
   mtime. It must be ~11 MB and fresh. A stale/absent file plus a live fetch
   arriving at t≈20 s also creates a window where anchors are coarse and the
   draw is fine.

**Fixes (once confirmed):**
- Make both flags derive from a single source of truth: a method on the
  renderer, e.g. `earth_.pressure_source()` returning
  `{none, coarse, fine}`, and have the label pass switch on that — never on its
  own view of a second vector.
- Rebuild anchors whenever the source changes (the generation counter already
  exists; make it also encode the source, not just the vector identity).
- On a warm start, if `gfs_pressure_values_` is empty, treat the pressure layer
  as coarse for **both** the draw and the labels until the fine field actually
  lands (the draw branch already gates on `pressure_hi_res_`; make the label
  gate identical).

### H2 — the barycentric mesh model fails at screen edges

`raster_value` picks the triangle containing the projected point; when neither
does (degenerate screen quads, floating-point at quad edges) it falls back to
"closest miss", which can pick the wrong half of the quad and extrapolate the UV
from the wrong triangle. That error is largest far from quad vertices and can
be tens of px at the screen edges.

**Experiment:** instrument `raster_value` with a counter that increments every
time the fallback path runs (neither triangle contains the point). Log it in the
watch line. If the count is non-zero during a pan at 1800 km, H2 is live.
**Fix:** when neither triangle contains the point, choose by the sign of the
cross product against the shared diagonal (the same top-left rule the
rasteriser uses) rather than by "closest miss"; or clamp the point into the
nearest triangle before interpolating.

### H3 — the chord march lands on a different contour branch

The angle comes from two points marched ±(label width) along the tangent and
Newton-snapped back. In a folded field the snap can land on an adjacent branch,
rotating the text across the line. The user reports position errors, not just
rotation, so this is secondary — but fix it with the existing
march-collapse guard (require the marched point to have travelled ≥ 55 % of the
reach) if H1 and H2 are clean.

## 4. The robust fix that retires this whole class of bug (do this regardless)

The architecture's fragility is that the CPU *models* what the fragment shader
computes (mesh-interpolated UV + sampling). Any divergence anywhere produces
misplacement. Two ways to make the model and the rasteriser provably agree:

**A. Densify the weather sphere.** `make_sphere(1.0f, 512, 256)` for the weather
pass only (a second mesh, or raise the shared one). Mesh interpolation error
drops by 4×, to sub-pixel at every zoom, and `raster_value` can then sample in
plain lat/lon→texel space with no barycentric modelling at all — delete the
model, keep a direct `tex_sample`. Vertex cost rises from 196k to 786k
triangles, trivial for this GPU; verify the frame-time gate still passes.
*Note: this touches the shared `sphere_` mesh — if other passes share it, build
a dedicated `weather_sphere_`.*

**B. Verify against the rendered line, not the model.** Add a debug-only pass
(after the weather draw) that reads back a 64×64 px region around each label
(`glReadPixels` of that rect, debug builds only) and checks the contour is
present at the expected offset; log any label that fails. This turns the
user's screenshots into an automated regression check and would have caught
this bug on day one. Gate it behind `NIMBUS_LABEL_VERIFY=1`.

## 5. Method

- One hypothesis at a time; the experiments above are cheap and decisive.
- The console diagnostic line (§2) is one FTP read away — do it before writing
  any code.
- Keep every fix behind the existing rebuild-key architecture (anchors in
  geographic space, rebuilt on data/interval/zoom/pan change) — do not move to
  per-frame anchor computation; it costs ~2 ms per rebuild and the per-frame
  projection is not the defect.
- The gap rect and the digits must be derived from the same numbers they use
  today (`kx = scene_w/vw`, `hw = tw*0.5 + 12`, `hh = th*0.5 + 5`) — these are
  verified correct at 1080p.

## 6. Acceptance gate

- Harness passes at 400 / 1000 / 1800 / 2504 km at 1920×1080 **and** the console
  shows labels on the line at 1800 km (user confirms).
- The Beta35 diagnostic line reports `hi_res=1 values=1036800`.
- The fallback-path counter (H2 instrumentation) reads 0 during a 60 s pan.
- The label-verification pass (§4 B), if enabled, reports zero failures over a
  60 s scripted pan.

## 7. File map

- `src/app/screens.cpp` — `App::update_pressure_labels` (anchors, `raster_value`
  mesh model, `tex_sample`, gap rects), `App::draw_pressure_overlay` (digits).
- `src/gfx/earth.cpp` — `draw_weather` (`uPressureLayer` branch, `uData`
  fallback), `set_global_pressure` (sets `pressure_hi_res_`), `update_weather`
  (grid texture, deferred to next draw).
- `src/data/hub.cpp` — `apply_pressure_field` (fills `gfs_pressure_values_`),
  `load_cached_pressure` (warm start, 6 h freshness window on
  `cache/gfs/pressure_0p25.txt`).
- `assets/shaders/weather.frag` — contour line, gap mask
  (`uIsobarLabelRect/Rot/Bounds`), field sampling.
- `src/gfx/mesh.cpp` — `make_sphere`.
- `tools/verify_isobar_labels.py`, `tools/check_view.sh` — the harness.
