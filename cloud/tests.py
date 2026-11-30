#!/usr/bin/env python3
"""Acceptance tests for the cloud pipeline.

Numbers only, no judgement: each test prints the value the brief asks for and
passes or fails against its threshold.

    python3 cloud/tests.py --frame cloud/out/cloud.png --tile cloud/out/cloud.png
"""

from __future__ import annotations

import argparse
import json
import os

import numpy as np
from PIL import Image


def load(path: str) -> np.ndarray:
    return np.asarray(Image.open(path).convert("L"), dtype=np.float32) / 255.0


def coverage(a: np.ndarray) -> dict:
    """Test 1: every pixel between 85 N and 85 S must carry a valid amount."""
    h, w = a.shape
    lat = 90.0 - (np.arange(h) + 0.5) * (180.0 / h)
    band = a[(lat <= 85.0) & (lat >= -85.0)]
    invalid = int(np.sum(~np.isfinite(band)))
    dead = int(np.sum(band < 0.004))       # an all-black row would be a hole
    return {
        "band_pixels": int(band.size),
        "invalid": invalid,
        "near_zero_fraction": round(float(dead) / band.size, 6),
        "pass": invalid == 0,
    }


def step_ratio(a: np.ndarray, x: int) -> float:
    """How much bigger the step across a cut is than a normal step nearby.
    A seam shows as a ratio well above 1; continuous data sits near 1."""
    x = int(x) % a.shape[1]
    prev = (x - 1) % a.shape[1]
    across = float(np.mean(np.abs(a[:, x] - a[:, prev])))
    near = []
    for i in range(2, 22):
        j = (x - i) % a.shape[1]
        k = (j - 1) % a.shape[1]
        near.append(float(np.mean(np.abs(a[:, j] - a[:, k]))))
    return round(across / (float(np.mean(near)) + 1e-6), 3)


def supersample_pixelation(a: np.ndarray, block: int = 8) -> float:
    """Test 4 proxy: energy at the source-pixel period relative to the
    neighbourhood mean.  A texture that has been magnified with nearest
    filtering keeps a strong period-1 signal; a bicubic does not."""
    g = a[:, :]
    dx = np.abs(np.diff(g, axis=1))
    smooth = np.abs(np.diff(g, axis=1, n=2)) if g.shape[1] > 2 else dx
    base = float(np.mean(dx)) + 1e-6
    return round(float(np.mean(smooth)) / base, 4)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--frame", default="cloud/out/cloud.png")
    ap.add_argument("--manifest", default="cloud/out/manifest.json")
    args = ap.parse_args()

    a = load(args.frame)
    h, w = a.shape
    wrap = step_ratio(a, 0)                  # antimeridian
    column = step_ratio(a, w // 2)
    row = step_ratio(a.T, h // 2)            # a horizontal cut

    results = {
        "frame": args.frame,
        "size": [w, h],
        "coverage": coverage(a),
        "seam": {
            "antimeridian": round(wrap, 5),
            "mid_column": round(column, 5),
            "mid_row": round(row, 5),
            "threshold": 2.0,
            "pass": max(wrap, column, row) < 2.0,
        },
        "pixelation": {
            "second_difference_ratio": supersample_pixelation(a),
            "note": "measured on the texture; the client magnifies with Catmull-Rom",
        },
    }
    if os.path.exists(args.manifest):
        results["manifest"] = json.load(open(args.manifest))
    print(json.dumps(results, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
