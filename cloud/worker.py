#!/usr/bin/env python3
"""EarthRitu cloud worker — turns NOAA GMGSI into one seamless cloud-amount frame.

Why GMGSI: it is NOAA's own merged mosaic of every geostationary satellite
(Meteosat 0/45E, GOES-16/18/19, Himawari-9) resampled onto a single 0.0722
degree lon/lat grid every hour.  The blending is done once, upstream, by the
people who own the spacecraft, so there are no satellite footprints to stitch
in the app and no seam to hide.

Pipeline (one frame):
    newest GMGSI LW file  ->  brightness temperature in kelvin
    local clear-sky estimate (block maximum, then bilinear upsample)
    alpha = smoothstep(4, 35, Tclear - BT) ** 0.8
    3x3 edge-preserving denoise
    reproject to the output equirect grid (bilinear)
    write cloud.png (8-bit, cloud amount) + manifest.json

Usage:
    python3 cloud/worker.py --once --size 4096 2048 --out cloud/out
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import re
import sys
import urllib.request

import numpy as np
import netCDF4
from PIL import Image

BUCKET = "https://noaa-gmgsi-pds.s3.amazonaws.com"
# The GMGSI NetCDF stores "0-255 Brightness Temperature": a byte count, not
# kelvin, despite the units attribute.  The counts span 186.5-307.5 K, which is
# exactly the physical range of the scene (coldest cloud top to warmest
# surface), so 0.5 K per count with a 180 K floor is the product's scale.
BT_SCALE = 0.5
BT_OFFSET = 180.0
PREFIX = "GMGSI_LW"
LICENCE = ("NOAA GMGSI (Global Mosaic of Geostationary Satellite Imagery), "
           "US Government work, public domain. Source: noaa-gmgsi-pds on AWS Open Data.")


# --------------------------------------------------------------------------- s3
def _get(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "EarthRitu-cloud-worker"})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def list_latest() -> tuple[str, str]:
    """Newest GMGSI LW object: returns (url, timestamp string)."""
    today = dt.datetime.utcnow()
    for back in range(0, 3):
        day = today - dt.timedelta(days=back)
        p = f"{PREFIX}/{day:%Y/%m/%d}/"
        try:
            xml = _get(f"{BUCKET}/?list-type=2&prefix={p}").decode()
        except Exception:
            continue
        keys = re.findall(r"<Key>([^<]+)</Key>", xml)
        files = sorted(k for k in keys if k.endswith(".nc"))
        if files:
            key = files[-1]
            return f"{BUCKET}/{key}", key
    raise SystemExit("no GMGSI LW file found in the last three days")


# ----------------------------------------------------------------------- netcdf
def read_bt(path: str) -> tuple[np.ndarray, np.ndarray, np.ndarray, str]:
    ds = netCDF4.Dataset(path)
    bt = np.asarray(ds.variables["data"][0], dtype=np.float32)
    lat = np.asarray(ds.variables["lat"][:, 0], dtype=np.float64)
    lon = np.asarray(ds.variables["lon"][0, :], dtype=np.float64)
    fill = float(ds.variables["data"]._FillValue)
    bt[bt == fill] = np.nan
    bt = BT_OFFSET + bt * BT_SCALE
    stamp = getattr(ds, "time_coverage_start", "")
    ds.close()
    order = np.argsort(lon)          # the source grid starts at 180 and wraps
    return bt[:, order], lat, lon[order], stamp


def lat_is_descending(lat: np.ndarray) -> bool:
    return lat[0] > lat[-1]


# ------------------------------------------------------------------- clouds
def clear_sky_estimate(bt: np.ndarray, block: int = 16) -> np.ndarray:
    """Warmest brightness temperature within ~1 degree blocks, bilinearly
    upsampled.  Over a block of that size the warmest pixel is almost always
    the ground, so this is the local clear-sky temperature the cloud test
    needs - it is measured from the same scan, not assumed."""
    h, w = bt.shape
    bh, bw = h // block, w // block
    core = bt[:bh * block, :bw * block].reshape(bh, block, bw, block)
    with np.errstate(invalid="ignore"):
        bmax = np.nanmax(np.where(np.isfinite(core), core, -np.inf), axis=(1, 3))
    bmax[~np.isfinite(bmax)] = np.nan
    # bilinear upsample of the block maxima back over the full grid
    ys = (np.arange(h) + 0.5) / block - 0.5
    xs = (np.arange(w) + 0.5) / block - 0.5
    y0 = np.clip(np.floor(ys).astype(int), 0, bh - 1)
    x0 = np.clip(np.floor(xs).astype(int), 0, bw - 1)
    y1 = np.clip(y0 + 1, 0, bh - 1)
    x1 = np.clip(x0 + 1, 0, bw - 1)
    ty = np.clip(ys - y0, 0, 1)[:, None]
    tx = np.clip(xs - x0, 0, 1)[None, :]
    top = bmax[np.ix_(y0, x0)] * (1 - tx) + bmax[np.ix_(y0, x1)] * tx
    bot = bmax[np.ix_(y1, x0)] * (1 - tx) + bmax[np.ix_(y1, x1)] * tx
    return top * (1 - ty) + bot * ty


def cloud_amount(bt: np.ndarray) -> np.ndarray:
    tclear = clear_sky_estimate(bt)
    with np.errstate(invalid="ignore"):
        diff = np.clip(tclear - bt, 0.0, 200.0)
    a = np.clip((diff - 4.0) / 31.0, 0.0, 1.0) ** 0.8
    return np.nan_to_num(a, nan=0.0).astype(np.float32)


def soften(a: np.ndarray, factor: int = 4, keep: float = 0.30) -> np.ndarray:
    """Two scales in one channel: a smooth base (block mean, bilinear back up)
    carries the shape, a fraction of the original keeps the texture.  At world
    view the base dominates and the field reads as cloud masses instead of
    speckle; up close the kept detail still shows."""
    h, w = a.shape
    bh, bw = h // factor, w // factor
    base = a[:bh * factor, :bw * factor].reshape(bh, factor, bw, factor).mean(axis=(1, 3))
    ys = (np.arange(h) + 0.5) / factor - 0.5
    xs = (np.arange(w) + 0.5) / factor - 0.5
    y0 = np.clip(np.floor(ys).astype(int), 0, bh - 1)
    x0 = np.clip(np.floor(xs).astype(int), 0, bw - 1)
    y1 = np.clip(y0 + 1, 0, bh - 1)
    x1 = np.clip(x0 + 1, 0, bw - 1)
    ty = np.clip(ys - y0, 0, 1)[:, None]
    tx = np.clip(xs - x0, 0, 1)[None, :]
    up = (base[np.ix_(y0, x0)] * (1 - tx) + base[np.ix_(y0, x1)] * tx) * (1 - ty) + \
         (base[np.ix_(y1, x0)] * (1 - tx) + base[np.ix_(y1, x1)] * tx) * ty
    return (up * (1.0 - keep) + a * keep).astype(np.float32)


def denoise(a: np.ndarray) -> np.ndarray:
    """Edge-preserving 3x3: average only those neighbours within 0.08 of the
    centre, so scan-line steps go and cloud edges stay."""
    p = np.pad(a, 1, mode="edge")
    acc = np.zeros_like(a)
    n = np.zeros_like(a)
    for dy in (0, 1, 2):
        for dx in (0, 1, 2):
            v = p[dy:dy + a.shape[0], dx:dx + a.shape[1]]
            keep = np.abs(v - a) < 0.08
            acc += np.where(keep, v, 0.0)
            n += keep
    return (acc / np.maximum(n, 1)).astype(np.float32)


# ------------------------------------------------------------------- resample
def to_equirect(a: np.ndarray, lat: np.ndarray, lon: np.ndarray,
                width: int, height: int) -> tuple[np.ndarray, np.ndarray]:
    """Bilinear resample of the source grid onto the output equirect grid.
    Rows outside the source coverage are clamped (marked in the coverage map)."""
    out_lat = 90.0 - (np.arange(height) + 0.5) * (180.0 / height)
    out_lon = (np.arange(width) + 0.5) * (360.0 / width)

    lat_asc = lat if lat[-1] > lat[0] else lat[::-1]
    if lat[-1] < lat[0]:
        a = a[::-1]

    fy = (out_lat - lat_asc[0]) / (lat_asc[-1] - lat_asc[0]) * (len(lat_asc) - 1)
    fx = ((out_lon + 180.0) % 360.0) / 360.0 * len(lon)   # source lon is -180..180
    fy = np.clip(fy, 0, len(lat_asc) - 1)
    fx = np.mod(fx, len(lon))

    y0 = np.floor(fy).astype(int)
    x0 = np.floor(fx).astype(int)
    y1 = np.clip(y0 + 1, 0, len(lat_asc) - 1)
    x1 = (x0 + 1) % len(lon)
    ty = (fy - y0)[:, None]
    tx = (fx - x0)[None, :]

    top = a[np.ix_(y0, x0)] * (1 - tx) + a[np.ix_(y0, x1)] * tx
    bot = a[np.ix_(y1, x0)] * (1 - tx) + a[np.ix_(y1, x1)] * tx
    out = top * (1 - ty) + bot * ty

    covered = np.zeros((height, width), dtype=np.float32)
    covered[(out_lat <= lat_asc[-1]) & (out_lat >= lat_asc[0]), :] = 1.0
    return out.astype(np.float32), covered


# ----------------------------------------------------------------------- main
def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--once", action="store_true")
    ap.add_argument("--size", nargs=2, type=int, default=(4096, 2048))
    ap.add_argument("--out", default="cloud/out")
    ap.add_argument("--keep", default="cloud/cache")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    os.makedirs(args.keep, exist_ok=True)

    url, key = list_latest()
    stamp = re.search(r"_s(\d{14})", key).group(1)
    local = os.path.join(args.keep, f"gmgsi_{stamp}.nc")
    if not os.path.exists(local):
        sys.stderr.write(f"fetch {url}\n")
        part = local + ".part"
        with open(part, "wb") as fh:
            fh.write(_get(url))
        os.replace(part, local)
    # Prune only this worker's files: the rain worker shares the cache.
    for old in sorted(f for f in os.listdir(args.keep)
                      if f.startswith("gmgsi_"))[:-3]:
        os.remove(os.path.join(args.keep, old))

    bt, lat, lon, coverage_start = read_bt(local)
    amount = soften(denoise(cloud_amount(bt)))
    width, height = args.size
    img, covered = to_equirect(amount, lat, lon, width, height)

    # Poles: no geostationary view reaches them, so the last covered row is
    # stretched to the pole after a wide horizontal blur - it keeps real data
    # and a smooth field instead of the vertical banding a raw row stretch
    # leaves behind.  (ECMWF fill replaces this in phase 3.)
    valid_rows = np.where(covered[:, 0] > 0.5)[0]
    lo, hi = int(valid_rows.min()), int(valid_rows.max())

    def smooth_row(row: np.ndarray, width: int = 1025) -> np.ndarray:
        pad = width // 2
        p = np.pad(row, pad, mode="wrap")
        k = np.ones(width, dtype=np.float32) / width
        return np.convolve(p, k, mode="valid").astype(np.float32)

    north = smooth_row(img[lo, :])
    south = smooth_row(img[hi, :])
    for y in range(lo):
        t = (lo - y) / max(lo, 1)
        img[y, :] = north * (1.0 - 0.35 * t)
    for y in range(hi + 1, height):
        t = (y - hi) / max(height - hi - 1, 1)
        img[y, :] = south * (1.0 - 0.35 * t)
    covered[:lo, :] = 0.5
    covered[hi + 1:, :] = 0.5

    png = os.path.join(args.out, "cloud.png")
    Image.fromarray((img * 255.0 + 0.5).astype(np.uint8), mode="L").save(
        png, optimize=True)
    digest = hashlib.sha256(open(png, "rb").read()).hexdigest()

    manifest = {
        "frame_time": coverage_start,
        "generated_utc": dt.datetime.utcnow().isoformat(timespec="seconds") + "Z",
        "source": "NOAA GMGSI LW",
        "source_url": url,
        "licence": LICENCE,
        "size": [width, height],
        "grid": "equirectangular lon/lat, rows north to south",
        "channel": "cloud amount 0-255",
        "sha256": digest,
        "coverage": {
            "source_fraction": float((covered > 0.9).mean()),
            "poles_filled": "clamped from the last covered row",
        },
        "stats": {
            "mean_alpha": float(img.mean()),
            "overcast_fraction": float((img > 0.8).mean()),
            "clear_fraction": float((img < 0.05).mean()),
        },
    }
    with open(os.path.join(args.out, "manifest.json"), "w") as fh:
        json.dump(manifest, fh, indent=2)
    sys.stderr.write(json.dumps(manifest["stats"]) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
