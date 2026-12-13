# EarthRitu smoothness: iOS-grade pan/zoom without losing visuals

Implementation prompt for a fresh engineer. Work from the `stable-100km` branch
(`01.200.017`) in a checkout of the app, keep the frozen tile rules in `AGENTS.md`
intact, and verify every phase on the PS5 console before moving to the next one.

Line numbers below were checked against `stable-100km` at commit `5026df4`. They
drift as code moves: re-grep the quoted symbol before editing.

---

## 1. CONTEXT & USER SYMPTOMS

EarthRitu is a native PS5 homebrew globe app (title `PPSA99060`) that streams
raster tiles from a disk/HTTP cache and draws weather layers over them. The
stable baseline is build `.009` plus the 100 km / 50 km satellite zoom work,
tracked as `stable-100km` at version `01.200.017`.

Users report four symptoms while panning and zooming:

1. **Blur then jump.** Tiles stay blurry for roughly a minute and then snap to
   the new level while the camera is still moving. The scene never converges
   smoothly; it updates in steps.
2. **Clouds too close.** The globe cloud layer is visible far too zoomed in,
   including rotating cloud imagery at the edges of the 1698 km frame.
3. **Coast looks black.** At 50 km the coastline reads as a black or cropped
   edge instead of real beach and continental-shelf imagery.
4. **Progressive lag.** The app gets slower the longer it runs. Worst cases are
   50 km panning, zoom-out, and the temperature filter.

Console profile recorded on the baseline (use as the Phase 0 reference, not as
a target):

| Metric | Early session | Late session |
|---|---|---|
| Frame mean | 18.1 ms | 33.9 ms |
| `prepare_tiles_inner` | 2.0 ms | 10.5 ms |
| Upload median | ~1 ms | ~1 ms |
| Upload outliers | 24 uploads at 84–702 ms | same |
| 750 ms upload pause | engaged 21× | engaged 21× |
| `draw_lines` mean | 3.7 ms | 3.7 ms |
| `post_end` mean | 5.6 ms | 5.6 ms |

Interpretation: steady work is not the problem; the tail is. A handful of
multi-hundred-millisecond uploads stall the frame, the stall makes the queue
back up, and the backed-up queue makes the next frame's prepare pass more
expensive. That feedback loop is the shape to break.

---

## 2. VERIFIED ROOT CAUSES

Each item was read in the source, not inferred from the symptoms.

### 2.1 Queue drain under repeated upload pauses
`src/gfx/earth.cpp` `pump_uploads_inner` (pause check near line 1822, pause set
after `upload_ms > 30.0` near line 1874, queue cap 64 near lines 1584/1620).
After any upload over 30 ms the renderer pauses all uploads for **750 ms**. With
21 engagements in a session the 64-entry queue keeps refilling while draining
is frozen, so a level's tiles arrive long after the camera asked for them. The
moving fast-path only pumps `0.0015 s` (1.5 ms) of upload work per frame
(line ~1270), so a 90 ms driver layout cannot be absorbed even outside a pause.

### 2.2 Pending re-ask horizon
`src/gfx/earth.cpp:1419-1426` and `1665-1673`: a token already in flight is
skipped for **8 s**, and a failed token is back-dated so it becomes re-askable
after 6 s. Combined with 2.1, a request for a level the camera has already left
is not cancelled; it is drained, uploaded, and only then evicted.

### 2.3 60 s asset rescan on the main thread
`src/gfx/earth.cpp:816-837` (`rain_next_check_ = now + 60.0`,
`cloud_next_check_ = now + 60.0`) and the reload bodies at `817-854`. Every
minute the renderer re-reads `rain.png` and `cloud.png` from disk and uploads
them as **4096×2048** RGBA textures on the render thread. That is tens of MB of
allocation and a driver upload in one frame: the periodic hitch that matches
"blurry for a minute then jumps".

