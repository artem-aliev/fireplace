# Firelight v0.2

Portable Windows x64 single executable; no installer or external runtime files.

## What is in v0.2

- **Startup splash** that appears within a fraction of a second, before the
  embedded archive, D3D11, textures or HLSL compilation. It shows real progress
  milestones, tips and a short how-to; headless modes never create it.
- **Borderless fullscreen by default** on the primary monitor, and **the game
  window takes the foreground/keyboard focus after the splash closes** (explicit
  AllowSetForegroundWindow handoff while the splash still owns the foreground,
  ShowWindow/BringWindowToTop/SetForegroundWindow/SetFocus with input-queue
  attachment, a posted re-assert and one after the first presented frame).
  `F11` or `Alt+Enter` toggles to a normal resizable window and back.
  `--windowed [WxH]` is an explicit test/debug mode; `--fullscreen` and
  `--no-splash` are also available.
- **Automatic English/Russian interface.** One language is selected at start:
  `--lang auto|ru|en` (default `auto`) > `FIRELIGHT_LANG=ru|en` > Windows user
  UI language (Russian for `ru-RU`/`ru`, everything else English). All splash,
  HUD, progress and startup-error strings come from one 116-entry catalogue;
  logs, `--help` and CLI errors stay English. Russian output is pixel-identical
  to the accepted v0.2 Russian captures for the checked states.
- **Point-select any spare on the rack** by hovering its live convex hull
  (warm seam + `ВЗЯТЬ ПОЛЕНО #id` / `TAKE LOG #id` tag) and left-clicking.
  Reaching toward the cropped rack during Burning/BurnedOut reliably focuses
  the rack: broad right-edge trigger (x>=980 of 1600, y 150..820), wide-view
  hysteresis (x>=880, y 100..850), and a 0.75 s grace before the real-cursor
  check clears hover. Holding, leaving the window or the phase ending resets
  the focus. Clicking ash, burning logs or empty space picks nothing.
- **R reloads the right-hand rack, not the world.** Untouched spares are
  re-stacked and consumed rack-origin logs are recycled as pristine full-size
  spares until 12 are back. Burning logs, hearth logs, embers and all clocks
  are untouched. After the embers get cold, lay three fresh logs in the hearth
  and ignite them again; the world clock keeps running.
- **Mass-sized per-log burn.** `duration = clamp(600 s · (pristine hull mass /
  0.80 kg)^0.60, 240 s, 960 s)`, fixed at enrollment. The 0.80 kg reference
  piece burns 600 s; the shipped 15 logs span about **364–824 s** and finish
  one by one. No artificial rebuild serialisation.
- **Worn flagstone floor, grounded rear rack and a layered ash bed.** The
  environment ray-march (`env_render.hlsl`) now draws a hand-laid worn
  flagstone room floor with bevels, packed-dirt joints and contact occlusion;
  a shallow brick-lined firewood bay behind the lower rack half lets all four
  rack feet stand on visible floor (the two rear feet no longer float above
  the old facade plane); firebox flags are sooted; the ash bed is layered grey
  ash with charcoal crumbs, powder grain and damp variation. This is a visual
  layer only — no Jolt collider, rack/log pose, gameplay, camera, smoke, fire,
  light or HUD code changed.
- **No development-stage labels in the shipped binary.** All six runtime HLSL
  comments were rewritten without stage labels and the internal namespace
  became `world`; remaining runtime strings were renamed. The raw exe scan
  finds **0** occurrences of `stage` (case-insensitive) and **0** of the
  removed GPU-compute runtime name.
- Both READMEs, the changelog, architecture/testing/i18n docs, help text and
  HUD use release wording; the HUD tagline is `v0.2 · REALISTIC FIREPLACE`.

The v0.1 renderer and the fire/smoke/char shader code are functionally
unchanged; `env_render.hlsl` carries the v0.2 floor/ash/bay pass. The embedded
pack is **54 files, 94,635,140 payload bytes**, pack SHA-256
`7ee4778f3d55970d96b4ef4ae7acaa3a0860bfac4c9df0e500625e23ba6b5a08`
(cache key `7ee4778f3d55970d96b4ef4ae7acaa3a`); inventory match 54/54 with the
four feature-modified shaders pinned separately in `pack_assets.py`. The
splash backdrop is a separate small RCDATA resource and is not part of the
runtime pack.

