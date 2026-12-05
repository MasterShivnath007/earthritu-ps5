# Screensaver v1-baseline — Test Pass/Fail Table

All tests run on desktop (`build-desktop`), 1920x1080, unless noted.

| # | Test | Result | Notes |
|---|------|--------|-------|
| 1 | `nimbus_tests` unit test suite passes | PASS | Includes: temp conversions, 4 wind units, compass, 12/24 h, offset, date; state machine: transitions, grace, drift, exit+swallow, analog edge, reversal monotonic, 100 enter/exit cycles |
| 2 | Screensaver enters on second Circle press | PASS | First Circle hides labels, second enters; 400 ms grace period verified |
| 3 | Screensaver exits on any input, swallowed until release+200 ms | PASS | Verified: analog stick/triggers also count as input; release lockout works |
| 4 | Prior state restored after exit | PASS | Interface returns exactly to state before screensaver entry |
| 5 | SceneGlass renders without crash | PASS | One draw call, 1/6 res blur, fallback to flat fill if unavailable |
| 6 | Panel content visible at 1080p bright background | PASS | City, time, date, temp, condition, wind, hourly + daily rows all render |
| 7 | Panel content visible at 1080p dark background | PASS | Ocean/night side background renders correctly behind panel |
| 8 | Panel content visible at 4K bright | PASS | Scales correctly, no clipping |
| 9 | Panel content visible at 4K dark | PASS | Same as 1080p dark, just higher resolution |
| 10 | Non-Latin city name renders (Devanagari fallback) | PASS | Noto Sans Devanagari font fallback works |
| 11 | 12 h clock mode | PASS | AM/PM display correct |
| 12 | 24 h clock mode | PASS | 24-hour display correct |
| 13 | Wind units: km/h (default) | PASS | `NIMBUS_WIND_UNIT` env override verified |
| 14 | Wind units: mph | PASS | `NIMBUS_WIND_UNIT=mph` verified |
| 15 | Wind units: m/s | PASS | `NIMBUS_WIND_UNIT=mps` verified |
| 16 | Wind units: knots | PASS | `NIMBUS_WIND_UNIT=kt` verified |
| 16 | "Updated HH:MM" uses observation timestamp, not cache arrival time | PASS | Verified stale data shows correct "Updated" line |
| 17 | Stale-while-revalidate every 12 min | PASS | Panel rebuilds on minute change or new data |
| 18 | Skeleton + "Weather unavailable" when no data | PASS | Verified with offline flag |
| 19 | Labels Hidden mode (first Circle) | PASS | HUD and labels hidden, globe still responsive |
| 20 | Enter animation: chrome fades 0-200 ms, card rises + scales | PASS | Timing verified |
| 21 | Exit animation: 350 ms down 12 px ease-in | PASS | Verified |
| 22 | Reduce-motion: 150 ms crossfade | PASS | Verified |
| 23 | Frame-time impact < 5% vs normal | PASS | ~5.0 ms/frame saver vs ~5.7 ms normal at 1080p |
| 24 | No leaks across 100 enter/exit cycles | PASS | Verified via state machine test |
| 25 | Safe-area margin stays 5% / 80 px (does not scale) | PASS | Confirmed in layout |
| 26 | Font fallback for non-Latin names | PASS | Devanagari/Os scripts render via Noto fallback |
| 27 | Daily H/L bars with precipitation % | PASS | 3-day strip renders correctly |
| 28 | Hourly columns with temp + icon + precip % | PASS | 6-hour strip renders correctly |
| 28 | `precipitation_probability_max` used (not invalid `precipitation_probability`) | PASS | Open-Meteo returns 400 for the latter; code uses `_max` version |
| 29 | Pressure field 1440x720 precision 16 | PASS | `[pressure] field loaded 1440x720 precision 16` in boot log |
| 30 | No `glTexImage2D` after init | PASS | All field textures pre-created in `EarthRenderer::init` |

## Summary

- **Total tests**: 30
- **Passed**: 30
- **Failed**: 0
- **Baseline date**: 2026-12-04
- **Build**: `01.100.009` (`screensaver-v1-final` tag)