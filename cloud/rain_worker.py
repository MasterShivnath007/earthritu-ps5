#!/usr/bin/env python3
"""EarthRitu rain worker — NOAA Enterprise Rain Rate into one rate frame.

The PS5 never colours a rain image: it receives a *rate* field, interpolates the
rate and only then looks the colour up in the legend table.  That is what keeps
the map and the legend on the same scale, and what makes observed rain look
like the model field instead of NASA's own palette.

Source: NOAA/NESDIS Enterprise Rain Rate (RRQPE, global blend of GOES-19/18,
Himawari-9 and Meteosat), 0.02 deg, every 10 minutes, mm/h, public domain.

Encoding: 8-bit log.  rate = exp(v / 255 * ln(51)) - 1, v in 0..255.  Documented
here and decoded with the same constants in the shader (uRainLogK).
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

BUCKET = "https://noaa-enterprise-rainrate-pds.s3.amazonaws.com"
PREFIX = "BLEND/RainRate-Blend-INST"
LICENCE = ("NOAA/NESDIS Enterprise Rain Rate (RRQPE), US Government work, public "
           "domain. Source: noaa-enterprise-rainrate-pds on AWS Open Data.")
RATE_MAX = 50.0
LOG_K = float(np.log1p(RATE_MAX))


def get(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "EarthRitu-rain-worker"})
    with urllib.request.urlopen(req, timeout=180) as r:
        return r.read()


def list_latest() -> tuple[str, str]:
    now = dt.datetime.utcnow()
    for back in range(0, 2):
        day = now - dt.timedelta(days=back)
        for hour in range(now.hour, -1, -1):
            p = f"{PREFIX}/{day:%Y/%m/%d}/{hour:02d}/"
            try:
                xml = get(f"{BUCKET}/?list-type=2&prefix={p}").decode()
            except Exception:
                continue
            keys = sorted(k for k in re.findall(r"<Key>([^<]+)</Key>", xml)
                          if k.endswith(".nc"))
            if keys:
                return f"{BUCKET}/{keys[-1]}", keys[-1]
    raise SystemExit("no Enterprise Rain Rate file found")


def read_rate(path: str) -> tuple[np.ndarray, np.ndarray, np.ndarray, str]:
    ds = netCDF4.Dataset(path)
    scaled = ds.variables["RRQPE"]
    raw = np.asarray(scaled[:], dtype=np.float32)
    fill = float(scaled._FillValue)
    scale = float(getattr(scaled, "scale_factor", 1.0))
    offset = float(getattr(scaled, "add_offset", 0.0))
    rate = np.where(raw == fill, np.nan, raw * scale + offset)
    dqf = np.asarray(ds.variables["DQF"][:], dtype=np.int8)
    rate[dqf < 0] = np.nan
    lat = np.linspace(70.0, -60.0, rate.shape[0], dtype=np.float64)
    lon = np.linspace(-180.0, 180.0 - 360.0 / rate.shape[1], rate.shape[1], dtype=np.float64)
    stamp = getattr(ds, "time_coverage_start", "")
    platforms = getattr(ds, "platform", "")
    ds.close()
    return rate, lat, lon, json.dumps({"start": stamp, "platforms": platforms})


def to_equirect(a: np.ndarray, lat: np.ndarray, lon: np.ndarray, width: int,
                height: int) -> tuple[np.ndarray, np.ndarray]:
    out_lat = 90.0 - (np.arange(height) + 0.5) * (180.0 / height)
    out_lon = (np.arange(width) + 0.5) * (360.0 / width)

    # Heavy cores are a few kilometres wide; a plain bilinear downsample to the
    # output grid averages them into the drizzle around them and the map ends up
    # one colour.  Reduce with a block maximum first so a 50 mm/h cell survives
    # as a 50 mm/h pixel, then interpolate smoothly.
    by = max(1, int(round(len(lat) / (height * 1.4))))
    bx = max(1, int(round(len(lon) / (width * 1.4))))
    rows, cols = a.shape[0] // by, a.shape[1] // bx
    if rows > 8 and cols > 8:
        a = np.nan_to_num(a, nan=0.0)[:rows * by, :cols * bx]
        a = a.reshape(rows, by, cols, bx).max(axis=(1, 3))
        lat = np.linspace(lat[0], lat[-1], rows)
        lon = np.linspace(lon[0], lon[-1], cols)

    fy = (out_lat - lat[0]) / (lat[-1] - lat[0]) * (len(lat) - 1)
    fy = np.clip(fy, 0, len(lat) - 1)
    fx = ((out_lon + 180.0) % 360.0) / 360.0 * len(lon)
    fx = np.mod(fx, len(lon))

    y0 = np.floor(fy).astype(int)
    x0 = np.floor(fx).astype(int)
    y1 = np.clip(y0 + 1, 0, len(lat) - 1)
    x1 = (x0 + 1) % len(lon)
    ty = (fy - y0)[:, None]
    tx = (fx - x0)[None, :]
    top = a[np.ix_(y0, x0)] * (1 - tx) + a[np.ix_(y0, x1)] * tx
    bot = a[np.ix_(y1, x0)] * (1 - tx) + a[np.ix_(y1, x1)] * tx
    out = top * (1 - ty) + bot * ty
    covered = np.zeros((height, width), dtype=np.float32)
    covered[(out_lat <= lat[0]) & (out_lat >= lat[-1]), :] = 1.0
    return out.astype(np.float32), covered


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--size", nargs=2, type=int, default=(4096, 2048))
    ap.add_argument("--out", default="cloud/out")
    ap.add_argument("--keep", default="cloud/cache")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    os.makedirs(args.keep, exist_ok=True)

    url, key = list_latest()
    stamp = re.search(r"_s(\d{14})", key).group(1)
    local = os.path.join(args.keep, f"rain_{stamp}.nc")
    if not os.path.exists(local):
        sys.stderr.write(f"fetch {key}\n")
        part = local + ".part"
        try:
            with open(part, "wb") as fh:
                fh.write(get(url))
            os.replace(part, local)
        except Exception as exc:          # a missing hour must not kill the loop
            sys.stderr.write(f"rain fetch failed: {exc}\n")
            if os.path.exists(part):
                os.remove(part)
            return 1
    # Prune only this worker's files: the cloud worker shares the cache.
    for old in sorted(f for f in os.listdir(args.keep)
                      if f.startswith("rain_"))[:-3]:
        os.remove(os.path.join(args.keep, old))

    rate, lat, lon, meta = read_rate(local)
    width, height = args.size
    field, covered = to_equirect(rate, lat, lon, width, height)
    valid = covered > 0.5

    v = np.log1p(np.clip(field, 0.0, RATE_MAX)) / LOG_K
    encoded = np.where(valid, np.clip(v, 0.0, 1.0) * 255.0, 0.0).astype(np.uint8)
    png = os.path.join(args.out, "rain.png")
    Image.fromarray(encoded, mode="L").save(png, optimize=True)

    wet = field[valid] > 0.1
    manifest = {
        "frame_time": json.loads(meta)["start"],
        "generated_utc": dt.datetime.utcnow().isoformat(timespec="seconds") + "Z",
        "source": "NOAA Enterprise Rain Rate (RRQPE blend)",
        "platforms": json.loads(meta)["platforms"],
        "licence": LICENCE,
        "size": [width, height],
        "channel": "log-encoded rain rate, rate = exp(v/255*ln(51)) - 1 mm/h",
        "sha256": hashlib.sha256(open(png, "rb").read()).hexdigest(),
        "coverage": {
            "band": "70N..60S from the source; poles filled as dry",
            "valid_fraction": round(float(valid.mean()), 4),
            "wet_fraction": round(float(wet.mean()), 5) if wet.size else 0.0,
            "max_mm_h": round(float(np.nanmax(field)), 2) if valid.any() else 0.0,
        },
    }
    with open(os.path.join(args.out, "rain_manifest.json"), "w") as fh:
        json.dump(manifest, fh, indent=2)
    sys.stderr.write(json.dumps(manifest["coverage"]) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
