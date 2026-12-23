# Changelog

All notable changes to Firelight are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and releases use
[Semantic Versioning](https://semver.org/) once the prototype matures.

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
  guides, setup/contribution rules, PR/issue templates, Apache-2.0 license,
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
