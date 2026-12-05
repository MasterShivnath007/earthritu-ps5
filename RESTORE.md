# RESTORE.md — Nimbus Screensaver restore points

## Restore points

| Version | Tag | Branch | contentVersion | Notes |
|---------|-----|--------|----------------|-------|
| v1 (baseline) | `screensaver-v1-final` | `backup/screensaver-v1-final` | `01.100.009` | Original screensaver build |
| v1.1 (current) | `screensaver-v1.1-final` | `backup/screensaver-v1.1-final` | `01.100.009` | Crash fix (pre-created surfaces) + smooth scrim + widget size + labels option |

## How to restore

### v1.1 (current)
```bash
git checkout screensaver-v1.1-final
# or: git checkout backup/screensaver-v1.1-final
bash ps5/fast.sh
curl -T sce_sys/param.json "ftp://192.168.29.175:2121/data/homebrew/PPSA99060/sce_sys/param.json" --user anonymous:codex
```

### v1 (baseline)
```bash
git checkout screensaver-v1-final
# or: git checkout backup/screensaver-v1-final
bash ps5/fast.sh
curl -T sce_sys/param.json "ftp://192.168.29.175:2121/data/homebrew/PPSA99060/sce_sys/param.json" --user anonymous:codex
```

### Rebuild from scratch (any version)
```bash
git clone <repo-url> && cd Weather-App
git checkout <tag-name>
bash ps5/fast.sh
```

## Verify a restored build

On screen:
- Press **Circle** twice from globe: first hides labels/HUD, second enters screensaver.
- **Any input** exits; exiting input is swallowed until all released + 200 ms. 400 ms grace after entry.
- Panel (bottom-left, 5% / 80px safe area): city, time (12/24h), date, animated weather icon, temperature, condition, feels-like, wind (arrow + compass + unit), "Updated HH:MM", 6 hourly columns, 3 daily rows with low-high bars.
- Vignette is a smooth bottom-left gradient with **no visible circular edge**.
- Settings > Screensaver: "Widget size" (Large/Medium/Small), "Show map labels during screensaver" (Off/On).
- `nimbus-trace.log` must show `[pressure] field loaded 1440x720 precision 16` and `labels field: hi_res=1 values=1036800`.

## Build fingerprints

### v1.1
- Commit: `screensaver-v1.1-final` (code `e04df84`, docs on top)
- Desktop binary: SHA-256 `112542c52d4da58825dd6f88508c7f2fc637e07a194b532eccbdef70969141e7`
- Tests: SHA-256 `6cee8c923359defbb0f17b8cc03ca6db54284f151e50b95fc29ad609834c292a`
- Source zip: `releases/screensaver-v1.1-final.zip` (SHA-256 in `screensaver-v1.1-final.zip.sha256`)
- Console release zip: `releases/PPSA99060-01.000.020.zip` SHA-256 `72a892e87c15d0985538a1022e66ee54b0d57a6d8e1699d45832697a894b5e21`
- Installed eboot.bin 24322536 bytes, sha1 prefix `f9c0c5754ac6`
- Crash fix: all tile/field surfaces pre-created in `init()` (`tile pool pre-created 384 surfaces`), no
  `glTexImage2D` after init in any data path; `update_*` refuse to reallocate on size mismatch;
  `glGetError` drained before the R16 upload. Screensaver scrim is one smooth C1 pass.

### v1
- Binary: `build-desktop/nimbus` SHA-256 `3557e8ebffabc3ca0e64da4eb83728ac25c04c9bac52f9eec5e0077689cbb517`
- Tests: `build-desktop/nimbus_tests` SHA-256 `0dd8796759f8cc3ad9fd53832afea7e2de0e4de52c723333edeb40478772341d`
- Source zip: `screensaver-v1-final.zip` SHA-256 `774b99fb0323689eec028d619ecf640b3cad562534b140c5f617811bced2a9e8`

## Settings defaults (old settings files safe)
- `saver_size`: 0 (Large) if missing
- `saver_show_labels`: false if missing
- Older builds ignore unknown keys; new build defaults missing keys.

## Screensaver v1.1 acceptance numbers (measured on desktop, 2026-12-05)
- Scrim luminance step, gradient-only render (`NIMBUS_VIGNETTE_PLOT=1`):
  max **0.39 % per pixel at 1080p, 0.39 % at 4K** on 3 horizontal lines and the BL→TR diagonal.
  Alpha is 0 with zero slope toward the top-right; peak opacity 0.35 at the bottom-left.
- Widget sizes: Large 1.00×, Medium 0.80×, Small **0.72×** (raised from 0.65× to keep the
  9.5 px caption above the ~7 px floor; text is re-rasterised, box bottom-left anchored, the
  80 px safe-area margin does not scale).
- Labels: excluded over the clock/date/card by a soft rect; capital/state-capital marker dots
  are point-tested against it (they used to show through the frosted card).
- Frame time (1920×1080, NIMBUS_PERF): normal **10.3 ms**, saver **10.0 ms**, saver+labels **10.2 ms**
  (all ≥ 60 fps, saver within noise of normal).
- Memory: RSS flat 194–196 MB from t=25 s to t=130 s; no growth. Boot peak ~592 MB
  (384 pre-created tile surfaces + day/night). ASan+UBSan 60 s run clean, no reports.