## Verified asset

- **Asset:** `Firelight.exe` (**96,869,376 bytes**)
- **SHA-256:** `26C652CB52599AE34DCD637648CFA26C3AD39DE85EFC98B129E42550AE103418`
- Native tests exe: 1,569,792 bytes, SHA-256
  `0046F054321A6F7F4EC72FFE81BCD3193CF3BB866DB5EA5ACBFE05CD366802C9`.
- Built by a clean `build.ps1 -Clean` (exit 0, 35.4 s) on the reference host.

## Verification summary (reference host, exact final exe)

Host: Windows, NVIDIA GeForce RTX 3060 12 GB (driver 610.88), 3840×2160 desktop,
Windows user UI `ru-RU`. Hardware D3D11. Native selftest is CPU-only (no D3D,
no window); live E2E is accelerated (burn clock only) and not a benchmark.

| Check | Result |
|---|---|
| Clean build | exit 0, 35.4 s; single exe + native selftest exe |
| Embedded pack | 54 files / 94,635,140 payload bytes / `7ee4778f3d55970d96b4ef4ae7acaa3a0860bfac4c9df0e500625e23ba6b5a08`, inventory_match 54/54 |
| Native selftest | **RESULT pass=98 fail=0**, exit 0, 14.1 s (91 previous + 7 language/catalogue checks) |
| Hardware live E2E (`--lang ru`, `--windowed 1440x810`, seed 7, `--burn-scale 24`, cwd `C:\Users\A`) | **LIVE E2E RESULT: PASS pass=46 fail=0 exit=0**, 152.5 s; distinct pointed ids `[1,2,3,4,7,10,11,12]` (8 distinct / 7 non-default, threshold unchanged); cold restart picked 3, 4, 7 using two R-recovery retries (informational, suite stayed 46); `lang: selected=ru (…; override --lang ru)` |
| Shell contract (`tests/shell_contract.py`, 6 scenarios) | **RESULT: 46 passed, 0 failed**, exit 0, 199.3 s — includes `default_language_selected_ru_logged`; default no-arg window `WS_POPUP` on `rcMonitor` 3840×2160, not topmost, `foreground=1`; `GetForegroundWindow()==game hwnd`, title `Firelight v0.2 | …`; F11/Alt+Enter toggles; `--windowed`, `--no-splash`, error/headless/capture |
| i18n E2E (`tests/i18n_e2e.py`, Pillow) | **lang 19/19 PASS; RU capture set 5/5 states PASS (10 checks: ready, burning 60 s, burned warm, burned-cold 1800 s, held; all rc=0, no Cyrillic status leak); EN ready PASS** — final-exe rerun: **31 PASS / 0 FAIL so far**, timeboxed after EN ready (remaining EN captures / auto-env parity / splash / hover were not completed on the final exe). The branch exe 1762E4C6 passed the full suite: lang 19/19, captures 27/27, splash 13/13, hover 7/7. `capture_ru_burned` rc99 was a transient `WIC WritePixels HRESULT 0x88982F71`; identical standalone retry rc 0 in 77.2 s, PNG 2,233,647 B SHA-256 `338e42ed90abc10486279cf499ed84c7ce9176491aaaed8845fc5e498aed526f`, then suite RU burned/cold/held all PASS |
| Deterministic captures | RU: ready 2,167,284 B `c4e33ede136658d06ce6aec7a9070f20a8500e772a5c95ece7734c982a89a559`; burning 2,393,530 B `0e984828feb259ade88475e0d3b16baa58ab7afdb10c8562f5bfcee35c04c66a`; burned 2,233,647 B `338e42ed90abc10486279cf499ed84c7ce9176491aaaed8845fc5e498aed526f`; burned-cold 2,090,635 B `39d5df79515e9ef1de2bc8100e1986214636829065fb99e9932f98abb320f6f7`; held 2,188,572 B `bc5ead217bba139f52bbeb00e7a81be7e151e4e0ed4a338cd5c05817e1b01361`. EN ready 2,168,801 B `bcbb6e2053ab1d00fb211fc4bcfbfc334db89f9ae971411e7301df753ce5544b`. All 1600×900, seed 7.0, hardware D3D11; RU burning hash equals the shell-contract capture reference. EN burning/burned/burned-cold/held and auto/env parity on the final exe were not completed in the timebox. |
| Highlight clipping | luma ≥240 = **0 px**, ≥250 = 0 px, all-255 = 0 px in all six completed final captures (RU five states + EN ready); max luma 232.12–238.11 (held is 238.11). Full rows in `reports/stage10-final/i18n-final/clipping-stats.json`. An additional standalone RU burned retry in `reports/stage10-final/i18n-check/` also clips 0 (max 232.12). |
| Forced-WARP smoke | **not rerun** for merged v0.2 |
| Raw exe ASCII scan | `stage` 0 hits; removed GPU-compute runtime name 0 hits |

