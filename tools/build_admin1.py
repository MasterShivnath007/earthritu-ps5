"""Build the state/province layer from Natural Earth admin-1 (public domain).

Writes assets/admin1.bin (NIML: lon, lat, cumulative degrees) and
assets/admin1.tsv (name, country, label lat/lon, area).

  python3 tools/build_admin1.py /path/to/ne_10m_admin_1_states_provinces.shp
"""
import struct
import sys

import shapefile
from shapely.geometry import shape, LineString


def rings(geom):
    geoms = list(geom.geoms) if geom.geom_type == "MultiPolygon" else [geom]
    for g in geoms:
        yield list(g.exterior.coords)
        for hole in g.interiors:
            yield list(hole.coords)


def main(path):
    reader = shapefile.Reader(path)
    polylines = []
    rows = []
    for rec, shp in zip(reader.records(), reader.shapes()):
        geom = shape(shp.__geo_interface__)
        if geom.is_empty:
            continue
        name = (rec["name"] or rec["name_en"] or "").strip()
        admin = (rec["admin"] or "").strip()
        if name and admin:
            point = geom.representative_point()
            rows.append((name, admin, point.y, point.x, geom.area))
        for ring in rings(geom):
            line = LineString(ring).simplify(0.02, preserve_topology=False)
            pts = list(line.coords)
            if len(pts) < 2:
                continue
            out = []
            total = 0.0
            prev = None
            for lon, lat in pts:
                if prev is not None:
                    total += ((lon - prev[0]) ** 2 + (lat - prev[1]) ** 2) ** 0.5
                out.append((lon, lat, total))
                prev = (lon, lat)
            polylines.append(out)

    with open("assets/admin1.bin", "wb") as f:
        f.write(b"NIML")
        f.write(struct.pack("<I", 2))
        f.write(struct.pack("<I", len(polylines)))
        for line in polylines:
            f.write(struct.pack("<I", len(line)))
            for lon, lat, dist in line:
                f.write(struct.pack("<fff", lon, lat, dist))
    print("admin1.bin", len(polylines), "polylines,",
          sum(len(p) for p in polylines), "points")

    rows.sort(key=lambda r: -r[4])
    with open("assets/admin1.tsv", "w") as f:
        f.write("name\tcountry\tlat\tlon\tarea\n")
        for name, admin, lat, lon, area in rows:
            f.write(f"{name}\t{admin}\t{lat:.4f}\t{lon:.4f}\t{area:.3f}\n")
    print("admin1.tsv", len(rows), "rows")


if __name__ == "__main__":
    main(sys.argv[1])
