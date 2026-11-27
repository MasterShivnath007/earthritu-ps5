#!/usr/bin/env bash
# Fast edit -> console loop for Nimbus.
#
#   bash ps5/fast.sh              # sync, build, install
#   bash ps5/fast.sh --build-only # sync, build, leave the artifacts in /tmp
#
# The first run populates ccache and takes as long as a normal build; every run
# after that recompiles only what changed and links, typically 2-4 minutes.
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
vm=${NIMBUS_VM:-ps5build}
ssh_conf="$HOME/.lima/$vm/ssh.config"
src="/home/ashwini.guest/nimbus-src"
work="/home/ashwini.guest/ps5work-keep"
title=PPSA99060
console=${NIMBUS_CONSOLE:-192.168.29.175}
build_only=0
[[ ${1:-} == --build-only ]] && build_only=1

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
  bash ps5/build_ps5.sh" 2>&1 | tail -4

echo "== fetch"
limactl copy "$vm:$work/$title/dist/$title/eboot.bin" /tmp/nimbus_eboot.bin >/dev/null
limactl copy "$vm:$work/$title/dist/$title/sce_module/libc.prx" /tmp/nimbus_libc.prx >/dev/null
ls -l /tmp/nimbus_eboot.bin

[[ $build_only == 1 ]] && { echo "build only; artifacts in /tmp/nimbus_eboot.bin"; exit 0; }

echo "== install"
cd "$root"
python3 - "$console" <<'PY'
import ftplib, os, sys
host = sys.argv[1]
ftp = ftplib.FTP(); ftp.connect(host, 2121, timeout=120)
ftp.login('anonymous', 'codex'); ftp.set_pasv(True)
base = '/data/homebrew/PPSA99060'
ftp.cwd(base + '/assets/shaders')
for name in sorted(os.listdir('assets/shaders')):
    with open('assets/shaders/' + name, 'rb') as f:
        ftp.storbinary('STOR ' + name, f)
ftp.cwd(base + '/assets')
for name in ('admin1.bin', 'admin1.tsv', 'borders.bin', 'capitals.tsv', 'stars.bin', 'constellations.bin', 'milkyway.jpg', 'admin1_capitals.tsv', 'waternames.tsv', 'earth_night.jpg', 'earthritu_wordmark.png', 'earthritu_loading.jpg', 'basemap_imagery.jpg', 'basemap_terrain.jpg', 'basemap_imagery_button.png', 'basemap_terrain_button.png'):
    with open('assets/' + name, 'rb') as f:
        ftp.storbinary('STOR ' + name, f, blocksize=512 * 1024)
ftp.cwd(base + '/tilepack')
with open('tilepack/regions.txt', 'rb') as f:
    ftp.storbinary('STOR regions.txt', f)
for local, tmp, remote in [('/tmp/nimbus_eboot.bin', 'eboot.new', 'eboot.bin'),
                           ('/tmp/nimbus_libc.prx', 'libc.new', 'sce_module/libc.prx')]:
    ftp.cwd(base)
    with open(local, 'rb') as f:
        ftp.storbinary('STOR ' + tmp, f, blocksize=256 * 1024)
    ftp.sendcmd('SITE CHMOD 0777 ' + tmp)
    ftp.cwd(base)
    ftp.rename(tmp, remote)
    print('installed', remote)
ftp.cwd(base + '/sce_sys')
with open('sce_sys/param.json', 'rb') as f:
    ftp.storbinary('STOR param.json', f)
with open('sce_sys/icon0.png', 'rb') as f:
    ftp.storbinary('STOR icon0.png', f)
for name in ('pic0.dds', 'pic1.dds'):
    with open('sce_sys/' + name, 'rb') as f:
        ftp.storbinary('STOR ' + name, f, blocksize=512 * 1024)
ftp.cwd(base)
with open('sce_sys/param.json', 'rb') as f:
    ftp.storbinary('STOR param.json', f)
with open('sce_sys/icon0.png', 'rb') as f:
    ftp.storbinary('STOR icon0.png', f)
for name in ('pic0.dds', 'pic1.dds'):
    with open('sce_sys/' + name, 'rb') as f:
        ftp.storbinary('STOR ' + name, f, blocksize=512 * 1024)
print('installed param.json, icon0.png and shell art')
ftp.quit()
PY
echo "== done"
