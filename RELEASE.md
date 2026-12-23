# Firelight v0.3

Portable Windows x64 single executable; no installer or external runtime files.
This is the **v0.3 release polish** of the prototype integration on public v0.2
source `a7626e1`: it combines the completed `stage12-4k` and `stage12-coals`
branches. The runtime branding is bumped to v0.3: the HUD caption reads
`v0.3 · REALISTIC FIREPLACE`, the ASCII telemetry window title starts
`Firelight v0.3 |`, the game window class is `FirelightV03Game`, and `--help`
identifies the v0.3 portable build. The active shell/live test drivers expect
the new title and window class. v0.2 history in CHANGELOG remains historical.

## What is in v0.3

All v0.2 features remain: early startup splash, borderless fullscreen default,
F11/Alt+Enter, English/Russian interface, point-select on the live rack hull,
R rack refill without resetting the world, mass-sized per-log burn, refill,
rekindle, flagstone/ash/rack-bay pass, CPU Jolt physics and a single embedded
executable with no external runtime files.

New in v0.3:

- **Adaptive high-resolution rendering at live 4K.** On live surfaces of at
  least 2560×1440 pixels the 3D scene renders at reduced internal resolution and
  a native-output composite uses hardware bilinear filtering plus a light
  bounded 5-tap unsharp mask on the scene only. HUD and output stay native.
  A GPU-work controller reduces scale proportionally when over budget and raises
  it slowly with hysteresis. No flag enables this only on large surfaces;
  1440×810 and 1920×1080 stay native. Deterministic captures and F12 stay
  native unless `--render-scale fixed:F` is passed. `--render-sharpen F`
  (default 0.30, 0 pure bilinear) and `--render-scale native|fixed:F|dynamic[:MIN[:MAX]]`
  are the explicit test/debug controls.
- **Thicker, stubbier late coals.** The shared `World::burnDeformFor` radial
  curve gains a late `+0.26k²` term (`k=t^0.85`); axial `1−0.58k` is unchanged.
  Terminal axial×radial is 0.42×0.56 instead of v0.2's 42%×30%; terminal Jolt
  hull volume fraction is 0.1316 instead of 0.0378 (~3.48×). Early/mid burn is
  nearly unchanged. Hulls, mass and inertia are rebuilt by Jolt from the same
  mesh vertices; this is not a renderer-only morph. It is still an affine wedge
  morph, not rounded ellipsoid cinders or fracture.
- **Ash-crusted cinder shading and calmer hot shot.** `firelight_render.hlsl`
  replaces late grain-aligned char with isotropic cinder fields, two-octave
  crust plates, bump relief, ash powder on cooling crust, speckles and orange
  glowing windows/veins. A fresh log on hot terminal embers gets a contact-only
  char blush. `env_render.hlsl` desaturates brickwork by 15%, softens bevels
  and is calmer in the exterior key/warm spills; ash is less cream. The
  renderer makes bounce lights less orange and broadens the ember-bed light
  (`FB_EMBER_FLUX` 0.140, y 0.092, radius 0.085). This is shading/physics-coupled
  shape, with no new collider geometry.

The two branches share `firelight_render.hlsl`, `final_renderer.cpp` and
`scripts/pack_assets.py`; those were merged with `git merge-file` against
public `a7626e1` (shader and C++ auto-merged with no conflict; the packer file
was resolved by taking the base 4K pin structure and re-pinning actual merged
shaders). Both composite entry points and all coal/facade changes are present.

The embedded pack is **54 files, 94,644,724 payload bytes** (+5,835 header/table
bytes; archive 94,650,559 bytes), pack SHA-256
`8278d9552dce8c7c1077792449b39121f5ee072987224a30b719c16e09b1f071`,
cache key `8278d9552dce8c7c1077792449b39121`. The inventory is still the v0.2
base: 52/54 files match; only `src/firelight_render.hlsl` (78,249 B) and
`src/env_render.hlsl` (70,706 B) intentionally differ and are pinned in
`scripts/pack_assets.py`. `tests/shell_contract.py` pins this pack and its new
1600×900 seed-7 hardware capture hash. The splash backdrop remains a separate
RCDATA resource outside the runtime pack.

## Verified asset

- **Asset:** `experiments/stage12-final/bin/Firelight.exe`
  (report copy: `reports/stage12-final/Firelight-v0.3.exe`), **96,890,880 bytes**
- **SHA-256:** `2FF8471A5FF330207CBCA9A61C635D822119876F97B57CD64148E3BD696EFB95`
- Native tests exe: 1,570,304 bytes, SHA-256
  `4658244652B95B2D986DAAB383EB3E5DDF29E7630D930A2856CD0380E2FF001F`
