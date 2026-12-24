# Changelog

All notable changes to Firelight are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and releases use
[Semantic Versioning](https://semver.org/) once the prototype matures.

## [0.4] — 2026-12-24

v0.4 is the final integration of two branches on top of public v0.3 (main
`7869032`): **stage13-stability** (shared 32 s collapse waves, soft-ash contact
damping, fire-root emission budget) and **stage14-niche** (arched wood niche
replacing the cabinet, three timber shelves, six corbels, 12 spares on real
shelf colliders). No new renderer or physics backend was added; Jolt is still
CPU-only and the single exe still embeds 54 runtime files.

### Added
- **Arched wood niche** on the right wing of the fireplace wall: segmental arch
  (opening x 0.630…1.590 m, sill at the firebox floor, crown 0.580 m), dressed
  stone archivolt of 13 radial voussoirs and bed-jointed jamb stones, brick-lined
  back wall at z −0.520 m and barrel soffit, six carved limestone corbels.
- **Three thick timber shelves** (9 boards, kind 7; worn bevels, long and end
  grain) carrying **12 split spares in rows 5 / 4 / 3**. The Jolt static
  colliders are the three shelf slabs only: `rack_shelf` 1010 top 0.190 m
  (0.042 thick), `rack_tier1_shelf` 1015 top 0.3255 m, `rack_tier2_shelf`
  1016 top 0.4605 m (0.035 thick); the old cabinet side/back/front boards and
  legs were removed. Stored spares get a depth-based recess light attenuation;
  held/hearth/burning logs keep the original rig. Niche geometry is visual
  ray-march/SDF plus the shelf boxes, not a ray-traced room.
- **Shared collapse waves:** `SyncBurnShapes` rebuilds every burning log with a
  due stage in the same fixed step on each 32 s multiple of the global burn
  clock (`setLogBurn(..., applyWhileAwake=true)`); nothing is rebuilt between
  waves. Per-log mass-sized durations, heat, consumption deadlines and finish
  times are unchanged and still distinct. Consumed logs get their terminal
  stage-20 lump at the next wave; remaining lumps flush at the end of the fire.
- **Soft-ash contacts:** floor 1001 and hearth slab 1005 have restitution 0;
  after each step, active logs in real contact with them or with stage-18+ ash
  get upward normal velocity ×0.10, tangential ×0.80 and angular velocity ×0.70.
  Downward velocity, poses, mass, friction and Jolt's sleep rule are untouched.
- **Fire-root emission budget:** total root emission `Σ height×intensity` is
  capped by a per-session budget (falls with raw; rises at most
  `0.06×budget+4.0` units per combustion second for 6 s after ignite/rekindle,
  then `0.06×budget`/s). If raw exceeds it, root intensities are scaled
  uniformly; positions, seeds, heights and counts stay real-contact data.
- **Tests/evidence:** native checks `shared_collapse_waves_keep_logs_quiescent_between_waves_no_microtremble`,
  `soft_ash_landing_absorbs_rebound_and_settles_in_real_contact`,
  `fire_telemetry_does_not_flash_sustained_during_shared_collapse_waves`
  (suite now 100 checks); `tests/fire_wave_flash.py` 12-frame ROI image test;
  diagnostic-only `tests/rack_niche_probe.cpp`, `tests/rack_ray_probe.cpp`,
  `tests/hearth_probe.cpp`; niche test pins updated only where the shelf/log
  layout moved (top-row click pixels, settled rack poses, hero probe list).

### Changed
- **Soft-ash merge retune:** angular velocity retention 0.75 → 0.70. With the
  niche rack layout the 0.75 value let the third scripted throw roll hearth log
  14 to z = 0.161 m, outside the ignition zone (5 burning members, native
  64/100). At 0.70 all six logs ignite and the suite is 100/100 without any
  gate, tolerance or script change. Measured on the final exe: 99 rebuilds,
  101 wake bursts, awake fraction 1.24 %, quiescent 98.34 %, shortest quiet run
  31.03 s, zero wakes away from a wave, max awake step 3.47 mm / 8.08°,
  root-emission worst peak 1.11× / sustained 1.09×, soft-ash drop rebound
  0.306 mm.
- **Version/branding:** HUD caption `v0.4  ·  REALISTIC FIREPLACE`; window title
  prefix `Firelight v0.4 |`; window class `FirelightV04Game`; `--help` describes
  the v0.4 niche, waves, soft ash and fire budget. `tests/live_e2e.py` expects
  the v0.4 title prefix. `tests/shell_contract.py` pins the new pack hash and the
  new `burning-060` reference PNG.
- **Embedded pack:** 54 files, 94,661,426 payload bytes (+5,835 header/table),
  SHA-256 `fd732b75b00db0a0f5b8532ecb1120bf29998015a6d932736b09fc7992ea2600`.
  `env_render.hlsl` (83,984 B) and `firelight_render.hlsl` (81,673 B) are the
  two intentionally changed runtime shaders; `scripts/pack_assets.py` pins them.
  Final QA-driven cleanup: the one dev-stage token in the packed assets (a shelf
  comment in `env_render.hlsl` naming `stage4_physics.h`) was reworded to "the
  physics header" (+2 B, no code/instruction/pixel change); pack pins, payload,
  manifests and this changelog were updated and the tree rebuilt clean.
- **Documentation/media:** README EN/RU screenshot tables, alt text, captions,
  feature lists, tests, architecture and licence sections updated for v0.4;
  all README screenshots and `media/hero.gif` regenerated from the final v0.4
  exe (the hero is 12 real consecutive burning frames around 5:00, cropped to
  the firebox and resized to 960×540). `docs/ARCHITECTURE.md`, `docs/TESTING.md`
  and `AGENTS.md` updated for the niche, stability behaviour, pack hash and
  licence. Historical v0.1–v0.3 reports are untouched.

### Licence
- **Firelight original work is now source-available under the MIT + NO CLAUDE
  License (MITNC-1.0), SPDX `LicenseRef-MITNC-1.0` — not an OSI-approved
  open-source licence.** `LICENSE` is the official text from
  <https://github.com/the-shop/mitnc> with the copyright line
  `Copyright (c) 2026 artem-aliev`. README EN/RU badges and licence sections,
  `NOTICE`, `THIRD_PARTY_NOTICES.md`, `CONTRIBUTING.md` and `AGENTS.md` updated;
  the previous licence notices were removed from current project docs.
  Third-party components
  (Jolt Physics MIT, Poly Haven textures CC0, retained upstream sample-data
  notices) are unchanged and remain under their own licences.

### Verified on the final exe (reference host: Windows, RTX 3060 12 GB, driver 610.88, MSVC 14.33)
- Clean build `build.ps1 -Clean` exit 0; exe 96,905,216 B, SHA-256
  `9EE9A0499BD55949107DE7BB9552CE09AD98A6E5BC0E593AAD6DE1FCE64C5BCB`.
- Native selftest: `RESULT pass=100 fail=0`, exit 0, four runs with byte-identical
  JSON (`D6C0C812…A85A1C`); runs 3/4 are on the final exe after the comment-only
  cleanup. `--diagnose` PASS with the final pack `fd732b75…` / 94,661,426 B;
  the pinned `burning-060` capture reproduced bit-identically
  (`a0973db0…5aa65`); `shell_contract.py --only headless --only capture` 7/7
  pass; raw scan of the exe for `stage` (ASCII and UTF-16LE, case-insensitive)
  = 0, `CUDA`/`cuda` = 0 (also `dev-stage`, `experiments/stage`, `EXPERIMENT_` = 0).
  The optional `tests/fire_wave_flash.py` 12-frame image tool (1280×720,
  `--lang ru`, wave 352 s) was run on the immediately preceding build
  `CDA44654…C37C4` (identical except the HLSL comment) and passes 28/29 gates:
  all real-pixel gates pass (no sustained surge, no visible dropout), but one
  telemetry gate fails — `telemetry_rootEmission_no_dropout` min/pre 0.429 < 0.60
  — because the merged pile's contact-root emission dims after the 352 s wave.
  The native all-wave fire gate (sustained-low allowed ≥0.30) passes 100/100; the
  stricter optional image tool exits 1 and is reported as an open finding, not
  hidden. Details in `reports/stage14-final/REPORT.md`.
- Live E2E `--lang ru`, 1440×810, seed 7, burn-scale 24: 46/46; full shell
  contract: 46/46; eight deterministic 1600×900 captures (empty, ready, burning
  300/480/600, refuel 620, rekindle 630, burned 950) with zero pixels at luma
  ≥240; perf profile exit 0 — all measured on the immediately preceding build
  `CDA44654…C37C4` and not rerun after the comment-only rebuild (timebox).
- Adaptive 4K is unchanged and was not re-profiled for v0.4; WARP smoke was not
  rerun for v0.4.

## [0.3] — 2026-12-24

The v0.3 release integrates two independent additions on top of v0.2, without a
new renderer or physics backend: **adaptive high-resolution rendering** and
**thicker late coals with a calmer hot-shot facade**. The runtime pack is still
54 files, now **94,644,724 payload bytes** (+5,835 header/table bytes; archive
94,650,559 bytes), pack SHA-256
`8278d9552dce8c7c1077792449b39121f5ee072987224a30b719c16e09b1f071`.
Only two shaders differ from the v0.2 inventory: `firelight_render.hlsl`
(78,249 B) and `env_render.hlsl` (70,706 B).

### Added

- **Adaptive high-resolution rendering for live 4K.** On live surfaces of at
  least 2560×1440 pixels the 3D passes render into a reduced internal target
  (depth, HDR scene/fire, bloom chain, viewports and `data.res` all follow it).
  A native-resolution `CompositeScalePS` resamples with hardware bilinear
  filtering, applies a bounded 5-tap unsharp mask on the scene only and reuses
  the same trim/highlight rolloff/tone map/vignette as the native composite;
  `CompositeTrimPS` evaluates the 20×11 emission trim once into a 1×1 R32_FLOAT
  target. HUD and output stay native. The original `CompositePS` path is
  untouched and remains the default for deterministic captures/F12 and surfaces
  below the threshold, including 1440×810 and 1920×1080.
- **GPU-work scale controller and explicit test hooks.** `--render-scale
  fixed:F | dynamic[:MIN[:MAX]] | native`, `--render-sharpen F` (default 0.30;
  0 is pure bilinear). The controller evaluates in 0.5 s chunks, uses GPU work
  (total minus the composite interval) against a 12.5 ms target, starts at
  0.500 on 4K (0.85 on smaller forced-dynamic surfaces), may drop to the 0.25
  floor with a proportional reduction, and raises only slowly after six
  consecutive below-10 ms evaluations with a 4 s lockout. Every resize or
  fullscreen toggle re-evaluates the policy; `fixed:F` is the deterministic
  capture hook into the scaled composite, `dynamic` is live only.
- **Thicker, stubbier late coals.** The shared burn deformation in
  `stage4_physics.h/.cpp` keeps the axial curve `1 − 0.58k` and early radial
  curve `1 − 0.70k`, and adds a late `+0.26k²` recovery, `k = t^0.85`. Terminal
  axial×radial is 0.42×0.56 (was 0.42×0.30); terminal hull volume is ~3.48×
  larger, 0.1316 of pristine (was 0.0378). Jolt rebuilds its convex hull from
  the same scaled vertices and recomputes mass/inertia; this is not a
  renderer-only deformation. The morph stays affine: the blocks are thicker
  and shorter but not rounded or remeshed.
- **Ash-crusted cinder shading.** In `firelight_render.hlsl` the late-burn
  piece mix now uses isotropic cinder fields, two-octave crust plates with
  bump-driven normal relief, fly-ash powder strongest on cooling crust,
  mineral speckles and glowing windows/veins between plates. The old late wood
  grain and fibre-aligned char relief fade out. Emission multiplier
  0.66→0.80 and `pieceHot` floor 0.20→0.26 stay in the orange palette; a
  just-landed log resting on hot terminal embers gets a contact-only
  `+0.22·emberSeat·freshSeat` char blush.
- **Calmer facade and warmer ember pool.** `env_render.hlsl` desaturates
  `envBrick` by 15%, reduces bump 2.85→2.35, normal-map xy 1.12→0.98, crown/
  cavity contrast and AO, arris wear and opening roll, and tones down the
  exterior key and warm spills; the ash palette is darker/less cream and
  embers keep more glow at maturity. `final_renderer.cpp` makes the bounce
  lights less saturated and the ember-bed flux broader/stronger
  (`FB_EMBER_FLUX` 0.052→0.140, position y 0.078→0.092, radius 0.060→0.085).
  Flux is otherwise unchanged. The adaptive renderer state, retargeting and
  composite plumbing from the first feature are preserved alongside these
  colour changes.

### Changed

- **Native pins and tests for the coal curve.** `tests/session_selftest.cpp`
  updates the late-burn endpoint bounds and terminal pins to what the thicker
  curve now measures (terminal 0.42×0.56, volume 0.1317; volume fractions
  0.5464/0.3275/0.2179/0.1456/0.1316 at t=0.25/0.50/0.75/0.95/1.00;
  collider/render envelope delta ≤0.0007 m). Jitter, wake, support and staged
  rebuild gates are not loosened. Check count stays **98**.
- **Packer and contract pins.** `scripts/pack_assets.py` pins the merged shader
  bytes; `tests/shell_contract.py` expects diagnose PASS with the v0.3 pack
  hash/payload and pins the merged 1600×900 seed-7 hardware capture. The
  inventory remains the v0.2 baseline with 52/54 matching files and two
  intentional diffs. `tests/live_e2e.py` checks the post-rekindle heated fresh
  members by actual F12 membership and birth clock rather than historical pick
  IDs, which can go stale after the test's own R recovery re-seats a log that
  rolled out of the hearth; the heating/old-ash assertions and physics gates
  are unchanged. `tests/perf_drive.py` and the upscale
  measurement tools/inspection helpers are included for reproducing the 4K
  evidence.
- **v0.3 runtime branding (release polish).** `src/final_game.cpp` now creates
  window class `FirelightV03Game` with title prefix `Firelight v0.3 |`, and
  `--help` says `(v0.3: portable single-file build…)`; `src/final_hud.cpp`
  renders `v0.3  ·  REALISTIC FIREPLACE`. `tests/live_e2e.py` expects the new
  title prefix and `tools/shell_probe.py` classifies the game window with the
  new prefix. The runtime pack is byte-identical to the earlier merged build
  (same SHA/payload), but the rebuilt exe is a distinct binary before/after
  branding. `tests/shell_contract.py` now also pins the final v0.3-branded
  `burning-060` capture (`7b05fe62…00121`, 2,417,877 B). See `RELEASE.md` for
  the final exe hash and exact-exe tests.
- **Bundled documentation media refreshed from real v0.3 output.**
  `media/screenshots/` now contains seven unretouched 1600×900 seed-7
  captures from the final v0.3 exe: `01-ready`, `02-burning-300`,
  `03-burning-480`, `04-burning-600`, `05-refuel-620`, `06-rekindle-630`,
  `07-burned-950`. Old v0.1 screenshots are removed. Relative to the earlier
  merged captures every pixel is identical except a 5×9 px, 31-pixel version
  digit in the HUD caption. `media/hero.gif` is replaced with a new 12-frame,
  1-second, 12 fps loop at 960×540 built only from 12 real consecutive
  deterministic burning frames (5 fixed steps apart) from the final v0.3 exe,
  cropped to the firebox; it shows the v0.3 facade/cinders rather than old
  v0.1-era footage. Provenance/hashes: `reports/stage12-final/HERO.md` and
  `CAPTURES-RELEASE.md`. These remain author-side media checks, not
  independent Visual QA.

### Known limits

- **Adaptive 4K is softer, not native.** In the branch's measured RTX 3060 run
  at 3840×2160, Gathering held 60.0 fps at scale 0.500, Burning settled at
  scale 0.310 (1192×670 internal, about 3.2× upscale) and averaged 59.76 fps
  across 17 two-second windows (min 56.1). The first post-launch window was a
  warm-up hitch (13.9 fps) and ignition had real dips (ReadyToIgnite min
  51.3 fps); steady ~60 is not a locked-60 guarantee. Against native 4K:
  scale 0.5 PSNR 34.49 dB / SSIM 0.934 / gradient-energy ratio 0.79; scale
  0.3 PSNR 31.81 dB / SSIM 0.875 / gradient-energy ratio 0.65. Fine grain and
  char detail are visibly softer. All 4K profiles used the test-only
  `FIRELIGHT_BURN_SCALE=24`; WARP and normal-speed multi-minute 4K were not
  tested. The controller is enabled by surface size, not by GPU model.
  **Merged-build quick hardware profile:** on the same RTX 3060 at real
  fullscreen 3840×2160 the merged exe still auto-switched
  0.500→0.471→0.341→0.318 (1222×688 internal), Gathering 9 windows mean
  60.0 fps, Burning 17 windows mean 59.82 fps min 57.4 (first window) at
  0.318, BurnedOut 4 windows mean 60.0; warm-up 17.5 fps and ReadyToIgnite
  52.0 fps remain sub-60. See `reports/stage12-final/adaptive-4k-summary.json`.
- **Coal shape is a thicker affine wedge, not a rounded/remeshed cinder.**
  Physics-coupled bulk changes the deterministic pile pose, so before/after
  captures at the same clock are not pixel-aligned. Shading/ash carry much of
  the cinder read; no new colliders or vertex remesh were added.
- **Evidence is one RTX 3060 / driver 610.88 host.** 1440×810 live stays
  native; the merged build's own test/capture results live in
  `reports/stage12-final/`. WARP smoke and i18n E2E were not rerun for this
  release. The localisation catalogue and selection logic are unchanged, but
  the visible brand caption and title now say v0.3, so the dedicated v0.2 i18n
  pixel evidence is historical and was not promoted to a v0.3 pass.

## [0.2] — 2026-12-23

The v0.2 release adds the shell, gameplay, mass-sized burn timing, localisation and
the floor/ash environment pass. All six runtime HLSL sources had their
development-stage comments stripped (rendered fire/char code unchanged);
`env_render.hlsl` additionally carries the floor/ash/rack-bay pass (see below).
The embedded pack is now 54 files, 94,635,140 payload bytes, pack SHA-256
`7ee4778f3d55970d96b4ef4ae7acaa3a0860bfac4c9df0e500625e23ba6b5a08`.


### Added

- **Worn flagstone floor, grounded rear rack and layered ash bed.** `src/env_render.hlsl` gains a hand-laid worn flagstone room floor with bevels, dark packed-dirt joints and contact occlusion; a shallow brick-lined firewood bay behind the lower rack half lets all four rack feet stand on visible floor (the rear two no longer float above the old facade plane); sooted firebox flags; and a layered grey ash bed with cell-based charcoal crumbs, powder grain and damp variation. Visual ray-march only: no Jolt collider, rack/log pose, gameplay, camera, smoke, fire, light or HUD code changed.
- **Language detection at start.** `--lang auto|ru|en` (default `auto`) and the
  QA/test override `FIRELIGHT_LANG=ru|en` select one UI language for the whole
  process. `auto` follows the Windows user UI language: Russian when
  `GetUserDefaultUILanguage`'s primary language is `LANG_RUSSIAN` or a
  `GetUserPreferredUILanguages` tag has primary subtag `ru`; every other
  language selects English. The selection and its evidence are logged as
  `lang: selected=<ru|en> (Windows UI language 0x<LANGID> <locale>; preferred:
  <list>)`, with an `; override --lang …` / `; override FIRELIGHT_LANG=…`
  suffix when the CLI or env won.
- **Complete English/Russian UI catalogue** (`src/i18n_strings.inc`, 116
  entries): splash title, brand line, headline, taglines, three-step card,
  advice and footer keys; every HUD status, counter, hint, held/hover tag and
  software-rendering notice; every splash progress status and detail
  (verification, extraction, texture/model loading, all 14 shader job labels,
  settle, ready) and every startup error dialog. English text fits the existing
  auto-sized HUD boxes and the splash card; Russian output is pixel-identical
  to the accepted v0.2 captures for the checked states.
- **Tests/evidence.** Seven pure language/catalogue checks in the native
  selftest; `tests/i18n_e2e.py` (language log contract, ru/en offscreen captures
  with auto/env parity, real cold-cache splash previews in both languages, real
  windowed hover F12 captures). `tests/live_e2e.py`, `tests/shell_contract.py`
  and `tools/shell_probe.py` pass an explicit `--lang ru` where the accepted
  Russian expectations/references are checked.

### Notes

- Developer diagnostics, `--help` usage, log lines and the technical detail in
  `assets.failureReason` stay English; the main window's ASCII telemetry title
  (`asleep=15/15`, `placed=…`) is unchanged.

### Added

- **Early startup splash.** A separate lightweight Win32/GDI splash window
  appears before the embedded archive is checked, before D3D11 initialises, and
  before HLSL is compiled. It reports real milestones, a progress bar and short
  tips, paints from a cached static layer, and is closed before the game window
  is shown. HLSL compilation runs on one worker thread while the splash message
  loop stays responsive. Headless modes (`--capture`, `--diagnose`,
  `--jitter-audit`, `--help`) and `--no-splash` never create the splash.
- **Borderless-fullscreen shell.** The interactive default is a borderless
  `WS_POPUP` window on the primary monitor (not topmost). `F11` and
  `Alt+Enter` toggle to a normal resizable window and back, preserving its
  rectangle. New `--windowed [WxH]`, `--fullscreen` and `--no-splash` switches;
  `--width/--height` still fix the capture size and select the windowed client
  in the live GUI.
- **Point-select and hover highlight.** Any free rack log can be chosen by
  pointing at its live Jolt convex hull: `GameSession::SpareAtRay()` /
  `TryPickAtRay()` raycast the same hulls the renderer draws, and the HUD draws
  a warm seam plus a `ВЗЯТЬ ПОЛЕНО #id` tag over the hovered spare. Clicking
  ash, a burning member or empty space picks nothing. During Burning/BurnedOut,
  moving the pointer toward the cropped rack sliver switches the live framing
  to the wide view (rack focus) so every spare is reachable.
- **R reloads the right-hand rack, not the world.** `GameSession::RefillRack()`
  re-seats free rack-origin logs and recycles consumed rack-origin logs into
  pristine full-size spares (coldest ash first) until 12 are back. Burning
  logs, hearth logs, the held log, ember heat, the combustion clock, phase and
  the Jolt step counter are unchanged. `RefillReport` gives the exact counts.
- **Cold-hearth restart for indefinite play.** With three fresh settled logs in
  the hearth, `BurnedOut` reopens `ReadyToIgnite`; ignition enrolls only fresh
  logs at the current clock and never resets or resurrects consumed ash.
- **Mass-sized per-log burn.** Each log's full-burn duration is fixed at
  enrollment:
  `duration = clamp(600 s · (pristine Jolt hull mass / 0.80 kg)^0.60, 240 s, 960 s)`.
  The 0.80 kg reference piece burns exactly 600 s; the 15 shipped logs span
  about 364.2 s (kindling) to 823.6 s (half-split birch). Logs finish one by
  one, at their own `bornAt + duration` horizons (`FuelEndTime()` is their
  maximum). No artificial one-rebuild-per-step serialization is applied.
- New tests: native suite 70 → **98 checks** (per-log duration mapping/table,
  finish order, refuel/rekindle horizons, R refill topology, point-select on
  live hulls, five consecutive batches on one world); live E2E 31 → **46
  checks** (point-select, rack focus, R refill, cold restart, R while burning);
  +7 language/catalogue checks (selection precedence, Windows UI classification,
  116-string catalogue, language switching). Shell contract 45 → **46 checks**
  (adds `default_language_selected_ru_logged`); i18n E2E covers lang/captures/
  splash/hover in RU and EN.

### Changed

- Main title and window title are now `Firelight v0.2` / `Firelight`; the HUD
  caption reads `v0.2 · REALISTIC FIREPLACE`. Help text and test messages use
  release wording instead of development labels.
- Test harness drivers start the live GUI with an explicit `--windowed WxH`
  because the interactive default is now borderless fullscreen.
- The build drops its large intermediate resource objects after linking; the
  embedded pack and resulting exe are unchanged by this housekeeping.
- Native tests run on CPU only with no window and no asset extraction; the
  hardware live E2E accelerates only the combustion clock
  (`FIRELIGHT_BURN_SCALE=24`, physics dt stays 1/60 s).
- The live E2E driver now asks for an unused spare on every hero-framed pick
  (projecting canonical spare centres through the wide camera replica; `avoid`
  set) and parks the real cursor outside the explicit `--windowed 1440x810`
  client after attach, so foreground focus cannot inject a stray real
  WM_MOUSEMOVE over the posted-input sequence. Measured point-select coverage
  on the final exe: ids [1,2,3,4,5,10,11,12], 8 distinct / 7 non-default
  (threshold unchanged at >=6 / >=5). A cold-restart throw that comes to rest
  outside the hearth is recovered with R (fresh logs outside the hearth are
  re-seated, nothing reset) and retried without adding a named check; the
  final run needed no retry (attempts 1,2,3).

### Fixed

- Consumed logs are terminal during re-ignition: `TryIgnite()` skips ash and
  burning members and no longer zeroes the world clock or thermal state.
- A fire no longer freezes permanently in `BurnedOut` once the embers get cold,
  as long as a fresh pile can be laid and ignited.
- **Rack focus/hover during Burning is reliable.** Entering rack-focus now uses
  a broad right-edge band (x>=980 of 1600, y 150..820) with a wider hysteresis
  zone (x>=880, y 100..850); the physical-cursor-outside check only clears
  hover/focus after a 0.75 s gap without mouse messages, so posted pointer
  sweeps are not cancelled between samples. Holding, leaving the window or the
  phase ending still resets focus.
- **Foreground handoff after the splash.** The process calls
  AllowSetForegroundWindow before the splash closes, then ShowWindow /
  BringWindowToTop / SetForegroundWindow / SetActiveWindow / SetFocus with
  AttachThreadInput (plus ALT-unlock, momentary topmost-flip and
  SwitchToThisWindow fallbacks, restoring topmost=0); it re-asserts once from a
  posted startup message and after the first presented frame. Shell contract
  verifies the default no-arg game is a 3840x2160 borderless popup and
  GetForegroundWindow() equals its hwnd (title `Firelight v0.2 | ...`).
- **No development-stage labels left in the raw exe.** The six runtime HLSL
  comments were rewritten, the internal `stage4` namespace became `world`, and
  the remaining runtime stage-named log/env strings were renamed; an ASCII
  scan of the final exe finds 0 occurrences of `stage` (case-insensitive) and
  0 of the removed GPU-compute runtime name.

### Known limits

- Visuals are a stylised real-time prototype, not photorealistic or path
  traced. The interface supports English and Russian only; logs and `--help`
  stay English.
- **Native 3840×2160 does not hold 60 fps on the reference RTX 3060 12 GB.**
  Measured with vsync: Gathering/idle 26.2–28.8 fps, full Burning mean 18.8 fps
  over 16 two-second windows (minimum 11.8 fps at peak fire, up to ~29.6 fps as
  it decays), BurnedOut 29.9–30.0 fps. An experimental adaptive-resolution
  prototype reached 60 fps only at a 0.42 scale floor with no headroom and did
  not validate burning/parity, so it was not promoted. v0.2 contains no 4K60 or
  adaptive-resolution mode; prefer a 1440-class resolution or a faster GPU.
  See `reports/stage11-perf/STAGE11-PERF-REPORT.md`.
- The floor/ash pass was ported from the branch snapshot and its functional env
  code is unchanged; native/live/i18n/shell tests were run on the merged final exe.
- The burn-duration law is a documented engineering heuristic, not measured
  combustion kinetics. Burn deformation is a deterministic shrink-to-lump with
  one convex body per log; it is not a fracture or chemistry solver.
- Mass-sized collapse produces more wake bursts and awake time than the old
  shared 600 s wave while holding peak single-step displacement below 7.5 mm
  and rotation below 40 degrees in the native audit. That trade-off is
  reported, not hidden.
- Because colliders contract, the pile may slide or roll during the burn; a
  late refuel can come to rest on the slab next to tiny lumps. This is real
  support by visible geometry, not a floating log.
- WARP software rendering is far slower than hardware D3D11 and is not suitable
  for smooth interactive play; no 60 fps WARP claim is made. The merged v0.2
  build's WARP smoke test was not rerun.
- Validated hardware is one RTX 3060 12 GB machine. Integrated GPUs were not
  tested and may be slow; other discrete GPUs were not validated. A comparable
  discrete Direct3D 11 GPU is recommended for 1080p play, not a guaranteed
  minimum specification.
- The executable is unsigned. Windows SmartScreen may warn on first launch.
- Physics is always Jolt on the CPU. No GPU compute runtime is used, loaded,
  required, or checked for by Firelight.

## [0.1] — 2026-12-22

First public prototype release, **v0.1 “Rekindle”**. Windows x64 single
executable; no installer. Source and release asset are provided separately.

### Added

- Native real-time fireplace built with C++20, Direct3D 11, HLSL, and Jolt
  Physics v5.3.0 on the CPU.
- Interactive pick / aim / throw / ignite loop with twelve spare split logs on a
  three-dimensional rack, three logs settling in the hearth, four split-wood
  mesh variants, real convex-hull collisions, gravity, friction, and sleep.
- Ten-minute (600 s) combustion horizon per batch with refuelling: burning
  logs can be fed from the rack, each newly burning spare contributes its own
  600 s horizon, consumed logs remain as ember/ash material, and warm embers
  can be rekindled. `R` resets the world (in v0.1).
- Deterministic offscreen captures (`--capture`, `--state`, fixed-step clock,
  seeded scene) and a posted-Win32-message live E2E suite.
- **Collider-synchronized burn deformation:** `World::setLogBurn` rebuilds each
  burning log's `ConvexHullShape` from the rendered mesh's own vertices with
  the same axial/radial affine scales the vertex shader uses. Mass and inertia
  follow the remaining hull. Flames, sparks, hot-top lights, and heat input use
  Jolt contacts and effective log dimensions rather than a visual-only shrink.
  At consumption a log leaves a low dynamic coal-lump hull (42% length, 30%
  radius, about 3.8% volume) instead of a full-size ghost.
- Progressive loss of elasticity in burning wood, with anchored ash clods
  fusing into a static bed until the next staged rebuild; contact-hotness-
  driven anisotropic charring; aligned masonry courses with bevel/AO shading;
  chamfered dark-walnut rack boards with posts, rails, cleats and pegs.
- Truthful HUD counts for logs physically remaining in the rack and logs in the
  firebox (burning + consumed), replacing count formulas that drifted when the
  pile slumped.
- Portable single-executable packaging: 54 runtime files (6 HLSL sources, 17
  splitwood files, 31 log_model files; 94,614,439 payload bytes) are packed
  into one checksum-verified RCDATA archive. First launch verifies and unpacks
  it to `%LOCALAPPDATA%\Firelight\cache\<pack-hash>` (temporary fallback);
  nothing is written beside the executable.
- Hardware D3D11 renderer with automatic WARP software fallback and explicit
  `--software-render` / `--diagnose` switches. Jolt on the CPU is always the
  physics backend; the static backend policy reports no GPU physics or
  GPU-compute runtime.
- Native session selftest with 70 checks, including hull-vs-rendered envelope
  agreement, volume/mass fractions, deterministic rebuilds, mid-burn support on
  remaining logs, and late-burn support on the hearth slab.
- Public documentation: English and Russian READMEs, architecture and testing
  guides, setup/contribution rules, PR/issue templates, source-available licence terms,
  Jolt MIT notice, Poly Haven CC0 credits, and real-capture hero/screenshots.
  Both READMEs include a **GPU requirements for good performance** section:
  hardware Direct3D 11 Feature Level 11.0 is strongly recommended; the
  validated RTX 3060 12 GB reference host measured about 59–60 FPS during
  cooling/burning at 1440×810 with vsync; WARP starts without a GPU but only
  reached about 0.2–3 FPS and is not suitable for play. No universal minimum
  FPS is claimed.

### Known limits (v0.1)

- Visuals are a stylised real-time prototype, not photorealistic or path
  traced. The HUD text is Russian only.
- Burn deformation is a deterministic heuristic shrink-to-lump with one convex
  body per log; it is not a fracture, fragmentation, or combustion-chemistry
  solver.
- WARP software rendering is far slower than hardware D3D11 and is not suitable
  for smooth interactive play; no 60 fps WARP claim is made.
- Validated hardware is one RTX 3060 12 GB machine. The executable is unsigned.

[0.2]: https://github.com/artem-aliev/fireplace/releases/tag/v0.2
[0.1]: https://github.com/artem-aliev/fireplace/releases/tag/v0.1
