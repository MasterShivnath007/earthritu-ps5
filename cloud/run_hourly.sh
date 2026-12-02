#!/usr/bin/env bash
# Hourly cloud/rain loop: fetch GMGSI + the rain blend, build the global
# frames, publish the ones that changed to the console.
#
# Run by the com.earthritu.cloud LaunchAgent (KeepAlive), which is what makes
# this survive reboots.  A failure in one worker must not stop the other: the
# cloud frame is the one the user sees every day, the rain frame is secondary.
set -uo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." || exit 1
PY=${NIMBUS_CLOUD_PYTHON:-cloud/venv/bin/python}

publish_if_new() {
    local frame=$1 manifest=$2 stamp=$3
    [[ -f $frame && -f $manifest ]] || return 1
    local frame_time
    frame_time=$("$PY" - "$manifest" <<'PY'
import json, sys
print(json.load(open(sys.argv[1])).get("frame_time", ""))
PY
)
    if [[ -f $stamp && $(cat "$stamp") == "$frame_time" ]]; then
        echo "unchanged: $(basename "$frame") ($frame_time)"
        return 0
    fi
    if "$PY" cloud/publish.py --frame "$frame" --manifest "$manifest"; then
        printf '%s' "$frame_time" > "$stamp"
    fi
}

while true; do
    if "$PY" cloud/worker.py --once --size 4096 2048 --out cloud/out --keep cloud/cache; then
        publish_if_new cloud/out/cloud.png cloud/out/manifest.json cloud/out/.cloud_published
    else
        echo "cloud worker failed" >&2
    fi

    if "$PY" cloud/rain_worker.py --size 4096 2048 --out cloud/out --keep cloud/cache; then
        publish_if_new cloud/out/rain.png cloud/out/rain_manifest.json cloud/out/.rain_published
    else
        echo "rain worker failed (cloud frame is unaffected)" >&2
    fi

    "$PY" cloud/tests.py > cloud/out/tests.json 2>&1 || true

    # GMGSI publishes hourly, a few minutes past the hour.
    sleep 600
done
