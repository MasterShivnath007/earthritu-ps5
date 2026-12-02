#!/usr/bin/env python3
"""Measure where each inline isobar label sits relative to the contour line.

Three images of the same camera are enough:

  A  labels drawn, gaps cut            (what ships)
  B  NIMBUS_NO_ISOBAR_GAPS=1           (line continuous, text still drawn)
  C  B plus NIMBUS_NO_ISOBAR_TEXT=1    (contours only - the reference)

For every label reported by NIMBUS_PERF the tool measures, in the reference:

  offset   distance from the label centre to the nearest contour pixel,
           perpendicular to the text run.  A label on the line is 0.
  tilt     angle between the label and the local contour direction.
  gap      contour pixels still visible inside the gap (A must be 0).

Exit status is 0 only when every label passes.
"""
import math
import re
import sys

import numpy as np
from PIL import Image

OFFSET_LIMIT = 2.5      # px, perpendicular placement error
TILT_LIMIT_DEG = 12.0   # label vs local line direction
BRIGHT = 620            # white contour on the pressure ramp


def load_labels(path):
    seen, out = set(), []
    for line in open(path):
        m = re.search(r"sx=([-\d.]+) sy=([-\d.]+) hw=([-\d.]+) hh=([-\d.]+) "
                      r"ang=(-?[\d.]+) val=([\d.]+)", line)
        if not m:
            continue
        key = (m.group(1), m.group(2), m.group(6))
        if key in seen:
            continue
        seen.add(key)
        out.append(dict(sx=float(m.group(1)), sy=float(m.group(2)), hw=float(m.group(3)),
                        hh=float(m.group(4)), ang=float(m.group(5)), val=float(m.group(6))))
    return out


def window(shape, cx, cy, r):
    x0, x1 = max(0, int(cx - r)), min(shape[1], int(cx + r + 1))
    y0, y1 = max(0, int(cy - r)), min(shape[0], int(cy + r + 1))
    return x0, x1, y0, y1


def box_mean(lum, radius=16):
    """Mean luminance around each pixel, via an integral image."""
    h, w = lum.shape
    integral = np.zeros((h + 1, w + 1), dtype=np.float64)
    integral[1:, 1:] = np.cumsum(np.cumsum(lum, axis=0), axis=1)
    ys = np.arange(h)
    xs = np.arange(w)
    y0 = np.clip(ys - radius, 0, h)
    y1 = np.clip(ys + radius + 1, 0, h)
    x0 = np.clip(xs - radius, 0, w)
    x1 = np.clip(xs + radius + 1, 0, w)
    total = (integral[y1[:, None], x1[None, :]] - integral[y0[:, None], x1[None, :]] -
             integral[y1[:, None], x0[None, :]] + integral[y0[:, None], x0[None, :]])
    area = (y1 - y0)[:, None] * (x1 - x0)[None, :]
    return total / np.maximum(1, area)


def thin_line_mask(lum):
    """Contour strokes: clearly brighter than the field around them and thin.

    An absolute brightness cut cannot work: the 1015-1025 hPa band of the ramp
    is nearly white, so a white line on it is only ~150 levels above the fill
    and the same line on a dark band is 350 above.  Contrast against the local
    mean is the scale-free measure.  Note that a bright basemap name (state
    names are drawn by the tiles) can still land in the mask: a small 'leak'
    flagged next to lettering is usually that, not the contour.
    """
    bright = (lum - box_mean(lum)) > 90
    h, w = bright.shape
    count = np.zeros_like(bright, dtype=np.int32)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            ys = slice(max(0, dy), h + min(0, dy))
            xs = slice(max(0, dx), w + min(0, dx))
            yd = slice(max(0, -dy), h + min(0, -dy))
            xd = slice(max(0, -dx), w + min(0, -dx))
            count[yd, xd] += bright[ys, xs]
    return bright & (count <= 6)


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    a_img = np.asarray(Image.open(sys.argv[1]).convert("RGB")).astype(np.int32).sum(axis=2)
    b_img = np.asarray(Image.open(sys.argv[2]).convert("RGB")).astype(np.int32).sum(axis=2)
    c_img = np.asarray(Image.open(sys.argv[3]).convert("RGB")).astype(np.int32).sum(axis=2)
    labels = load_labels(sys.argv[4])
    ref = thin_line_mask(c_img)
    gaps = thin_line_mask(a_img)
    live = thin_line_mask(b_img)

    rows, bad = [], 0
    for lab in labels:
        sx, sy, hw, hh, ang = lab["sx"], lab["sy"], lab["hw"], lab["hh"], lab["ang"]
        r = int(max(hw, hh) + 46)
        x0, x1, y0, y1 = window(ref.shape, sx, sy, r)
        yy, xx = np.mgrid[y0:y1, x0:x1]
        du = xx - sx
        dv = yy - sy
        ca, sa = math.cos(ang), math.sin(ang)
        u = du * ca + dv * sa
        v = -du * sa + dv * ca

        band = (np.abs(u) <= hw * 0.7) & (np.abs(v) <= 16)
        m = ref[y0:y1, x0:x1] & band
        if m.any():
            offset = float(np.min(np.abs(v[m])))
        else:
            offset = float("inf")

        # Tilt: fit a straight line to the contour pixels inside a narrow band
        # along the text.  A wide PCA window picks up rivers, lakes and the next
        # contour over; this only sees the line the label is sitting on.
        near = ref[y0:y1, x0:x1] & (np.abs(u) <= hw) & (np.abs(v) <= 5)
        if int(near.sum()) >= 6:
            uu, vv = u[near], v[near]
            if float(uu.max() - uu.min()) > 6.0:
                slope = float(np.polyfit(uu, vv, 1)[0])
                tilt = abs(math.degrees(math.atan(slope)))
            else:
                tilt = 0.0
        else:
            tilt = float("nan")

        inner = (np.abs(u) >= hw - 6) & (np.abs(u) <= hw - 2) & (np.abs(v) <= hh)
        leak = int((gaps[y0:y1, x0:x1] & inner).sum())
        line_present = bool((live[y0:y1, x0:x1] & band).any())

        ok = (offset <= OFFSET_LIMIT and not math.isnan(tilt) and tilt <= TILT_LIMIT_DEG
              and leak == 0 and line_present)
        bad += 0 if ok else 1
        rows.append((lab["val"], sx, sy, offset, tilt, leak, line_present, ok))

    print(f"{'hPa':>5} {'x':>7} {'y':>7} {'offset':>7} {'tilt':>6} {'leak':>5} line  verdict")
    for val, sx, sy, offset, tilt, leak, present, ok in rows:
        off = "  none" if offset == float("inf") else f"{offset:7.1f}"
        til = "   ---" if math.isnan(tilt) else f"{tilt:6.1f}"
        print(f"{val:5.0f} {sx:7.1f} {sy:7.1f} {off} {til} {leak:5d}  "
              f"{'yes' if present else 'NO ':>3}  {'ok' if ok else 'FAIL'}")
    print(f"\n{len(rows) - bad}/{len(rows)} labels placed on their line")
    return 0 if bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
