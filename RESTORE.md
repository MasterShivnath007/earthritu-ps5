# Restore — 01.100.000 Final (2026-12-03)

Current stable release. Restore exactly this version with:

```bash
git checkout v-01.100.000
bash ps5/fast.sh                        # build + install on the console
# then upload sce_sys/param.json (contentVersion 01.100.000) over FTP
```

From the bundle (independent of this working copy):

```bash
git clone ../01.100.000-20261203-2328.bundle /tmp/final-restore --branch v-01.100.000
cmake -S /tmp/final-restore -B /tmp/final-restore/build-desktop -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/final-restore/build-desktop -j8
```

Artifacts: `releases/PPSA99060-01.100.000.zip` (57 MB,
sha256 `b271004e625fe1931881cccfe3a9642597ae5c34e47876b8e9e5d573c24be3f0`),
bundle sha256 `97425dacd681a72005fa8f4e13d848f391110eff4f31a82559d91376ae5f6f62`.
Console install verified: `eboot.bin` 24,288,432 bytes, `contentVersion 01.100.000`,
`weather.frag` byte-identical.

# Restore — baseline 20261203-1504 (pre-performance work)

Nimbus / EarthRitu, PS5 native homebrew (`PPSA99060`). C++17 + OpenGL 3.3
(Mesa on the console, the system OpenGL on macOS for the desktop build).
There is no JavaScript, no DOM, no WebGL, no workers: the runtime is a native
binary and the GL driver underneath it.

## Versions and commands (recorded at backup time)

- macOS host, Apple Silicon; console PS5 firmware 8.20
- Build VM: `limactl shell ps5build` (Ubuntu guest, clang-18, PS5 SDK at
  `~/.ps5-starter/kit-work`, OpenGL SDK `ps5-opengl-sdk-1.0.2`)
- CMake + Ninja; no package manager, no lockfile (all sources vendored in
  `third_party/`)
- Desktop build: `cmake -S . -B build-desktop -DCMAKE_BUILD_TYPE=Release && cmake --build build-desktop -j8`
- Console build + install: `bash ps5/fast.sh` (release zip: `bash ps5/fast.sh --release`)
- Data dir used by the desktop build in these tests: `/tmp/nimbus-fb`

## Artifacts

| file | sha256 |
|---|---|
| `../baseline-20261203-1504.bundle` | `eb5715ad08facb76f2d615531529ca2ba8405c27eb3c5b119baa9d9c2920dd59` |
| `../baseline-20261203-1504.tar.gz` | `5f003b1c14a173780fc83140c0015ca754d1d3be32537f6d5e46bd0f4b0369b0` |

The bundle restores **everything tracked, including the large binary assets**
(`assets/*.jpg|png|bin`, `assets/tilepack`) and every branch and tag. The
tarball is a plain working-tree copy for reading, with build output, the git
history, releases, screenshots, the toolchain cache and `cloud/venv` excluded.

Refs created:

- tag `pre-perf-20261203-1504`
- branch `backup/pre-perf-20261203-1504`
- work happens on branch `perf/stability`

## Restore the original app (two lines)

```bash
bash restore.sh            # clones the bundle to /tmp, builds, runs the smoke test
bash ps5/fast.sh           # reinstall that build on the console
```