- Clean build `powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Clean`
  in `experiments/stage12-final`: **exit 0**, 36 s, game exe + native selftest exe;
  log `reports/stage12-final/build-v03-brand-clean.log`. This replaces the
  pre-branding 44CD5EFE… build; only runtime branding/window class/HUD caption
  changed in source for this rebuild, pack bytes stayed identical.

## Verification summary (reference host, exact merged exe)

Host: Windows, NVIDIA GeForce RTX 3060 12 GB (driver 610.88), 3840×2160
primary desktop at 60 Hz, Windows user UI `ru-RU`. Hardware D3D11. Native
selftest is CPU-only; live E2E is accelerated by combustion clock only and is
not a benchmark.

| Check | Result |
|---|---|
| Clean build | **v0.3 release branding rebuild exit 0, 36 s**; `bin/Firelight.exe` 96,890,880 B SHA-256 `2FF8471A…696EFB95` and `bin/FirelightSessionTests.exe` 1,570,304 B SHA-256 `46582446…FF001F`; MSVC 14.33; log `build-v03-brand-clean.log`. |
| Embedded pack / diagnose (final exe) | **unchanged pack**: 54 files / 94,644,724 payload B / SHA-256 `8278d955d2ce8c7c1077792449b39121f5ee072987224a30b719c16e09b1f071`, inventory 52/54 intentional, archive 94,650,559 B. Final-exe `--diagnose` PASS exit 0, 54 files / 94,644,724 B, fresh extraction; `diagnose-v03-brand/diagnose.log`, `help.log` shows `(v0.3: portable single-file build…`. Packer log `pack-check.log`; prior reuse check `diagnose/diagnose-reuse.log` on identical pack. |
| Native selftest (final exe build) | **RESULT pass=98 fail=0**, exit 0; `native-v03-brand/session-selftest.log`, `session-selftest.json`. Count/gates unchanged from the coal-curve adaptation (98); only title/HUD branding changed since the earlier native-final run. |
| Runtime branding checks (final exe) | Raw binary UTF-16LE contains `Firelight v0.3 |`, `v0.3  ·  REALISTIC FIREPLACE`, `FirelightV03Game`, and has zero occurrences of the corresponding v0.2 strings/class. Help log first usage line says `(v0.3: portable single-file build…`. New release screenshots visually show `v0.3 · REALISTIC FIREPLACE`; shell/live title assertions PASS on the active new prefix. |
| Shell contract (final branded exe) | **46 passed, 0 failed**, exit 0, **305.5 s** on the final exe SHA `2ff8471a…efb95`; `shell-release-final/contract-report.json`, `shell-release-final.log`. Reported game window class `FirelightV03Game`; foreground handoff `foreground_is_game=True`, `GetForegroundWindow` title starts **`Firelight v0.3 | placed=0/3 … phase=Gathering`**; default borderless popup 3840×2160, F11/Alt+Enter toggles, error/headless/no-splash all PASS. Final capture pin PASS with hash `7b05fe62920239fdef715969aa47e6f5b1fe2ad50e66cf29f1d1ac09b00b0121`; diagnose pack PASS. Run overlapped offscreen hero capture load, hence longer elapsed than idle 217.7 s; no assertion was skipped/relaxed. Earlier pre-brand shell `shell-final-r2/` 46/46 and first-run raw evidence retained. |
| Hardware live E2E on final branded exe (`--lang ru`, `--windowed 1440x810`, seed 7, `FIRELIGHT_BURN_SCALE=24`, hardware D3D11) | **LIVE E2E RESULT: PASS pass=46 fail=0 exit=0**, **155 s**, exact final exe SHA `2FF8471A…696EFB95`; `live-release-final/live-e2e.json`, `live-release-final.log`, F12 PNGs/log. Renderer log `backend=hardware … gpu=NVIDIA GeForce RTX 3060`. Live window title visibly `Firelight v0.3 | …`; report check details show it in five title snapshots, and `live-release-final/live-07-ready.png` (opened) shows real-window `v0.3 · REALISTIC FIREPLACE` HUD. Distinct pointed IDs `[1,2,3,4,7,10,11,12]` = 8 distinct / 7 non-default. Cold restart with R retries: historical picks `[3,4,7]`, **actual heated burning fresh members `[4,6,7]`**, each member=1 not consumed, heat .9975/.9999/.9966, born 1310.0; fire burning=3 meanHeat.998 flames=25 roots=15; old ash 13/14/15 dead. This again confirms why membership is read from actual F12 after recovery rather than historical pick IDs. Earlier pre-branding evidence `live-final-r2/` (46/46,147 s on44CD), first-run 45/46 `live-final/` and driver note remain preserved below in `INTEGRATION-REPORT.md`. |
| 4K adaptive live profile (pre-branding merged binary `44CD5EFE…D17A67`, real hardware fullscreen; not re-profiled after branding-only rebuild) | **PASS / drive exit 0**, 114 s total, attach 49.3 s, `--fullscreen` measured client **3840×2160**, RTX 3060 hardware (`renderer ready: backend=hardware`), vsync on, test-only `FIRELIGHT_BURN_SCALE=24`; `adaptive-4k/`, `adaptive-4k-summary.json`, `adaptive-4k.log`, log `adaptive-4k/logs/live-e2e-exe.log`. `renderer ready: hardware` + adaptive policy `native=3840x2160 mode=adaptive-auto initialScale=0.500 internalRequested=1920x1080 floor=0.250 ceil=1.0 sharpen=0.30` confirmed. Controller actually stepped **0.500→0.471 (1809×1018)→0.341→0.318 (1222×688 internal)**; every `profile-live` ends `adaptive=1` with matching render size. Quick run kept default 2 s windows, all retained: first window (unknown/warm-up) 17.5 fps at0.500; **Gathering 9 windows mean60.0 min60.0 at0.500→0.471**, GPU total mean13.18 ms; **ReadyToIgnite 1 window 52.0 fps at0.471**, 14.56 ms; **Burning 17 windows mean59.82 min57.4 max60.3 at0.318 (1222×688)**, GPU total mean12.67 ms [12.23–13.19], comp.46 ms, only first Burning window <59; **BurnedOut 4 windows mean60.0 min60.0 at0.318**, GPU total mean12.60 ms. Thus merged exe still scales and holds ~60 in steady states, with warm-up and ignition sub-60 real. Screen grabs in this quick driver were skipped because system py lacked Pillow (exit still0); functional screenshots are the F12/capture evidence, not this perf run. One quick run, not a fresh full tuning sweep; steady scale 0.318 here vs branch final 0.310. |
| Deterministic release captures (final branded exe) | **7/7 exit 0**, `captures-release/captures.json`, raw PNG/logs and `CAPTURES-RELEASE.md`: ready `dd764991…ed534`; burning-300 `e0ec814d…00732`; burning-480 `8d3e3e67…a96d`; burning-600 `a425e8cf…7e9a`; refuel-620 `0ddfc3df…20530`; rekindle-630 `9b3b3bf3…3aa6`; burned-950 `d6aa5121…965e6`. All 1600×900 seed7 hardware D3D11 native offscreen, no burn acceleration. **0 pixels** luma≥240, ≥250 or all-255 in every frame (max 232.12–233.78). Each release frame differs from the earlier final-native capture only in a 5×9 px caption-digit box: **31 changed pixels** (`v0.2`→`v0.3`), every scene/fire/coal/facade/HUD-state pixel identical. The old coal-branch `after/` scene hashes therefore differ only by that caption digit; scene/coals output is preserved exactly. New capture logs/README visually show `v0.3 · REALISTIC FIREPLACE`. Seven release PNGs copied byte-for-byte into `media/screenshots/` as `01-ready`, `02-burning-300`, `03-burning-480`, `04-burning-600`, `05-refuel-620`, `06-rekindle-630`, `07-burned-950`; old v0.1 screenshots removed. Author look/self-check only, not independent Visual QA. |
| Shell capture pin (final exe) | `burning-060` hardware capture (1600×900 seed7 `--lang ru`, exact args in shell test) exit0, **2,417,877 B**, SHA-256 `7b05fe62920239fdef715969aa47e6f5b1fe2ad50e66cf29f1d1ac09b00b0121`; pinned deliberately in `tests/shell_contract.py`. Evidence `capture-pin/`. |
| Forced-WARP smoke | **not rerun** for merged v0.3; prior-version observations only |
| i18n E2E | **not rerun** for v0.3 release branding; 116-string catalogue/selection unchanged from v0.2, shared caption now v0.3 (so old v0.2 pixel pins are historical, not a v0.3 pass) |
| Raw exe scan | ASCII and UTF-16LE, case-insensitive: `stage` **0**, removed GPU-compute runtime name **0** |

