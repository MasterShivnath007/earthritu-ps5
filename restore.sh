#!/usr/bin/env bash
# Restore the pre-performance baseline from its bundle, build it, and smoke test.
# Prints OK or FAIL. Leaves the checkout in /tmp/baseline-restore-<pid>.
set -uo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

bundle=$(ls -1 ../baseline-*.bundle 2>/dev/null | tail -1)
[ -n "$bundle" ] || { echo "FAIL: no baseline-*.bundle next to the project"; exit 1; }
echo "== bundle: $bundle"

sums=$(ls -1 ../baseline-*.sha256 2>/dev/null | tail -1)
if [ -n "$sums" ]; then
    expected=$(grep -F "$(basename "$bundle")" "$sums" | cut -d' ' -f1)
    actual=$(shasum -a 256 "$bundle" | cut -d' ' -f1)
    [ "$expected" = "$actual" ] || { echo "FAIL: bundle checksum mismatch"; exit 1; }
    echo "== checksum ok ($actual)"
fi

work=/tmp/baseline-restore-$$
rm -rf "$work"
git clone -q --branch pre-perf-20261203-1504 "$bundle" "$work" || {
    echo "FAIL: git clone from bundle"; exit 1; }
echo "== cloned to $work"
# The repo has build-desktop committed; drop it so CMake configures cleanly.
rm -rf "$work/build-desktop"

cmake -S "$work" -B "$work/build-desktop" -DCMAKE_BUILD_TYPE=Release >/dev/null || {
    echo "FAIL: configure"; exit 1; }
cmake --build "$work/build-desktop" -j8 >/dev/null 2>"$work/build.log" || {
    echo "FAIL: build (see $work/build.log)"; exit 1; }
echo "== built"

# Smoke test: boot the desktop binary headless, render one frame, save a PNG.
rm -rf /tmp/baseline-smoke && mkdir -p /tmp/baseline-smoke
"$work/build-desktop/nimbus" --screenshot /tmp/baseline-smoke/frame.png --skip-boot \
    --data /tmp/baseline-smoke --wait 12 --lat 28 --lon 77 --alt 1800 --tilt 0 \
    --layer wind --wind off --width 1280 --height 720 >"$work/smoke.log" 2>&1
if [ -s /tmp/baseline-smoke/frame.png ]; then
    echo "OK: restored baseline builds and renders ($(wc -c < /tmp/baseline-smoke/frame.png) byte frame)"
else
    echo "FAIL: smoke test produced no frame (see $work/smoke.log)"
    exit 1
fi
echo "OK"
