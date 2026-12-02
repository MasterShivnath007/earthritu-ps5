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
(`weather.frag`, `uLayer == 2`) from the pressure field value — since Beta16 the
0.25 degree GFS MSLP field, uploaded as a 16-bit single-channel texture:

```glsl
float step_hpa = max(uContourStep, 0.5);
float d = abs(fract((value - lo) / step_hpa + 0.5) - 0.5) * step_hpa;
// distance to the line in SCREEN PIXELS: d is hPa, |grad screen value| is
// hPa/px, so the ratio is px.  Fixed width everywhere, no 8-bit boldness.
vec2 gv = vec2(dFdx(value), dFdy(value));
float dpx = (length(gv) > 1e-5) ? d / length(gv) : 99.0;
float line = 1.0 - smoothstep(0.85, 2.15, dpx);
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
  **same field the shader draws**: the 1440×720 0.25 degree GFS MSLP field in
  hPa (the `uPressureLayer` pass samples its 16-bit texture with Catmull-Rom).
  Keep a CPU copy of those **floats** in the data hub (`gfs_pressure_values()`)
  and sample it with the identical Catmull-Rom taps, so "snapped to the field"
  means "on the drawn line", not "on a different copy of the data".
- CPU crossings are found on that same field, 1 degree apart, inside the ground
  footprint of the screen, then a Newton snap solves `v(lat,lon) = m` against
  the **rasterizer-faithful** sampler (mesh UV interpolation + Catmull-Rom), and
  the anchor is accepted only if it is within 1.2 **screen pixels** of the line:
  a value tolerance in hPa is meaningless across zooms (0.4 hPa is 300 px at
  city zoom and 4 px from orbit).
- Reject anchors on short closed loops and corners: march ±(label width) along
  the contour, snap both points, and reject when the two halves fold by more
  than ~26 degrees, when either marched point slid back toward the anchor
  (Newton collapsing an elbow), or when the direction 40 % further out folds by
  more than ~30 degrees. **Tangent direction is perpendicular to the gradient**:
  moving along the contour, `(dlat, dlon) = (−∂v/∂lon, +∂v/∂lat)`. Getting this
  transposed points across the isobar and rejects every anchor.
- Reject anchors whose **gap rect** would clip another contour: sample a 3x4
  grid over the footprint and require the field to stay within 0.55 x interval
  of `m` everywhere except the centre line, plus a clean above/below crossing
  20 px either side of the line.
- Reject anchors where the surface is more than ~70 degrees off nadir (the
  contour is compressed three or four to one) or under a city/region/water
  plaque (`place_boxes_`, published by the city label pass).
- Label values are `pressure_min + n × step` where `step` is the exact
  band-locked `uContourStep` the shader is drawing with — never a separate
  spacing rule, or the label lands between two drawn contours.
- **Rebuild triggers only**: new grid data, 0.25 degree field arrival
  (generation counter), interval change, 7° band crossing, 10° sector crossing,
  or a ~40 % zoom change. Nothing else. While the camera moves inside those
  cells the anchors are pinned to the ground.

### 3.2 Per-frame work (bounded, cheap)

Per frame, before the pressure pass draws:

1. Project the cached anchor and its two marched contour points at the
   **weather shell radius** (`kEarthRadius + clamp(h×0.0018, 3000, 12000)`), not
   the surface radius — otherwise the label lands inland of its contour by the
   shell parallax.
2. The label sits **on the anchor** (the snapped contour point), so it is on the
   line by construction; the chord between the two marched points gives its
   angle. No snapping or field sampling happens per frame.
3. Reject anchors within 64 px of the sides / the top HUD strip / the bottom
   scale, anchors rotated beyond 70 degrees (unreadable on a TV), anchors whose
   box would touch a place plaque, and anchors within 95 x 48 px of one already
   placed.
4. Rect per label: `half_w = text_width/2 + 9`, `half_h = text_height/2 + 4`
   (clean padding each side, zoom.earth-like).
5. Convert to scene framebuffer pixels (`× ui_scale × render_scale`, **flip y**),
   pass `rects[]/rots[]` to the renderer.

Labels repeat along a line: up to 24 crossings per contour (farthest-point
thinned for even spread), spaced 0.75°/1.2° along the same line on the ground,
and up to **48** labels drawn on screen. Font 14.5 px semibold, gap half-width =
text/2 + 9, half-height = text/2 + 4.

Budget: measured 0.087 ms per frame on average, p99 0.11 ms, worst 2.4 ms on the
frame that rebuilds the anchor set (that frame runs the field scans, the Newton
snaps and the clearance tests).

### 3.3 Shader break

```glsl
uniform int uIsobarLabelCount;          // 0..48
uniform vec4 uIsobarLabelRect[48];      // cx, cy, half-w, half-h (scene px, y up)
uniform vec2 uIsobarLabelRot[48];       // cos(angle), sin(angle) of the text run

// inside the uLayer == 2 branch, after `line` is computed:
if (uIsobarLabelCount > 0) {
    vec2 lp = gl_FragCoord.xy;
    for (int li = 0; li < 48; ++li) {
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
   once with the gap mask suppressed (`NIMBUS_NO_ISOBAR_GAPS=1`) and the text
   hidden (`NIMBUS_NO_ISOBAR_TEXT=1`, a contour-only reference). In the padding
   band of every label (between the end of the digits and the gap edge) the
   reference must contain line pixels and the normal render must contain none.
   `tools/verify_isobar_labels.py` does exactly this and prints offset / tilt /
   leak for every label; `tools/check_view.sh LAT LON ALT TAG` renders the pair
   and runs it. Note: a bright basemap place name can land in the "line" mask,
   so a 1-8 px leak next to lettering is usually the map, not the contour.
2. **On the line and along it.** Perpendicular offset from the label centre to
   the nearest line pixel must be <= 2.5 px, and the contour's slope across the
   text must be within 12 degrees of the label's angle.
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
