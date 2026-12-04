# Screensaver — reuse map and implementation plan

New mode: a tvOS-style glass weather-and-clock panel over the live globe. This document lists
what is reused, the state machine, the data flow, and the performance budget. Nothing here adds
a weather provider or a setting.

## 1. Modules reused (no new subsystems)

| need | existing module | notes |
|---|---|---|
| current location, name, lat/lon | `Settings` + `DataHub::places()` / `App::home_city_` | the same source the HUD uses |
| units (°C/°F, km/h, mph, m/s, knots, 12/24 h) | `Settings` (`celsius`, `wind_kmh`, `clock_24h`) | one conversion helper, unit-tested |
| current conditions, wind, hourly, daily | `DataHub` → `WeatherGrid` (`temperature`, `wind_u/v`, `precipitation`, `cloud`) and the point forecast `hub_.request_point()` result already drawn in the HUD pill | the screensaver reads the same fields; no second fetch path |
| sunrise/sunset, time zone, date | `app/astro.hpp` (`compute_sky`), `app/timeutil.hpp` | day/night icon variants from the same sun elevation |
| text | `Ui::text`, `Ui::text_rotated`, `FontAtlas` | same atlas; screensaver text is one batch rebuilt on minute/data change |
| icons | `Ui::icon` (lucide) for UI marks; weather glyphs drawn as a small procedural atlas (task 4 says draw vector icons if none exist) | the icon font has no weather set |
| animation/easing | the frame `dt`, `smoothstep`, and the existing fade helpers (`label_fade_`, `screen_fade_`) | one progress value + velocity per animation |
| input | `platform::Input` (`pressed`, `buttons`, `lx/ly/rx/ry`, `l2/r2`, `mouse_*`) with the existing edge-detection helpers | the app already tracks press edges |
| screen state | `App` (`screen_`, `modal_`, `hud_visible_`, `ambient_`) | the screensaver is a new `UiMode` orthogonal to these |
| colours | `kAccent`, `kText`, `kMuted`, `kDim` | panel tint derived from the blurred luminance |

## 2. State machine

```
Normal --O--> LabelsHidden --O--> Screensaver
   ^              |                   |
   +--------------+-------------------+
        (any input exits; restore the exact prior mode)
```

- `UiMode { Normal, LabelsHidden, Screensaver }` in `App`.
- First **O** press: `labels` toggles (exactly today's behaviour) and the mode becomes `LabelsHidden`.
- Second **O** inside `LabelsHidden`: enter `Screensaver`.
- While `Screensaver`: **any** input exits, and that input is **swallowed** until all buttons are
  released and 200 ms have passed, so the exiting press cannot also toggle a filter or move the camera.
- Ignore all input for the first 400 ms after entering (the O release must not exit).
- Optional idle auto-start behind `kAutoScreensaverMinutes = 0` (0 = off).
- On exit, restore: previous `labels` state, active filter, camera (untouched anyway), cursor/hud state.

## 3. Enter / exit animation

One driver value per animated property (`progress_`, `card_y_`, `blur_`), advanced by `dt` with a
critically damped spring, so a reversal mid-animation reverses smoothly without popping.

Enter, 1.2 s: chrome fade 0-200 ms; card 150-700 ms (rise 24 px, scale 0.98→1.0, blur 0→full);
content stagger 300-1100 ms at 90 ms intervals (fade + 10 px rise).
Exit, 350 ms: card and content fade out together, move down 12 px, vignette and dim release.
`kReduceMotion` (if the platform exposes it) collapses both to a 150 ms cross-fade.

## 4. Data flow

- Prefetch on entering `LabelsHidden` so the second press shows a filled panel instantly.
- The panel needs: current temp / condition / feels-like / wind, next 6 h, next 3 days, H/L.
  All of it is derivable from the fields the HUD already has; hourly/daily come from the same
  `hub_.request_point()` payload the location pill uses (already cached, already off-thread).
- Refresh every 12 min, stale-while-revalidate: keep the last good payload, render it, replace when
  the new one lands. Never block a frame; the network worker already delivers asynchronously.
- Failure: last cached data plus `Updated HH:MM`; with nothing at all, skeleton rows and
  `Weather unavailable`. Exponential backoff 30 s → 1 → 5 → 15 min.
- Update the clock once per minute; rebuild text geometry only when the minute or the data changes.
- Handle midnight rollover, DST, and location change (panel re-reads the settings each data refresh).

## 5. Rendering and budget

- Panel: rounded 32 px (1080p), sitting at a 5 % / 80 px safe margin in the bottom-left.
- Glass: blur only inside the panel's scissor rect, from a 1/4 then 1/8 downsample of the scene
  target (dual-Kawase), refreshed at 12 fps and interpolated; +20 % saturation; tint alpha picked
  from the mean luminance behind the card (0.18-0.45) so text stays legible on cloud and on ocean.
  If the framebuffer format or blur path is unavailable, fall back to a 0.62 alpha dark panel.
- One overlay batch after the scene. No per-frame allocation, no layout, no GL queries or syncs.
- Budget: ≤ 1 ms GPU and ≤ 0.5 ms CPU at 1080p; the base frame must rise < 5 %.
- Free or park all screensaver resources on exit; verify 100 enter/exit cycles leave texture
  count and `gpu=` in the watch line unchanged.

## 6. Tests to run on implementation

- state machine: Normal → Labels → Screensaver → exit restores labels-hidden; rapid O presses;
  reversal mid-animation.
- input: each button, trigger past 25 %, stick past 0.25, touchpad exits; the exiting input does
  not reach its normal action; stick drift (< 0.25) does not exit.
- visuals: 1080p and 4K, bright cloud and dark ocean/night backgrounds, long and non-Latin city
  names, every unit combination.
- data: offline, slow, malformed, midnight, DST, location change.
- performance: frame-time delta < 5 %, 60 fps during enter/exit, 8-hour soak with flat memory.
- compatibility: each filter active, tile streaming running.

## 7. Work order for implementation

1. `UiMode` + input swallowing + enter/exit of a bare dimmed panel (no glass), unit tests.
2. Clock/date/city block, rebuilt once a minute.
3. Weather block from the existing fields, with unit conversions and tests.
4. Hourly strip and daily rows.
5. Glass: downsample + blur inside the scissor, adaptive tint, fallback path.
6. Icon atlas and idle animations; burn-in drift.
7. Prefetch on LabelsHidden; stale-while-revalidate; failure states.
8. Full test pass with numbers and screenshots.
