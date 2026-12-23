# Firelight

**A real-time fireplace for Windows: split logs, Jolt Physics, procedural fire, and a ten-minute burn to embers.**

[English](README.md) | [Русский](README.ru.md)

[![License: Apache 2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Platform: Windows x64](https://img.shields.io/badge/platform-Windows%20x64-0078D4.svg)](#windows-requirements)
[![Status: v0.1 prototype](https://img.shields.io/badge/status-v0.1%20prototype-orange.svg)](#prototype-status)

![Firelight mid-burn hero shot: bright flames over glowing, charred split logs inside the brick firebox](media/hero.gif)

*A real 2.5-second loop from the middle of the burn (burn clock ≈4:40–4:42), rendered by the shipped v0.1 executable on hardware D3D11 with seed 7. The 30 frames are separate deterministic offscreen captures at 1600×900 (state `burning`), exactly five fixed 1/60 s physics steps (1/12 s) apart, so the flame advances at real-time speed. For this hero shot each frame is cropped to the 1280×720 firebox (the HUD and log rack fall outside the crop), resized to 960×540 and encoded for an average of 12 fps (2.5 s per loop); the short loop is intentional. Every GIF frame comes from one real rendered frame — only cropping, resizing, palette quantisation and looping are editorial; there is no storyboard, mockup, frame blending or interpolation.*

## What is Firelight?

Firelight is a native Windows desktop toy and a graphics/physics engineering playground. You pick split logs from a wooden rack, aim them in 3D, throw them into a brick firebox, and light a fire that actually has to be fed. The prototype focuses on the feel of a living fire: contact-rooted flames, embers, charring wood, warm light on the brickwork, and logs that physically shrink as they burn.

It is built as one portable executable from **C++20, Direct3D 11, HLSL, and Jolt Physics v5.3.0**. The fire runs in real time on a Windows GPU; the physics is always Jolt on the CPU. There is no game engine, installer, account, or online service.

### Prototype status

**v0.1 — Stage VIII “Rekindle” — is a playable prototype, not a finished photorealistic fireplace.** The full game loop works and is tested: pick, aim, throw, collide, ignite, burn, refuel, rekindle, reset. The visuals are a carefully layered procedural approximation with scanned-material detail, not a path-traced or film-grade simulation. In particular:

- **Shrink-to-lump, not fracture.** Each burning log stays one convex rigid body. Its mesh and Jolt hull shrink together along a deterministic affine curve (`World::burnDeformFor`) and end as a small charred lump (about 42% of its length and 30% of its radius, ~3.8% of its volume). The late ember bed reads as low charcoal remnants, not thousands of loose fragments or a soft ash mound.
- **The burn curve is a heuristic**, keyed to per-log burn progress. Mass follows the remaining hull volume at constant density. It is not a combustion-chemistry or fracture solver.
- **The pile can move as it should.** Because colliders genuinely contract, logs may slide or roll as the pile settles. In some late-burn tests a new log lands on the hearth slab right next to the tiny coal lumps rather than balancing on them. That is real contact with what is visible, not a hover over an invisible full-size hull.
- **The v0.1 in-game HUD is in Russian.** This README and the code comments are available in English; the controls below are translated.
- **WARP is a compatibility path, not a smooth gameplay guarantee.** See [rendering and hardware](#rendering-physics-and-hardware). This is also an unsigned hobby build; Windows SmartScreen may warn.
- **Not safety software.** Firelight is an entertainment prototype and says nothing about how to operate a real fireplace.

## Screenshots

All screenshots below are unretouched 1600×900 deterministic captures from the same v0.1 executable (hardware D3D11, seed 7). They show the real renderer and real in-game HUD.

| Ready to ignite | Burning, 70 s |
|---|---|
| [![Six split logs arranged in the hearth, ready to ignite](media/screenshots/01-ready.png)](media/screenshots/01-ready.png) | [![Bright flames rising from split logs after seventy seconds](media/screenshots/02-burning-070.png)](media/screenshots/02-burning-070.png) |
| **Burning, 5:04** | **Burning, 9:00 — visibly shrunk** |
| [![Logs at mid-burn with bright flames and glowing contacts](media/screenshots/03-burning-304.png)](media/screenshots/03-burning-304.png) | [![Late burn: low glowing remnants and embers on the hearth](media/screenshots/04-burning-540.png)](media/screenshots/04-burning-540.png) |
| **Burned out, 10:00** | **Refueled at 9:00, still burning at 10:20** |
| [![Burned-out hearth with warm embers and small charcoal lumps](media/screenshots/05-burned-600.png)](media/screenshots/05-burned-600.png) | [![A fresh log on the embers keeps the fire alive past the original deadline](media/screenshots/06-refuel-620.png)](media/screenshots/06-refuel-620.png) |

More: [a fifth refuel at 10:00](media/screenshots/07-multi-refuel-600.png) from the `refuelmulti` capture sequence. Higher-resolution originals live in [`media/screenshots/`](media/screenshots/).

## Features

- **Believable ten-minute fire lifecycle** — add three spare logs to the three already in the hearth, ignite, watch the batch burn down over a 600-second combustion clock, refuel while burning, and rekindle a warm ember bed. The burn clock continues across refuels; it does not restart.
- **Real 3D interaction** — four split-wood mesh variants, a 3D rack, mouse picking and carrying, arrow-key yaw/pitch aiming, a real throw velocity and tumble, Jolt contacts, gravity, and sleep.
- **Physics and visuals share one deformation** — `World::setLogBurn` rebuilds each log's `ConvexHullShape` with the same axial/radial scales the vertex shader applies to its mesh. Consumed logs keep only a low coal-lump hull. The collision envelope tracks the rendered hull to sub-millimetre tolerance in the native tests.
- **Fire follows physical contact** — heat input, flame roots, sparks, and hot-surface lighting are fed from real Jolt contact points and effective log dimensions rather than leftover visual placeholders.
- **Layered real-time rendering** — HLSL fire and environment shaders, displaced/charred material detail, ash and ember fissures, sparks, warm dynamic lights, and a GDI+ HUD. Materials include CC0 scanned PBR maps from Poly Haven.
- **Portable single executable** — all 54 runtime shaders, meshes, and textures are packed into `Firelight.exe` as one verified RCDATA archive. No DLLs or asset folder need to accompany it. The executable is self-contained; on first launch it verifies and unpacks the pack into a local cache (details below).
- **Honest backends** — hardware D3D11 first, automatic Microsoft WARP software fallback, and Jolt CPU physics always. CUDA is not used or checked for.

## Controls and game loop

The game opens with **three logs settling in the hearth and twelve spares on the right-hand rack**. Throw three spares into the hearth and wait for them to settle; that unlocks `ReadyToIgnite`. You then have six logs burning together.

| Action | Input |
|---|---|
| Pick a spare log | **Left-click** the right-hand rack |
| Move the held log | Move the **mouse** over the hold plane |
| Rotate in yaw / tilt in pitch | **← / →** and **↑ / ↓** — 8° per press, pitch clamped to ±65° |
| Throw the held log | **Left-click**, **Space**, or **Enter** |
| Put the held log down gently | **Right-click** while holding |
| Ignite | When three thrown spares are settled: **Space**, **Enter**, or **left-click** outside the rack |
| Refuel while burning | Pick another spare from the rack and throw it into the hearth |
| Rekindle after burnout | Throw a fresh log onto a still-warm ember bed |
| Reset to a clean hearth | **R** |
| Save a screenshot | **F12** (default is `<asset cache>/captures/f12.png`; set `--f12 <path>` for a known location) |
| Quit | **Esc** |

**How burning works**

- The initial six-log batch has a **600-second combustion clock** (ten minutes). Each newly burning spare contributes its own 600-second horizon, so a log added at 9:00 moves the deadline from 10:00 to 19:00.
- A log is consumed at the end of its own burn. It becomes terminal ash/ember material: it never burns again, but its low collider remains in the physical world.
- When every log is consumed, the fire is `BurnedOut`. A warm ember bed can rekindle when touched by a fresh burning log; the combustion clock continues at its old value. Let the embers go cold and you need **R** for a new lighting.
- The simulation advances at a fixed 60 Hz step. `FIRELIGHT_BURN_SCALE` is a test-only clock accelerator; the normal game uses 1.0. There is no pause key in v0.1; the HUD is currently in Russian.
- Small-seed (±10°) pickup yaw variation and throw dither are deterministic for a given seed and input sequence. The simulation itself does not use wall-clock time.

## Download and quick start

**[Download Firelight v0.1 from GitHub Releases](https://github.com/artem-aliev/fireplace/releases/tag/v0.1)**

The release provides the standalone `Firelight.exe` for Windows x64 together with the license/notice files. The executable is deliberately **not committed to Git**; it is a release asset.

1. Open the [v0.1 release](https://github.com/artem-aliev/fireplace/releases/tag/v0.1) and download `Firelight.exe`.
2. Optionally verify its SHA-256. The release page lists the digest for that asset. In PowerShell:
   ```powershell
   Get-FileHash .\Firelight.exe -Algorithm SHA256
   ```
3. Run `Firelight.exe` from any folder.
4. **Unsigned-build note:** Firelight v0.1 has no Authenticode code-signing certificate. Windows SmartScreen may show “Windows protected your PC” or an unknown-publisher warning. Download only from the official release above, verify the published hash if you wish, and use **More info → Run anyway** only if you trust the release. A warning does not by itself mean the file is malware; it also does not prove safety. Antivirus false positives are possible for new unsigned executables.
5. Pick, aim, and throw three spares, then press **Space** to light the fire. **Esc** quits and **R** resets.

> **What gets written to disk?** On first run the executable verifies its embedded pack and extracts the 54 runtime files to `%LOCALAPPDATA%\Firelight\cache\<pack-hash>\` (a temporary fallback is used if `LOCALAPPDATA` is unavailable). It never writes assets beside the executable. You can remove the cache folder later to reclaim the ~95 MB; it will be recreated and checksum-verified on the next run. `F12` screenshots default to the cache's `captures` subfolder unless `--f12` is supplied.

## Windows requirements

- **OS:** 64-bit Windows 10 or Windows 11.
- **CPU:** x64 processor with AVX2. The bundled `Jolt.lib` is compiled with `JPH_USE_AVX2` (plus SSE4.1/4.2, AVX, F16C, LZCNT, TZCNT); this is not an ARM build.
- **Graphics:** Direct3D 11 on Windows with Feature Level 11.0 and Shader Model 5.0. A hardware GPU is strongly recommended for playable real-time performance; see [GPU requirements for good performance](#gpu-requirements-for-good-performance). Microsoft WARP software rendering is a slow compatibility fallback.
- **No CUDA requirement:** Firelight does not use CUDA. There is no CUDA runtime or driver requirement and no CUDA check; physics is always Jolt on the CPU.
- **Disk:** about 96 MB for the executable plus about 95 MB for its verified runtime cache on first run. The source checkout with assets and vendored Jolt is larger.
- **Input:** mouse and keyboard. A visible desktop session is needed for the interactive window and the input-driven E2E tests.
- **No installer and no bundled external DLLs.** Windows system libraries (D3D11, DXGI, D3DCompiler, WIC, GDI+, Win32) are used directly.

**Reference test host:** Windows on an NVIDIA GeForce RTX 3060 12 GB (driver 610.88), the only hardware configuration validated for v0.1. Measured results and recommendations follow.

### GPU requirements for good performance

**A hardware GPU is strongly recommended.** The renderer runs on Windows Direct3D 11 Feature Level 11.0 with Shader Model 5.0.

- **Validated hardware:** NVIDIA GeForce RTX 3060 12 GB on Windows (driver 610.88). In prior measured runs at 1440×810 with vsync, cooling and burning phases ran at about 59–60 FPS. That is one measured reference configuration, not a guaranteed minimum or a cross-GPU benchmark.
- **For 1080p play:** choose a discrete Direct3D 11 GPU of a comparable performance class to the RTX 3060 12 GB. Other GPUs and drivers were not validated for v0.1; no universal minimum-GPU or minimum-FPS claim is made.
- **Integrated GPUs:** untested; they may be much slower than the reference discrete GPU and are not recommended for smooth play.
- **WARP software fallback:** with no usable hardware device, Firelight starts on Microsoft WARP and renders the scene on the CPU. Prior measurements observed only about 0.2–3 FPS (including roughly 0.5 FPS while burning at 800×450 on the reference host). It is a compatibility and testing path, **not suitable for playing**.
- **Physics cost:** Jolt Physics 5.3.0 runs on the CPU at a fixed 60 Hz and is a tiny part of frame cost compared with rendering on the reference hardware. No GPU is used for physics.
- **CUDA is not used:** Firelight does not require or check for a CUDA runtime or driver, and it has no GPU physics backend. An NVIDIA GPU is not required; any suitable Direct3D 11 GPU is the target.

### Rendering, physics, and hardware

**Hardware D3D11 first.** By default Firelight tries a hardware D3D11 device. If no usable hardware device can be created it automatically falls back to Microsoft's **WARP** software rasterizer, which runs the same shaders on the CPU. You can force that path for testing with `--software-render` or `FIRELIGHT_FORCE_WARP=1`.

- **With a supported GPU:** the interactive game is intended to run in real time. The v0.1 reference hardware run passed all 31 interactive checks at 1440×810 with the burn clock accelerated 24× for the test; this is a functional check, not a normal-speed benchmark.
- **Without a GPU / on WARP:** the app still starts and renders, but **it is very slow**; see the measured WARP range above. The 18-check forced-WARP smoke passed only with longer timeouts and a reduced scope. WARP is useful for compatibility, CI-like offscreen checks, and development without a GPU, not for playing a smooth fireplace. No 60 fps WARP claim is made. Deterministic captures work on WARP but take much longer.
- **If both hardware and WARP device creation fail:** Firelight reports a D3D11 startup error and exits; Windows 10/11 with D3D11 normally provides WARP.

**CUDA is not used.** Physics is **always Jolt Physics 5.3.0 on the CPU**, in every build. There is no CUDA solver, CUDA renderer, or CUDA fallback. Firelight does not load or initialize a CUDA runtime or driver, and does not check whether CUDA is present. CUDA is not required.

## Build from source

### Prerequisites

- Windows 10/11 x64.
- **Visual Studio Build Tools 2022** (or a compatible Visual Studio 2022 installation) with the MSVC v143 x64 C++ toolchain and a Windows 10/11 SDK providing `rc.exe` and D3D headers/libs. `vswhere.exe` must be installed in its standard location.
- **Python 3.9+ (3.12 recommended)** for `scripts/pack_assets.py`. The build prefers `py -3.12`, then `python`/`python3`; the packer uses only the Python standard library. `Pillow` is only needed for optional media tooling such as `tools/make_gif.py`.
- Git is optional to build; you can download the source archive instead.

The static Jolt library `lib/Jolt.lib` and vendor headers are included in the repository. You do not need CMake or a separate Jolt build.

### Exact build command

From the repository root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Clean
```

`-Clean` removes `obj/` and rebuilds everything with the static CRT (`/MT`). Other switches are `-NoTests` (skip the native selftest executable) and `-TestsOnly` (build the tests without the game). The script uses the repository root regardless of your shell's previous directory and writes only `bin/` and `obj/` inside the checkout.

Expected outputs:

| Output | Purpose |
|---|---|
| `bin/Firelight.exe` | Standalone game executable, ~96.3 MB, embedded runtime pack |
| `bin/FirelightSessionTests.exe` | Native CPU deterministic physics/gameplay selftest, ~1.44 MB |
| `obj/assets.pak` | Generated 54-file embedded archive (intermediate) |
| `obj/embedded_pack_id.h`, `obj/embedded_assets.rc` | Generated pack hash header and Windows resource |
| `obj/generated/pack-manifest.json`, `obj/generated/embedded-files.txt` | Informational per-file hashes and counts |

The packer is deterministic. For v0.1 it must print `PACK_SHA256=17e751eed5348c2bcf2f0f1c40057af5e1bb338b5c6eeffa876f620f50f84f37` and pack 54 files / 94,597,933 payload bytes. `src/firelight_render.hlsl`, `src/log_burn_char.hlsl`, and `src/contact_fire.hlsl`, plus every runtime file's checksum, are pinned in [`artifacts/runtime-bundle.json`](artifacts/runtime-bundle.json) and checked by [`scripts/pack_assets.py`](scripts/pack_assets.py). Deliberate shader changes require updating both places. MSVC binaries are not claimed to be bit-for-bit reproducible across rebuilds: linker timestamps and compiler-generated anonymous-namespace RTTI tags can differ while the embedded pack, tests, and rendered PNG output remain identical.

### Tests

Run the native selftest first. It needs no GPU, window, or asset extraction:

```powershell
.\bin\FirelightSessionTests.exe --out qa-output\session-selftest.json
```

It prints per-check PASS/FAIL lines and a final `RESULT pass=70 fail=0`, writes JSON, and exits 0 only if every check passes. The v0.1 suite covers deterministic throwing, aim rotations, phase transitions, ten-minute burnout, refuel and rekindle timing, plus Stage VIII geometry/physics checks: hull and rendered-envelope agreement at 25/50/75/95/100% burn, volume/mass scaling, deterministic rebuilds, mid-burn support on remaining logs, and late-burn support on the slab instead of stale full-size hulls.

Interactive tests drive the **real window and real executable** through posted Win32 messages. Run them only in a normal visible Windows desktop session with `bin\Firelight.exe` built:

```powershell
py -3.12 tests\live_e2e.py
py -3.12 tests\warp_live_smoke.py
```

- `tests/live_e2e.py` defaults to 1440×810, seed 7, and `FIRELIGHT_BURN_SCALE=24`. It picks logs from the rack, aims with arrow keys, throws with mouse/keyboard messages, reads F12 screenshots and the executable's real Jolt-backed logs, and exercises ignite → burn → refuel → extended burnout → rekindle → reset. The recorded reference run passed **31/31** checks on hardware D3D11.
- `tests/warp_live_smoke.py` sets `FIRELIGHT_FORCE_WARP=1` and uses an 800×450 slow-software profile. It stops after the first burnout and reset; the reference run passed **18/18**. Expect software rendering to take minutes even at this reduced scope.
- Outputs default to ignored `qa-output/` (screenshots, JSON summaries, logs). Use `--help` on either script for options. Python needs only the standard library; `tools/proj.py` is the camera projection replica used to plan mouse coordinates.

**Deterministic captures** are the fastest way to check rendering without driving the window. Example from the repository root (the `cmd /c start ... /wait` wrapper makes PowerShell wait for the GUI-subsystem executable):

```powershell
New-Item -ItemType Directory -Force qa-output | Out-Null
cmd /c start "" /wait /b .\bin\Firelight.exe --capture qa-output\burning-304.png --state burning --burn-time 304 --width 1600 --height 900 --seed 7 --log qa-output\burning-304.log
Get-FileHash .\qa-output\burning-304.png -Algorithm SHA256
```

On the reference hardware build this frame is deterministic with SHA-256 `3b708f2aae546b932105abce82b680a90f47e38f6c2e591b84f9dec7d0428fea`. Exact hash equality is expected only for the same source, renderer, driver/backend, resolution, seed, and options; use pixel/visual comparison when any of those differ. `--diagnose --log <file>` verifies the embedded pack and reports active backends without initializing D3D.

**Capture states:** `empty`, `held`, `flight`, `ready`, `burning`, `burned`, `refuel`, `rekindle`, `refuelmulti`. Read [docs/TESTING.md](docs/TESTING.md) for the exact state semantics, all capture options (`--burn-time`, `--refuel-at`, `--aim-x/--aim-z`, `--aim-yaw/--aim-pitch`, `--flight-steps`), environment switches, and the evidence rules.

### Command line at a glance

| Option | Meaning |
|---|---|
| `--width N --height N` | Client/window size; offscreen capture accepts 320–3840 × 240–2160. Live default 1440×810. |
| `--seed F --exposure F --ember F --relief F` | Determinism seed and artistic controls. |
| `--log <file>` | Write diagnostics to a text file. Use it with `--help` or `--diagnose` because Firelight is a GUI-subsystem executable. |
| `--f12 <png>` | Path for F12 screenshots. |
| `--uncapped` | Live only: uncapped presentation instead of 60 Hz vsync. |
| `--software-render` | Force the D3D11 WARP software rasterizer. |
| `--diagnose` | Verify embedded assets, print the static CPU physics and hardware-first/WARP render policy, and exit without D3D initialization. |
| `--capture <png> --state <state>` | Render one deterministic frame offscreen to PNG. |
| `--burn-time T` | Combustion-clock target, 0–1800 seconds. |
| `--refuel-at T` | When to add the spare in `--state refuel` (default 540 s). |
| `--aim-x X --aim-z Z --aim-yaw DEG --aim-pitch DEG` | Scripted hold pose for `held`/`flight` captures. |
| `--flight-steps N` | Fixed steps after release for `--state flight` (default 5). |

Environment switches for tests: `FIRELIGHT_BURN_SCALE=<f>` accelerates only the combustion clock (physics remains fixed-step at 60 Hz); `FIRELIGHT_FORCE_WARP=1` forces WARP; `FIRELIGHT_SIMULATE_NO_GPU=1` exercises the automatic no-GPU fallback; `FIRELIGHT_CACHE_ROOT=<dir>` relocates the extraction cache; `FIRELIGHT_ASSET_DIR=<dir>` selects an explicit unpacked asset tree. Full details are in [docs/TESTING.md](docs/TESTING.md).

## Architecture

Firelight is intentionally a small native codebase rather than an engine integration. The main flow is:

```text
Win32 window / CLI / posted input
        │
        ▼
GameSession  (final_session.cpp)  ── 60 Hz fixed step, phase state, thermal model,
        │                               contact heat/root caches, flames, sparks, HUD state
        │  setLogBurn / burnDeformFor
        ▼
stage4::World  (stage4_physics.cpp) ── Jolt Physics v5.3.0 CPU, convex-hull logs,
        │                               rebuildable hulls, contacts, sleeps, tight bounds
        │  GameRenderState (same effective dimensions and contact roots)
        ▼
FinalRenderer  (final_renderer.cpp) ── D3D11 hardware or WARP, runtime-compiled HLSL,
        │                               PBR/char shading, flames, lighting, HUD composition
        ▼
Win32 swap chain / deterministic PNG capture
```

- **`src/final_game.cpp`** owns Win32 input, live timing, CLI parsing, deterministic capture states, and logging. **`src/final_session.*`** owns gameplay state and thermal/burn logic. **`src/stage4_physics.*`** owns the Jolt world and is the single source of truth for log poses, collider scale, contacts, and tight collider bounds.
- **`src/final_renderer.*`**, **`final_frame.h`**, and the HLSL files (`firelight_render.hlsl` and its includes) implement rendering. **`src/final_hud.*`** and `hud_overlay.hlsl` draw the cached GDI+ HUD overlay.
- **`src/embedded_assets.*`** verifies and unpacks the embedded RCDATA pack; **`src/backend_probe.*`** formats the static backend policy (Jolt CPU physics and hardware-first/WARP rendering) without probing hardware or drivers. **`src/splitwood_collision.h`** holds the extreme-vertex data used to derive each Jolt convex hull from the rendered mesh.
- **`scripts/pack_assets.py`** validates the runtime inventory, packs the 54 files deterministically, and generates the resource script and pack hash header. **`build.ps1`** drives the MSVC compile, resource compile, link, and native test build.
- **`lib/Jolt.lib`** is statically linked. **`vendor/JoltPhysics-5.3.0/`** carries the corresponding upstream source/license. All runtime asset bytes live in **`assets/`**.

Stage VIII's key invariant: **the shader must not deform a log independently of its collider.** `World::setLogBurn(id, t)` rebuilds the Jolt convex hull from the same mesh vertices using the same axial/radial scale and origin, updates mass/inertia, wakes touching bodies, and lets Jolt regenerate contacts. The renderer uses those effective dimensions. Flame roots, sparks, hot-top lights, and scorch kernels consume real contact data rather than a visual-only remap. When a log is consumed its hull stays as a low dynamic lump, so later logs collide with what is drawn.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for module responsibilities, data flow, and the geometry/physics coupling in more detail.

## Repository layout

```text
src/                  C++20 game, renderer, HUD, session, Jolt world, HLSL shaders
scripts/              pack_assets.py (deterministic embedded asset packer)
tests/                Native session selftest and real-window E2E/WARP smoke drivers
tools/                Camera projection helper (used by E2E) and real-frame GIF encoder
lib/                  Jolt.lib static library + its license
vendor/               Jolt Physics v5.3.0 upstream tree (MIT; sample licenses retained)
assets/               Runtime meshes/textures plus asset-generation scripts and provenance
artifacts/            Checked-in runtime-bundle inventory (not generated release output)
media/                hero.gif and selected real captures
docs/                 ARCHITECTURE.md, TESTING.md
.github/              PR/issue templates and optional Windows CI workflow
build.ps1             One-command MSVC build
```

`bin/`, `obj/`, `qa-output/`, `captures/`, and `reports/` are ignored and should never be committed. There are no prebuilt executables or QA dumps in Git history.

## Contributing — help make it more real

**Merge requests that measurably improve realism are very welcome.** Better char and ember materials, contact-grounded flames, ash/coal morphology, lighting, wood fracture, camera/workflow polish, and performance are all interesting. Small, scoped, evidence-backed changes are much easier to review than broad rewrites.

**Every pull/merge request MUST include a short GIF from the actual application showing the changed behavior.** It must be encoded from real captures or live frames produced by the build being proposed — no AI-generated frames, stock imagery, diagrams, mockups, or borrowed footage. Add a brief **before/after** comparison and at least one relevant metric (for example visual diff, frame timing, collider/render envelope error, contact gap, or file size). A fix for invisible-behavior bugs should still show the real visible effect when one exists, plus the test measurements; a pure docs change may state why no visual change applies.

Before opening a PR:

1. Keep the change focused; do not mix unrelated refactors, formatting churn, binary artifacts, or generated reports into a visual/physics fix.
2. Run `powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Clean` and the native selftest. Run the relevant live E2E or capture checks on real Windows hardware when behavior or visuals change.
3. Add a regression test when fixing a bug. Do not weaken or rewrite a test simply to make a failure pass; explain any threshold change with physical measurements.
4. Preserve the physics/visual invariant above. Never make a collider or flame root look right with a hidden visual-only offset; fix the shared source of truth and verify bounds/contacts.
5. Record the GIF using `tools/make_gif.py` (Pillow) or equivalent from untouched real frames; keep it short and include it in the PR body.
6. Update documentation, `CHANGELOG.md` when relevant, and any pinned asset hashes if you deliberately edited runtime files.
7. Confirm you have the right to license your contribution under Apache-2.0 and any new assets under compatible terms. Add attribution for new third-party assets to `THIRD_PARTY_NOTICES.md`.

See [CONTRIBUTING.md](CONTRIBUTING.md), the [PR template](.github/pull_request_template.md), and our working rules for human and AI contributors in [AGENTS.md](AGENTS.md). To report a bug or propose an idea, use the [issue templates](.github/ISSUE_TEMPLATE/).

## License

- **Firelight original code, shaders, generated assets, docs, and captured media:** [Apache License 2.0](LICENSE).
- **Jolt Physics v5.3.0:** MIT, Copyright 2021 Jorrit Rouwe. Full text in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [`vendor/JoltPhysics-5.3.0/LICENSE`](vendor/JoltPhysics-5.3.0/LICENSE).
- **Poly Haven textures:** CC0 1.0 Universal, with authors and source pages credited in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [`assets/log_model/sources.json`](assets/log_model/sources.json).

Copyright 2026 Artem Aliev (GitHub: [artem-aliev](https://github.com/artem-aliev)). See also [NOTICE](NOTICE).