### 2.4 Globe cloud opacity has no height gate
`src/gfx/earth.cpp:1218-1219` sets `uClouds` to `0.72` (or `0.30` with a weather
layer) whenever clouds are visible. `assets/shaders/earth.frag:39-41` drifts the
cloud UVs by `uTime * 0.00012` unconditionally. There is no altitude check, so
the photographic globe clouds stay at full strength under the tile layer and
their drift is visible at the 1698 km frame edge.

### 2.5 Rain cloud field gated only by layer
`src/gfx/earth.cpp:2348` draws the global cloud texture when `layer == 1`
regardless of camera height, so a 4096×2048 cloud sphere is drawn at 50 km where
its texels are metres wide.

### 2.6 Shore darkening at high zoom
`assets/shaders/tile.frag:95-117`: when `uLandShadow > 0.5`, an ocean mask
(2048×1024) is sampled ±2.4 texels and ±4.8 texels and the result multiplies
colour by up to `1 - 0.62`. At 50 km each texel is tens of km, so the whole
coastal band is darkened by 62 %, which reads as a black crop over real shelf
imagery.

### 2.7 Near-black underlay and weakest-link trimming
`src/gfx/earth.cpp:1236-1238` sets the unloaded-quad underlay to
`(0.035, 0.050, 0.062)`. `trim_cache` (`src/gfx/earth.cpp:1893-1921`) protects
only `visible_set_`; ancestors of a visible quad are evicted by LRU even though
the child's fill depends on them. When both happen at once the user sees a black
hole where the pack does have imagery.

---

## 3. TARGET ARCHITECTURE

iOS/Google-maps behaviour adapted to a fixed-function PS5 GPU:

- **Continuous zoom.** Never wait for a level to pop. Overzoom-scale resident
  tiles (`uv` sub-rect of the parent) while the target level streams, then
  cross-fade the swap over ~200 ms. The settled pixel must be identical to
  today's single-level draw.
- **Velocity-predicted prefetch.** Derive pan velocity and zoom velocity from
  camera deltas. Request margin tiles in the movement direction and the next
  level when zoom velocity is sustained. Serve from the existing disk tile cache
  (`net.cpp:344-346` keys `tiles/…`, `hub.cpp:2569-2573` with `max_cache_age =
  -1`) and the offline pack first; the network is the fallback, not the path.
- **Decode-ahead, bounded.** A small decode queue (2–4) ahead of the upload
  queue, with off-screen cancellation: a decoded or queued tile whose key is no
  longer in the predicted set is dropped, not uploaded.
- **Upload pacing by measured cost.** Keep the existing rule of at most one
  texture upload per frame. Never burst. When a driver layout exceeds the frame
  budget, do not stop all uploads for 750 ms; skip this frame's upload and try
  again next frame, and count the skip in the trace.
- **Frame budget with ceilings.** From the profile, allocate per-scope ceilings
  (tiles prepare/draw, `post_end`, `draw_lines`, labels) and degrade *only while
  moving* when a ceiling is exceeded.
- **MAD gate.** Any motion-only degradation must be proven invisible when
  settled: render the same camera before and after and require mean absolute
  difference `0` on the settled frame.

---

## 4. PHASED PLAN

Every phase is independently installable, gets its own version bump, and has a
console acceptance check. Do not merge phases.

### P0 — Instrumentation and thresholds

Use the existing `profile.on` / `profile.log` scopes (`pump_uploads_inner`,
`prepare_tiles_inner`, `tile_texture`, `draw_tiles`, `draw_lines`, `post_end`)
and the stall lines (`diag::upload`, `diag::pause`). Add per-scope p50/p95/max
to the log summary and a session-thirds breakdown.

PASS thresholds:
- Frame median ≤ 16.7 ms while panning or zooming at 50 km, 100 km and 2500 km.
- No frame over 100 ms in a 5-minute session.
- `prepare_tiles` trend flat: last-third mean within 10 % of first-third mean.

Deliverable: a log format change only, no behaviour change.

### P1 — Kill the 60 s jump and the pause feedback loop

