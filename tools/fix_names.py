#!/usr/bin/env python3
"""Normalise every place name the map draws.

Natural Earth is the source, and it is mostly clean, but it ships some names in
full caps (INDIAN OCEAN), a few with double spaces, and a handful of casing
oddities (eSwatini, F.A.T.A.).  This rewrites the name columns of the shipped
tables in place, so the map, the search and the labels all read the same.

    python3 tools/fix_names.py [--dry-run]
"""
from __future__ import annotations

import csv
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TABLES = {
    "cities.tsv": 0,
    "countries.tsv": 0,
    "admin1.tsv": 0,
    "admin1_capitals.tsv": 0,
    "capitals.tsv": 0,
    "waternames.tsv": 0,
}
# Explicit fixes where the source is simply wrong or inconsistent.
EXACT = {
    "eSwatini": "Eswatini",
    "F.A.T.A.": "FATA",
    "UNDOF": "Undof",
    "Heard I. and McDonald Is.": "Heard and McDonald Islands",
    "Heard Island and McDonald Islands": "Heard Island and McDonald Islands",
    "KwaZulu-Natal": "KwaZulu-Natal",
    "HaDarom": "HaDarom",
    "HaZafon": "HaZafon",
    "HaMerkaz": "HaMerkaz",
    "Bahr el  Zeraf": "Bahr el Zeraf",
    "Lago de  Erepecu": "Lago de Erepecu",
    "ELLESMERE  ISLAND": "Ellesmere Island",
}
# Official modern names for places Natural Earth still lists under an older
# spelling.  These are the ones that actually appear in the shipped tables.
RENAMES = {
    "Jullundur": "Jalandhar",
    "Simla": "Shimla",
    "Nasik": "Nashik",
    "Dacca": "Dhaka",
    "Rangoon": "Yangon",
    "Saigon": "Ho Chi Minh City",
    "Pondicherry": "Puducherry",
    "Tuticorin": "Thoothukudi",
    "Trincomalee": "Trincomalee",
}
KEEP_UPPER = {"II", "III", "IV", "USA", "UK", "UAE", "FATA", "UNDOF", "PCL", "NPC"}


def fix(name: str) -> str:
    name = " ".join(name.split())          # collapse runs of spaces, trim
    if name in EXACT:
        return EXACT[name]
    if name in RENAMES:
        return RENAMES[name]
    words = []
    for word in name.split(" "):
        letters = [c for c in word if c.isalpha()]
        if letters and all(c.isupper() for c in letters) and len(letters) > 3:
            if word.upper() in KEEP_UPPER:
                words.append(word)
                continue
            # Title case, preserving Mc/Mac/O' and hyphenated parts.
            parts = []
            for part in word.split("-"):
                if part.upper() in KEEP_UPPER:
                    parts.append(part)
                elif part[:2] in ("Mc", "O'") and len(part) > 2:
                    parts.append(part[:2] + part[2:].capitalize())
                else:
                    parts.append(part.capitalize())
            words.append("-".join(parts))
        else:
            words.append(word)
    return " ".join(words)


def main() -> int:
    dry = "--dry-run" in sys.argv
    total = 0
    for name in TABLES:
        path = ROOT / "assets" / name
        if not path.exists():
            continue
        rows = list(csv.reader(path.open(encoding="utf-8"), delimiter="\t"))
        changed = 0
        for row in rows:
            if not row or row[0].startswith("#"):
                continue
            new = fix(row[0])
            if new != row[0]:
                row[0] = new
                changed += 1
        if changed and not dry:
            with path.open("w", encoding="utf-8", newline="") as fh:
                csv.writer(fh, delimiter="\t", lineterminator="\n").writerows(rows)
        print(f"{name}: {changed} names corrected")
        total += changed
    print(f"total {total}{' (dry run)' if dry else ''}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
