#!/usr/bin/env bash
# Hourly cloud loop: fetch GMGSI, build the global frame, publish it to the
# console.  Run it in the background; it sleeps until the next available hour.
#
#   nohup bash cloud/run_hourly.sh > cloud/worker.log 2>&1 &
set -uo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." || exit 1
PY=${NIMBUS_CLOUD_PYTHON:-cloud/venv/bin/python}

while true; do
    "$PY" cloud/worker.py --once --size 4096 2048 --out cloud/out --keep cloud/cache \
        && "$PY" cloud/rain_worker.py --size 4096 2048 --out cloud/out --keep cloud/cache \
        && "$PY" cloud/tests.py > cloud/out/tests.json 2>&1 \
        && "$PY" cloud/publish.py --frame cloud/out/cloud.png \
        && "$PY" cloud/publish.py --frame cloud/out/rain.png --manifest cloud/out/rain_manifest.json || true
    # GMGSI publishes hourly, a few minutes past the hour.
    sleep 600
done