- Stop the main-thread rain/cloud reload. Either reload only when settled, or
  chunk the 4096×2048 upload across frames through the ordinary upload queue.
  Never upload a 32 MB asset inside one frame (`earth.cpp:816-854`).
- Replace the global 750 ms pause with a per-frame skip: one upload attempt per
  frame, and if it exceeds the budget, count it and try again next frame
  (`earth.cpp:1817-1890`).
- Cancel stale requests: when the camera leaves a level, drop its queued and
  in-flight tokens instead of draining them (`earth.cpp:1419-1426`,
  `1584-1637`).

Acceptance: 5-minute pan at 50 km shows no periodic hitch at the 60 s mark; the
pause counter is 0 or each pause is ≤ 1 frame; queue depth stays below the 64
cap without sustained saturation.

### P2 — Cloud gating

- Globe clouds (`uClouds`) fade in with height: fully off below 4000 km,
  `smoothstep` to the current value between 4000 and 8000 km, unchanged above
  8000 km. The settled orbital look above the band must be pixel-identical.
- Rain cloud sphere fades 600→400 km and is hidden below 400 km
  (`earth.cpp:2348`).

Acceptance: at 50 km and 100 km no globe cloud is visible; at 2500 km none; at
orbital height the montage matches the baseline; the rotating-cloud artifact at
the 1698 km frame edge is gone.

### P3 — Coast truth

- Scale `uLandShadow` strength by camera height: full above 1000 km, ~0.1 at
  50 km.
- Express mask offsets in km, not texels, so the band is constant on the ground
  (`tile.frag:95-117`).
- Protect pack ancestors from `trim_cache` while any visible quad needs them
  (`earth.cpp:1893-1921`).
- Never draw the near-black underlay where the pack has a tile: use the parent
  fill or the globe (`earth.cpp:1236-1238`).

Acceptance: a 50 km coast screenshot (e.g. Goa or Kerala) shows natural beach
and shelf colour, no black band, no 62 % darkening ring; settled MAD versus a
reference with shadow disabled is bounded by the intended ~0.1 strength.

### P4 — Prefetch

- Compute pan/zoom velocity from camera deltas.
- Request margin tiles in the direction of motion and the next level when zoom
  velocity is sustained for ~150 ms.
- Disk cache first; log hit rate per session.
- Cancel everything outside the predicted set.

Acceptance: disk-cache hit rate rises measurably in the trace; after a fast
zoom-in and stop, the target level is fully resident within 2 s; no increase in
upload outliers.

### P5 — Frame budget pass

Use the P0 thirds to attack the top scopes in order: `draw_lines`, `post_end`,
`earth_render` spikes, then city-label first-frame atlas bake off the motion
path. Each change must pass the settled-MAD=0 gate.

Acceptance: last-third frame mean within 10 % of first-third; `draw_lines` and
`post_end` p95 within their P0 ceilings; no visual difference in the settled
montage.

---

## 5. NON-GOALS & CONSTRAINTS

- No visual downgrade at rest. Motion-only changes must pass the MAD gate.
- No BC1 and no atlas textures: both are banned by the frozen history (atlas →
  flicker/banding, BC1 → console crash).
- Keep the 200 / 240 tile budgets unless P0 data justifies a change.
- No new data sources.
- Changes to the stable `.009` tile logic only as listed in this document.
  The frozen behaviour in `AGENTS.md` stays frozen.
- Version bump per install, plus the `sce_sys/param.json` upload.
- Rollback tag `stable-v01.200.012` must remain restoreable at every point.

---

## 6. ACCEPTANCE (console, user-driven)

One 5-minute hard session covering:
- pan and zoom at 50 km, 100 km and 2500 km,
- the temperature filter on.

Pass criteria:
- No hang over 1 s.
- No blur-stuck frame over 5 s.
- No cloud below its gate.
- Coast imagery natural at 50 km.
- Profile thirds flat: last-third frame mean within 10 % of first-third.

Record the trace, a screenshot montage per phase, and the version installed.