All listed evidence is under `reports/stage12-final/`; `INTEGRATION-REPORT.md`
is the index and `changed-files.txt` / `changed-files.json` list the changed
source, test, tool and doc differences against public v0.2 after excluding
build outputs; see `BUNDLE.txt` for the final archive file count/hash.

## Requirements and performance

- 64-bit Windows 10/11, x64 with AVX2 (static Jolt), Direct3D 11 Feature Level
  11.0 / Shader Model 5.0, mouse and keyboard, visible desktop for interactive
  play/E2E. No installer, no external DLLs. English/Russian UI selection is once
  at startup (`--lang`, `FIRELIGHT_LANG`, or Windows UI language).
- Hardware D3D11 strongly recommended. Reference RTX 3060: 1440×810 stays on
  the untouched native composite. Branch measurements at 4K with vsync:
  Gathering 60.0 fps at scale 0.500 (1920×1080 internal); Burning mean
  **59.76 fps** over 17 two-second windows, min **56.1** at first Burning window,
  GPU total mean 12.57 ms at scale **0.310** (1192×670 internal); BurnedOut
  mean 59.98 fps / 11.07 ms. First post-launch window was warm-up at 13.9 fps;
  ignition had real sub-60 windows (ReadyToIgnite mean 55.6 fps, min 51.3).
  Steady ~59.8 is **not locked 60** and the run used the test-only 24× clock.
  The pre-branding merged binary's own quick fullscreen run (row above) confirms the path is
  still active: hardware 3840×2160, scale 0.500→0.471→0.341→0.318, Gathering
  9 windows mean 60.0, Burning 17 windows mean 59.82 fps min 57.4 at
  1222×688 internal, BurnedOut 4 windows mean 60.0; warm-up 17.5 fps and
  ReadyToIgnite 52.0 fps remain honest sub-60 samples. Run-to-run scale/GPU
  values differ slightly from the branch sweep (0.318 vs 0.310 final).
