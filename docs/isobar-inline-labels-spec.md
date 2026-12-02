# Inline isobar labels — zoom.earth style (`-------- 1016 --------`)

This is the full implementation prompt/spec for drawing pressure labels as part
of the contour line itself, the way zoom.earth does it:

```
----------------- 1016 ----------------- 1021 ---------------- 1026 ---------------
```

The line is interrupted where the number sits; the number is rotated along the
line; the position is fixed on the contour and never regenerated per frame.

## 1. How the reference renderers do it (research)

- **matplotlib** `contour.clabel(..., inline=True)`: label positions are chosen
  along the contour polyline, then the contour **vertices inside the label's
  bounding box plus padding are removed**. The line data itself is edited, so the
  gap is real — nothing is painted over it.
- **QGIS / ArcGIS line placement**: the label engine (PAL) finds low-curvature,
  long segments on the line, renders the text rotated to the local tangent, and
  clips the line to the label shape. Same principle: **mask the line, don't
  cover it**.
- **Web maps (Mapbox GL, zoom.earth)**: isobars are screen-space vector
  polylines; labels are placed at a parameterized position along each polyline,
  the polyline is split at the label's t-range, and the glyph run is drawn
  rotated in the gap. Again: the line breaks.
- **The one rule all three share**: the label *replaces a segment of the line*.
  A box painted on top of the line reads as a sticker, not as part of the line,
  because the background under a painted box is a flat colour while the real
  background is the live field (gradient, wind streaks, basemap). The break
  must happen in the layer that draws the line.

## 2. What that means in our renderer

Our isobars are not polylines; they are drawn in the fragment shader
(`weather.frag`, `uLayer == 2`) from the pressure field value:

```glsl
float d = abs(fract((value - lo) / step_hpa + 0.5) - 0.5) * step_hpa;
float line = 1.0 - smoothstep(w * 0.5, w * 1.5, d);
color = mix(color, vec3(1.0), line * uContourAlpha);
alpha += line * uContourAlpha;
```

So "splitting the polyline" translates to **masking `line` inside each label's
rotated screen rect**. Per label, per fragment, the cost is one rotated-rect
test; the array is bounded at 16. The UI then draws the digits in the same rects
— no backing quad, no field-coloured box: the gap shows the live field, exactly
like the reference renderers.

## 3. Exact contract

### 3.1 Anchor selection (cached, never per-frame)

- Anchors live in **geographic space** (`lat`, `lon`, `value`), chosen on the
  **same field the shader draws**: the 1440×720 8-bit GFS pressure texture
  (the `uPressureLayer` pass samples it with Catmull-Rom). Keep a CPU copy of
  those bytes in the data hub and sample it with the identical Catmull-Rom
  taps, so "snapped to the field" means "on the drawn line", not "on a
  different copy of the data".
- Candidate crossings come from the 1° grid scan (south-to-north in a 5°
  latitude band, 30° longitude sector, two per contour, ≥5°/7° apart), then a
  3-step Newton snap onto the 0.25° field solves `v(lat,lon) = m`.
- Reject anchors on short closed loops: sample ±1° **along the contour
  tangent**; if both ends leave the level by > 0.8 × interval, the contour is
  too short to break. **Tangent direction is perpendicular to the gradient**:
  moving along the contour, `(dlat, dlon) = (−∂v/∂lon, +∂v/∂lat)`. Getting
  this transposed points across the isobar and rejects every anchor.
- Label values are `pressure_min + n × step` where `step` is the exact
  band-locked `uContourStep` the shader is drawing with — never a separate
  spacing rule, or the label lands between two drawn contours.
- **Rebuild triggers only**: new grid data, interval change, 5° band crossing,
  30° sector crossing. Nothing else. While the camera moves inside a
  band/sector the anchors are pinned to the ground.

### 3.2 Per-frame work (bounded, cheap)

Per frame, before the pressure pass draws:

1. Project each cached anchor at the **weather shell radius**
   (`kEarthRadius + clamp(h×0.0018, 3000, 12000)`), not the surface radius —
   otherwise the label lands inland of its contour by the shell parallax.
2. One screen-space Newton snap (a 2×2 solve against the projected gradient)
   to kill the residual few-pixel offset between field sample and projection.
