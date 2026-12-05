# Phase 1 — the hard circular arc: diagnosis

Reference: `bugs/Test 60/screensaver.jpeg` (2522×1880). The defect is a **solid radial
disc** laid over the scene: a near-binary alpha boundary running from the top-centre
down to the bottom-right, inside which the map is darker and desaturated.

## What produced it

The v1 screensaver drew its legibility shading as a hard radial disc (a constant-alpha
fill whose alpha stepped to 0 at a fixed radius) instead of a gradient. Measured on the
reference, the boundary is a single-pixel luminance jump (median-41 filtered scan:
≈ 5–6 luma units broad, with the chroma/Nyquist edge sharper at the arc itself); the
disc is a filled shape, not a falloff, so its edge cannot be hidden by dithering.

## What the current build does

`App::draw_screensaver` now issues **one** scrim pass (`Ui::saver_scrim`, shader mode 6):

```
vert = smoothstep(0.30, 1.0, v)                  // smooth lower-third darkening
diag = 1 - smoothstep(0.0, 1.0, 0.5*(u + (1-v))) // straight 45° bottom-left falloff
alpha = max_alpha * clamp(vert*0.63 + diag*0.37, 0, 1)
```

Both terms are C1, they add, and the iso-contours are straight lines — there is no
radial edge to see as a disc.

## Proof (gradient rendered alone over flat grey)

`NIMBUS_VIGNETTE_PLOT=1` draws a flat mid-grey field then the scrim only, so the
profile can be measured without map, labels or panel.

| Render | max luminance step / pixel |
|--------|----------------------------|
| 1920×1080, lines y=25/50/75 % + BL→TR diagonal | **0.39 %** |
| 3840×2160, same lines | **0.39 %** |

Far below the ~1 %/pixel threshold. Alpha is exactly 0 with zero slope toward the
top-right; peak 0.35 at the bottom-left corner. Images: `/tmp/vig-1080.png`,
`/tmp/vig-4k.png`, real-scene `/tmp/scrim-scene-1080.png`, `/tmp/scrim-scene-4k.png`.
