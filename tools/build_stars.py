"""Build the real sky: bright stars and constellation figures.

Sources (both public domain / open):
  HYG database v3    https://github.com/astronexus/HYG-Database
  Stellarium modern skyculture  https://github.com/Stellarium/stellarium

Writes assets/stars.bin (ra, dec, mag, bv) and assets/constellations.bin
(polylines of ra, dec in degrees).
"""
import csv
import gzip
import json
import math
import struct
import sys


def main(hyg_path, constellations_path):
    by_hip = {}
    stars = []
    with gzip.open(hyg_path, "rt", newline="") as f:
        for row in csv.DictReader(f):
            try:
                mag = float(row["mag"])
            except (TypeError, ValueError):
                continue
            if mag > 6.6:
                continue
            try:
                ra = float(row["ra"]) * 15.0
                dec = float(row["dec"])
            except (TypeError, ValueError):
                continue
            bv = 0.6
            try:
                if row.get("ci"):
                    bv = max(-0.4, min(2.5, float(row["ci"])))
            except ValueError:
                pass
            stars.append((ra, dec, mag, bv))
            hip = (row.get("hip") or "").strip()
            if hip:
                by_hip[int(hip)] = (ra, dec)

    stars.sort(key=lambda s: s[2])
    with open("assets/stars.bin", "wb") as f:
        f.write(struct.pack("<I", len(stars)))
        for ra, dec, mag, bv in stars:
            f.write(struct.pack("<ffff", ra, dec, mag, bv))
    print("stars", len(stars))

    data = json.load(open(constellations_path))
    lines = []
    for con in data.get("constellations", []):
        for chain in con.get("lines", []):
            run = []
            for hip in chain:
                point = by_hip.get(int(hip))
                if point:
                    run.append(point)
                else:
                    if len(run) > 1:
                        lines.append(run)
                    run = []
            if len(run) > 1:
                lines.append(run)
    with open("assets/constellations.bin", "wb") as f:
        f.write(b"NIML")
        f.write(struct.pack("<I", 1))
        f.write(struct.pack("<I", len(lines)))
        for line in lines:
            f.write(struct.pack("<I", len(line)))
            for ra, dec in line:
                f.write(struct.pack("<ff", ra, dec))
    print("constellation polylines", len(lines),
          "segments", sum(len(l) - 1 for l in lines))


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