3. Tangent from the field gradient; project 0.25° along it for the screen
   angle; flip by π if upside-down so the text reads left-to-right.
4. Rect per label: `half_w = text_width/2 + 8`, `half_h = text_height/2 + 3`
   (clean padding each side, zoom.earth-like).
5. Convert to scene framebuffer pixels (`× ui_scale × render_scale`, **flip y**),
   pass `rects[]/rots[]` to the renderer.

Angle: march ~0.5° along the contour each way, Newton-project both points back onto
the rasterizer-faithful field, and use their chord.  The instantaneous gradient is
noisy on an 8-bit field and rotates labels across bends; the chord does not.  Reject
the anchor when the two halves fold (dot < 0.82, ~35° bend).

Labels repeat along a line: up to 3 crossings per contour, spaced ≥4°/6°, and up to
16 labels drawn on screen.  Font 14.5 px semibold, gap half-width = text/2 + 9,
half-height = text/2 + 4.

Budget: ≤16 labels × 2 projections per frame ≈ 0.02 ms measured; the anchor rebuild
(with marching) runs only on data/band/sector/step change.
No allocation beyond two small static vectors.

### 3.3 Shader break

```glsl
uniform int uIsobarLabelCount;          // 0..8
uniform vec4 uIsobarLabelRect[16];      // cx, cy, half-w, half-h (scene px, y up)
uniform vec2 uIsobarLabelRot[16];       // cos(angle), sin(angle) of the text run

// inside the uLayer == 2 branch, after `line` is computed:
if (uIsobarLabelCount > 0) {
    vec2 lp = gl_FragCoord.xy;
    for (int li = 0; li < 16; ++li) {
        if (li >= uIsobarLabelCount) break;
        vec2 dl = lp - uIsobarLabelRect[li].xy;
        float ru =  dl.x * uIsobarLabelRot[li].x - dl.y * uIsobarLabelRot[li].y;
        float rv = -dl.x * uIsobarLabelRot[li].y - dl.y * uIsobarLabelRot[li].x;
        if (abs(ru) < uIsobarLabelRect[li].z && abs(rv) < uIsobarLabelRect[li].w) {
            line = 0.0;
            break;
        }
    }
}
```

(The transform already accounts for the y flip: the rects arrive in
`gl_FragCoord` space and the rotation pair carries the UI-space angle.)

Because both the white stroke **and** its alpha contribution come from `line`,
zeroing it removes the line completely — the gap shows the live field, wind
streaks and basemap, which is what makes the digits read as part of the contour.

### 3.4 UI text

- Rotated text (`Ui::text_rotated`), centred on the anchor, white at ~0.98
  with a 1 px dark shadow — **no backing quad of any kind**.
- The same rects that break the line sized the text, so gap and glyphs can
  never disagree.
- Labels fade out while the camera is interacting and fade back after
  ~120 ms of stillness (P4). When they are hidden, `uIsobarLabelCount = 0`
  and the line closes again — no stale gaps.

### 3.5 Ordering (this is the part that makes it work at all)

The gap uniforms must reach the renderer **before** the pressure pass draws.
Compute/refresh the label rects right after `post_.begin()` (scene FBO exists,
sizes known) and before `earth_.render()`. The UI pass later draws the text at
the same cached screen positions.

## 4. Acceptance tests

1. **The break is real.** Render the same pressure view twice: once normal,
   once with the gap mask suppressed (`NIMBUS_NO_ISOBAR_GAPS=1`). In the
   padding band of every label (between the end of the digits and the gap
   edge) the suppressed render must contain white line pixels and the normal
   render must contain none.
2. **On the line.** Sample the field along the label's tangent outside the gap
   (`[hw+2, hw+10]` px): white line pixels must exist on both sides.
3. **Pinned.** Pan slowly within a band/sector: anchors stay at the same
   lat/lon (log them under `NIMBUS_PERF`); they re-pin only on band/sector/data
   change.
4. **Performance.** With `NIMBUS_PROFILE=1`, `pressure_labels_prep` must stay
   under ~0.3 ms per frame on desktop and the pressure render under 12 ms at
   1080p; the anchor rebuild must appear only when data/band/sector/step
   change, never per frame.
5. **No stickers.** No flat-coloured rectangle behind any label in the output
   (the gap region must match the surrounding field, including wind streaks
   and basemap detail).
