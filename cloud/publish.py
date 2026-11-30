#!/usr/bin/env python3
"""Publish a cloud frame to the console over FTP.

The PS5 never touches satellite files: the worker turns GMGSI into one small
texture, and this copies it (plus its manifest) into the app's asset directory,
where the renderer picks it up within a minute.

    python3 cloud/publish.py --frame cloud/out/cloud.png
"""

from __future__ import annotations

import argparse
import ftplib
import os
import sys

HOST = os.environ.get("NIMBUS_FTP_HOST", "192.168.29.175")
PORT = int(os.environ.get("NIMBUS_FTP_PORT", "2121"))
USER = os.environ.get("NIMBUS_FTP_USER", "anonymous")
PASS = os.environ.get("NIMBUS_FTP_PASS", "codex")
REMOTE_DIR = "/data/homebrew/PPSA99060/assets"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--frame", default="cloud/out/cloud.png")
    ap.add_argument("--manifest", default="cloud/out/manifest.json")
    ap.add_argument("--host", default=HOST)
    args = ap.parse_args()

    ftp = ftplib.FTP()
    ftp.connect(args.host, PORT, timeout=30)
    ftp.login(USER, PASS)
    ftp.cwd(REMOTE_DIR)
    for local in (args.frame, args.manifest):
        if not os.path.exists(local):
            sys.stderr.write(f"missing {local}\n")
            continue
        with open(local, "rb") as fh:
            ftp.storbinary(f"STOR {os.path.basename(local)}", fh)
        sys.stderr.write(f"published {os.path.basename(local)} "
                         f"({os.path.getsize(local)} bytes)\n")
    ftp.quit()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
