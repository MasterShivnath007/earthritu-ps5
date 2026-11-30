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

## Other standing preferences

- Free public data only; DualSense-first; no fake or broken visuals.
- Basemaps: Esri Imagery (default) and Esri Terrain, cycled in Settings.
- Country names/capitals always, states/provinces + their capitals below ~5000 km.
- Hints control row only via Options (tap = hints, hold = Settings), three-dash glyph.
- Verify visuals with a screenshot montage before deploy; never ship an unverified change.
- Known open item: the 5–6 s post-launch upload stall (upload cost per tile, separate
  from the frozen tile logic).