- **4K is softer than native.** Scaled-vs-native deterministic metrics from the
  branch: scale 0.5 PSNR 34.49 dB, SSIM 0.934, gradient-energy ratio 0.79;
  scale 0.3 PSNR 31.81 dB, SSIM 0.875, gradient-energy ratio 0.65. HUD is
  native; fine wood-grain/char texture is visibly softer. No claim of native
  4K quality at 60 fps. Automatic scaling is selected by surface size, not GPU
  model; other GPUs, WARP and normal-speed multi-minute 4K were not validated.
- WARP is a compatibility path only: prior observations were about 0.2–3 fps
  and unsuitable for play. No new WARP or cross-GPU guarantee.
- Physics is always Jolt CPU. No GPU-compute runtime or driver is used, loaded,
  required or checked for. Development-stage labels and the removed
  GPU-compute runtime name are absent from runtime/docs; the merged exe scan
  found zero ASCII/UTF-16 occurrences.

## Known limitations

- **Prototype visual quality, not photorealistic acceptance.** Coal blocks are
  thicker affine wedge remnants with procedural crust/ash shading, not rounded
  or remeshed cinders. The physics curve legitimately changes deterministic
  pile poses, so before/after frames at one burn clock are not pixel-aligned.
  Integration runs are author-side checks, not independent Visual QA; review
  raw frames for tone/detail claims. Pixel clipping metrics are reported for
  the deterministic key set but do not replace viewing the captures.
- **Media is v0.3-native but limited.** The seven bundled screenshots are the
  release captures above (all with v0.3 HUD). The hero GIF is a short loop of
  consecutive deterministic burning frames from the final v0.3 exe, cropped to
  the firebox (no HUD/audio/gameplay storyboard); it is native 1600×900
  offscreen footage, not adaptive-4K/live capture. See `reports/stage12-final/HERO.md`.
- **Version labels.** The in-app HUD caption, title prefix, window class and
  `--help` are bumped to v0.3. Historical v0.2 notes/CHANGELOG entries and old
  evidence directories keep v0.2 names; the dedicated i18n E2E pixel pins were
  not regenerated for the new caption and that suite was not rerun. Active
  shell/live drivers were updated to expect `Firelight v0.3 |`.
- **Evidence coverage.** One RTX 3060 / driver 610.88 / 60 Hz host. WARP
  smoke, i18n E2E and a normal-speed 4K run were not rerun. Deterministic
  captures were at 1600×900 seed 7; other seeds/resolutions not covered.
- Unsigned hobby build: SmartScreen may warn. English/Russian UI only, no
  in-app language switch. Logs/`--help` stay English. Not safety software.
- Normal gameplay can occasionally leave a cold-restart throw outside the
  hearth; live E2E recovers with R and counts/tolerances remain as v0.2. See
  the live row above for this merge's actual retries/result.

See [README.md](README.md), [README.ru.md](README.ru.md), [CHANGELOG.md](CHANGELOG.md),
[I18N.md](I18N.md), [docs/TESTING.md](docs/TESTING.md) and
`reports/stage12-final/INTEGRATION-REPORT.md` for details and limits.
