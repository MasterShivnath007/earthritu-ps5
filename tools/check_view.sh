#!/bin/bash
# Render one camera twice (labels on / contours only) and measure placement.
# usage: tools/check_view.sh LAT LON ALT TAG
set -e
cd "$(dirname "$0")/.."
LAT=$1; LON=$2; ALT=$3; TAG=$4
COMMON="--skip-boot --data /tmp/nimbus-fb --wait 18 --lat $LAT --lon $LON --alt $ALT --tilt 0 --layer pressure --wind off --width 1920 --height 1080"
NIMBUS_PERF=1 ./build-desktop/nimbus --screenshot /tmp/cv-$TAG-A.png $COMMON 2>&1 | grep "label sx" > /tmp/cv-$TAG-labels.txt
NIMBUS_NO_ISOBAR_GAPS=1 NIMBUS_NO_ISOBAR_TEXT=1 ./build-desktop/nimbus --screenshot /tmp/cv-$TAG-C.png $COMMON 2>&1 | grep screenshot
cloud/venv/bin/python tools/verify_isobar_labels.py /tmp/cv-$TAG-A.png /tmp/cv-$TAG-C.png /tmp/cv-$TAG-C.png /tmp/cv-$TAG-labels.txt | tail -3
