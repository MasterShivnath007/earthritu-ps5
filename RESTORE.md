# RESTORE.md — Nimbus Screensaver restore points

## Restore points

| Version | Tag | Branch | contentVersion | Notes |
|---------|-----|--------|----------------|-------|
| v1 (baseline) | `screensaver-v1-final` | `backup/screensaver-v1-final` | `01.100.009` | Original screensaver build |
| v1.1 (current) | `screensaver-v1.1-final` | `backup/screensaver-v1.1-final` | `01.100.009` | Smooth vignette + widget size + labels option |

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
- Binary: `build-desktop/nimbus` SHA-256 `2008d9a2368968da97bb8704c099a86bdac365b79a7c358e0c74e48bf8b1e608`
- Tests: `build-desktop/nimbus_tests` SHA-256 `e48cb3ed5ef5d702372d7fd30a283a8c5b14586082e11c62151aa0fc0fbe480b`
- Source zip: `screensaver-v1.1-final.zip` SHA-256 `0a9e44b5486ef24bb300464d968b49c9bcbc67da294cd6a192a832156e46b78e`

### v1
- Binary: `build-desktop/nimbus` SHA-256 `3557e8ebffabc3ca0e64da4eb83728ac25c04c9bac52f9eec5e0077689cbb517`
- Tests: `build-desktop/nimbus_tests` SHA-256 `0dd8796759f8cc3ad9fd53832afea7e2de0e4de52c723333edeb40478772341d`
- Source zip: `screensaver-v1-final.zip` SHA-256 `774b99fb0323689eec028d619ecf640b3cad562534b140c5f617811bced2a9e8`

## Settings defaults (old settings files safe)
- `saver_size`: 0 (Large) if missing
- `saver_show_labels`: false if missing
- Older builds ignore unknown keys; new build defaults missing keys.