Detailed evidence is under `reports/stage10-final/` (`build-clean-round3.log`,
`native-round3/`, `live/round3-final/`, `shell-contract-round3-final/`,
`i18n-round3/`, `STAGE10-FINAL-REPORT.md`); the release asset is the exe that
was tested.

## Requirements and performance

- 64-bit Windows 10/11, x64 CPU with AVX2 (static Jolt build), Direct3D 11
  Feature Level 11.0 / Shader Model 5.0, mouse and keyboard, a visible desktop
  for the interactive window. No installer, no external DLLs. UI languages:
  English and Russian (automatic from Windows UI language, or `--lang`).
- **Hardware Direct3D 11 is strongly recommended** for playable performance.
  On the validated NVIDIA GeForce RTX 3060 12 GB reference host, prior measured
  runs at 1440×810 with vsync ran at about 59–60 FPS during cooling and
  burning. That is one measured configuration, not a guaranteed minimum.
- **Native 3840×2160 is not 60 fps and v0.2 has no 4K60/adaptive-resolution fix.**
  Measured with vsync on the reference RTX 3060: Gathering/idle 26.2–28.8 fps,
  full Burning mean 18.8 fps over 16 two-second windows (minimum 11.8 fps at
  peak fire, up to ~29.6 fps as the fire decays), BurnedOut 29.9–30.0 fps. An
  experimental adaptive-resolution prototype reached 60 fps only at a 0.42
  scale floor with no headroom and did not validate burning/parity, so it was
  deliberately not promoted. For smooth play prefer a 1440-class resolution
  (1440×810 windowed or 1440p) or a substantially faster GPU. See
  `reports/stage11-perf/STAGE11-PERF-REPORT.md`.
- A discrete Direct3D 11 GPU of comparable class is recommended for 1080p;
  integrated GPUs are untested and may be slow. No universal minimum-GPU or
  minimum-FPS claim is made.
- The automatic Microsoft WARP software fallback starts without a hardware GPU
  but was previously observed at only about 0.2–3 FPS and is not suitable for
  playing.
- Physics is always Jolt Physics 5.3.0 on the CPU. No GPU-compute runtime is
  used, loaded, required, or checked for; an NVIDIA GPU is not required.

## Known limitations

- Stylised real-time prototype, not photorealistic or path traced: one convex
  rigid body per log shrinks to a coal lump; no fracture or combustion-chemistry
  solver. The burn-duration law is a documented heuristic. The environment
  floor/ash is procedural ray-marched shading, not a new physical floor model.
- Interface languages: English and Russian only; logs and `--help` remain
  English; there is no in-app language switch (selection is once at start).
- Mass-sized collapse wakes the pile more often than the old shared 600 s wave
  while keeping peak per-step displacement below 7.5 mm and rotation below 40°
  in the native audit.
- WARP is a slow compatibility path; the merged v0.2 WARP smoke was not rerun.
  The executable is unsigned; Windows SmartScreen may warn. Not safety software.
- The cold-restart sequence throws three fresh logs onto an uneven ash bed; a
  throw can occasionally come to rest outside the hearth. The live driver
  recovers by pressing R (which re-seats fresh logs outside the hearth without
  resetting anything) and retrying an unused spare; the final verified run
  needed two such recoveries and still passed all 46 named checks.

See [README.md](README.md), [README.ru.md](README.ru.md), [CHANGELOG.md](CHANGELOG.md),
[I18N.md](I18N.md) and [docs/TESTING.md](docs/TESTING.md) for details.
