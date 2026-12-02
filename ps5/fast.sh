#!/usr/bin/env bash
# Fast edit -> console loop for EarthRitu.
#
#   bash ps5/fast.sh              # sync, build, install (fast: no release zip)
#   bash ps5/fast.sh --build-only # sync, build, leave the artifacts in /tmp
#   bash ps5/fast.sh --install-only  # reuse /tmp artifacts, install only
#   bash ps5/fast.sh --release    # also build the distribution zips
#
# Packaging the distribution zip rewrites the whole archive twice; it is skipped
# by default.  FTP uploads compare remote and local sizes, so unchanged
# shaders, assets and shell art are not re-sent on every iteration.
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
vm=${NIMBUS_VM:-ps5build}
ssh_conf="$HOME/.lima/$vm/ssh.config"
src="/home/ashwini.guest/nimbus-src"
work="/home/ashwini.guest/ps5work-keep"
title=PPSA99060
console=${NIMBUS_CONSOLE:-192.168.29.175}

mode=all
skip_zip=1
case ${1:-} in
    --build-only) mode=build ;;
    --install-only) mode=install ;;
    --release) skip_zip=0 ;;
    "") ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
esac

if [[ $mode != install ]]; then
    echo "== sync sources"
    rsync -a -e "ssh -F $ssh_conf" \
        "$root/CMakeLists.txt" "$root/src" "$root/assets" "$root/third_party" \
        "$root/sce_sys" "$root/ps5" "lima-$vm:$src/"

    echo "== build"
    limactl shell "$vm" -- bash -lc "cd $src && \
      PS5_NATIVE_APP_TEMPLATE=/home/ashwini.guest/.ps5-starter/kit-work \
      PS5_OPENGL_PREFIX=/tmp/gl/ps5-opengl-sdk-1.0.2/sdk \
      PS5_OPENGL_SOURCE=/tmp/glsrc \
      PS5_CLANG=clang-18 PS5_CXX=clang++-18 WORK=$work \
      NIMBUS_SKIP_ZIP=$skip_zip \
      bash ps5/build_ps5.sh" 2>&1 | tail -4

    echo "== fetch"
    # The FTP fast loop installs the plain ELFs, which is what the console's
    # payload loads.  The signed SELFs in dist/ are for the package/release
    # path; the console FTP server refuses a SELF upload and leaves the old
    # file in place, which is how a build could look installed while the
    # console still ran the previous one.
    limactl copy "$vm:$work/$title/build/eboot.elf" /tmp/nimbus_eboot.elf >/dev/null
    limactl copy "$vm:$work/$title/build/runtime-shim/libc-a.raw.elf" /tmp/nimbus_libc.elf >/dev/null
    ls -l /tmp/nimbus_eboot.elf /tmp/nimbus_libc.elf
fi

[[ $mode == build ]] && { echo "build only; artifacts in /tmp/nimbus_eboot.elf"; exit 0; }
[[ -f /tmp/nimbus_eboot.elf && -f /tmp/nimbus_libc.elf ]] || {
    echo "missing /tmp/nimbus_eboot.elf or /tmp/nimbus_libc.elf; run a build first" >&2
    exit 2
}

echo "== install"
cd "$root"
python3 - "$console" <<'PY'
import ftplib, hashlib, os, sys
host = sys.argv[1]
ftp = ftplib.FTP(); ftp.connect(host, 2121, timeout=120)
ftp.login('anonymous', 'codex'); ftp.set_pasv(True)
base = '/data/homebrew/PPSA99060'
force = os.environ.get('NIMBUS_FORCE_ASSETS') == '1'
sent = [0, 0]

def put(local, remote, blocksize=8192, always=False):
    try:
        remote_size = ftp.size(remote)
    except Exception:
        remote_size = -1
    if not always and not force and remote_size == os.path.getsize(local):
        sent[1] += 1
        return
    with open(local, 'rb') as handle:
        ftp.storbinary('STOR ' + remote, handle, blocksize=blocksize)
    sent[0] += 1

ftp.cwd(base + '/assets/shaders')
for name in sorted(os.listdir('assets/shaders')):
    put('assets/shaders/' + name, name)
ftp.cwd(base + '/assets')
for name in ('elevation.bin', 'coast_sdf.bin', 'admin1.bin', 'admin1.tsv', 'borders.bin',
             'capitals.tsv', 'stars.bin', 'constellations.bin', 'milkyway.jpg',
             'admin1_capitals.tsv', 'waternames.tsv', 'earth_night.jpg',
             'earthritu_wordmark.png', 'earthritu_loading.jpg', 'basemap_imagery.jpg',
             'basemap_terrain.jpg', 'basemap_imagery_button.png',
             'basemap_terrain_button.png', 'support_qr.png'):
    put('assets/' + name, name, blocksize=512 * 1024)
ftp.cwd(base + '/tilepack')
put('tilepack/regions.txt', 'regions.txt')

for local, remote in (('/tmp/nimbus_eboot.elf', 'eboot.bin'),
                      ('/tmp/nimbus_libc.elf', 'sce_module/libc.prx')):
    # Store over the target and verify the hash that actually landed: the
    # console's FTP server silently keeps the old file for a SELF upload, and
    # a size-only check cannot tell two builds of the same length apart.
    ftp.cwd(base)
    with open(local, 'rb') as handle:
        ftp.storbinary('STOR ' + remote, handle, blocksize=256 * 1024)
    local_hash = hashlib.sha256(open(local, 'rb').read()).hexdigest()
    buf = bytearray()
    ftp.retrbinary('RETR ' + remote, buf.extend, blocksize=256 * 1024)
    remote_hash = hashlib.sha256(bytes(buf)).hexdigest()
    if remote_hash != local_hash:
        raise SystemExit(f'install verify failed for {remote}: {remote_hash[:12]} != {local_hash[:12]}')
    print('installed', remote, len(buf), 'bytes', remote_hash[:12])

for directory in (base + '/sce_sys', base):
    ftp.cwd(directory)
    # param.json keeps the same byte length between content versions, so the
    # size-based skip cannot be used for it.
    put('sce_sys/param.json', 'param.json', always=True)
    put('sce_sys/icon0.png', 'icon0.png')
    for name in ('pic0.dds', 'pic1.dds'):
        put('sce_sys/' + name, name, blocksize=512 * 1024)
print(f'assets: {sent[0]} uploaded, {sent[1]} unchanged and skipped')
ftp.quit()
PY
echo "== done"
