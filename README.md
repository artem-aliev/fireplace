# Firelight

**A real-time fireplace for Windows: split logs, Jolt Physics, procedural fire, and a mass-sized burn to embers.**

[English](README.md) | [Русский](README.ru.md)

[![License: Apache 2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Platform: Windows x64](https://img.shields.io/badge/platform-Windows%20x64-0078D4.svg)](#windows-requirements)
[![Status: v0.3 prototype](https://img.shields.io/badge/status-v0.3%20prototype-orange.svg)](#prototype-status)

![Firelight v0.3 mid-burn hero loop: warm flames over dark ash-crusted coals inside the brick firebox](media/hero.gif)

*Real unretouched v0.3 frames rendered by the v0.3 executable: 12 consecutive deterministic fixed-step burning samples around 5:00–5:01 (seed 7, 1600×900 hardware D3D11, native offscreen path), cropped to the firebox and resized to 960×540 for a 1-second, 12 fps loop. The short loop shows the calmer facade and thicker cinder look; it is not adaptive-4K footage and is not a gameplay storyboard. Provenance, source hashes and encoding steps are in `reports/stage12-final/HERO.md`.*

## What is Firelight?

Firelight is a native Windows desktop toy and a graphics/physics engineering playground. You point at a split log on the wooden rack, pick it up, aim it in 3D, throw it into a brick firebox, and light a fire that actually has to be fed. The prototype focuses on the feel of a living fire: contact-rooted flames, embers, charring wood, warm light on the brickwork, and logs that physically shrink as they burn.

It is built as one portable executable from **C++20, Direct3D 11, HLSL, and Jolt Physics v5.3.0**. The fire runs in real time on a Windows GPU; the physics is always Jolt on the CPU. There is no game engine, installer, account, or online service.

### Prototype status

**v0.3 is a playable prototype, not a finished photorealistic fireplace.** The full game loop works and is tested: pick (by pointing at a piece), aim, throw, collide, ignite, burn, refuel, rekindle, refill the rack, and keep playing indefinitely. The visuals are a carefully layered procedural approximation with scanned-material detail, not a path-traced or film-grade simulation. In particular:

- **Shrink-to-stubby-lump, not fracture or rounding.** Each burning log stays one convex rigid body. Its mesh and Jolt hull shrink together along a deterministic affine curve (`World::burnDeformFor`) and end as a thicker, stubbier charred block: about 42% of its length and 56% of its radius, ~13.2% of its volume (v0.2 stopped at 30% radius / ~3.8% volume). The 0.26·k² late radial recovery starts only after mid-burn, so the early and middle contact geometry is unchanged. The affine morph does not round off wedge corners or remesh the wood. The late bed is a pile of ash-crusted, dark cinder blocks with glowing windows, not thousands of loose fragments or soft rounded pebbles.
- **The burn-duration law is an engineering heuristic**, not a measured combustion-kinetics law. See [How burning works](#how-burning-works).
- **The pile can move as it should.** Because colliders genuinely contract, logs may slide or roll as the pile settles, and the bulkier late lumps settle into a different deterministic pose. A new log can land on the hearth slab next to the stubby coal blocks rather than balancing on them. That is real contact with what is visible, not a hover over an invisible full-size hull.
- **The interface speaks English and Russian.** One language is selected at startup: Russian when the Windows user UI language is Russian, otherwise English. `--lang ru|en|auto` (default `auto`) or `FIRELIGHT_LANG=ru|en` override it. The splash, HUD, progress messages and startup errors are localised (116 messages); logs, `--help` and CLI errors stay English. This README and the code comments are in English.
- **WARP is a compatibility path, not a smooth gameplay guarantee.** See [rendering and hardware](#rendering-physics-and-hardware). This is also an unsigned hobby build; Windows SmartScreen may warn.
- **Not safety software.** Firelight is an entertainment prototype and says nothing about how to operate a real fireplace.

## Screenshots

The checked-in captures below are **unretouched v0.3 release frames** from the branded v0.3 executable (hardware D3D11, 1600×900, seed 7, deterministic native offscreen path, no burn acceleration; rendered 2026-12-24). The Russian HUD shows `v0.3 · REALISTIC FIREPLACE`; the interface can be English or Russian. Exact source hashes, commands and clipping metrics are in `reports/stage12-final/CAPTURES-RELEASE.md`.

| Ready to ignite | Burning, 5:00 — bright flames |
|---|---|
| [![v0.3 ready hearth: calmer brick facade and cold split logs under the v0.3 caption](media/screenshots/01-ready.png)](media/screenshots/01-ready.png) | [![v0.3 at five minutes: bright warm flames over darker charred logs and calmer brickwork](media/screenshots/02-burning-300.png)](media/screenshots/02-burning-300.png) |
| **Burning, 8:00 — thicker crusted blocks** | **Burning, 10:00 — dim ember seams** |
| [![v0.3 at eight minutes: lower flame and dark cinder blocks with orange glowing seams](media/screenshots/03-burning-480.png)](media/screenshots/03-burning-480.png) | [![v0.3 at ten minutes: thick stubby ash-crusted cinder blocks with a few glowing orange windows](media/screenshots/04-burning-600.png)](media/screenshots/04-burning-600.png) |
| **Refuel, 10:20 — fresh log and tall flame** | **Rekindle, 13:12 — fresh log on hot embers** |
| [![v0.3 refuel: a tall fresh flame and a pale newly laid split log over dark glowing cinder blocks](media/screenshots/05-refuel-620.png)](media/screenshots/05-refuel-620.png) | [![v0.3 rekindle: a fresh pale log just landed on dim embers, charring at the contact seams](media/screenshots/06-rekindle-630.png)](media/screenshots/06-rekindle-630.png) |
| **Burned out / cooled, 13:11 HUD — thick cinder remnants** | |
| [![v0.3 burned heartbeat: dim grey ash-crusted stubby charcoal blocks with faint warm windows](media/screenshots/07-burned-950.png)](media/screenshots/07-burned-950.png) | |

The older v0.1 reference screenshots are no longer bundled. All seven v0.3 frames have zero pixels at luma ≥240 and are kept in the release verification bundle under `reports/stage12-final/captures-release/` as well as the documentation `media/` set.

## Features

- **Startup splash, early and honest.** A lightweight Win32/GDI splash window appears within a fraction of a second of process start — before the embedded archive is checked, before D3D11 initialises, before textures load and before HLSL is compiled. It shows real milestones, a progress bar and short tips. Headless modes never create it.
- **Borderless fullscreen by default.** The game starts as a `WS_POPUP` window covering the primary monitor (no title bar, not topmost). `F11` or `Alt+Enter` toggles between borderless fullscreen and a normal resizable window, preserving the window rectangle. After the splash closes, the game window takes the foreground and keyboard focus (explicit foreground handoff, re-asserted by a posted startup message and after the first presented frame), so a default launch runs borderless fullscreen and focused. `--windowed [WxH]` is an explicit test/debug mode that starts in a normal window; `--fullscreen` selects fullscreen explicitly; `--no-splash` skips the splash.
- **Worn flagstone floor, grounded rear rack and a real ash bed.** The room floor is a hand-laid worn flagstone bond with bevels, dark packed-dirt joints and contact occlusion under the rack and wall base. A shallow brick-lined firewood bay behind the lower rack half (visual ray-march only) lets all four rack feet stand on visible floor — the two rear feet no longer float above the old facade plane. Firebox flags are sooted, and the ash bed is layered grey ash with charcoal crumbs, powder grain and damp variation. Jolt colliders, rack/log poses, gameplay, camera and fire code are untouched.
- **Automatic English/Russian interface.** The splash title, headline, tips, footer keys, every progress milestone, every HUD status/count/hint/hold/hover tag, the WARP notice and all startup errors come from one 116-string catalogue. English text is shorter than the Russian reference. The catalogue, language selection and localised HUD logic are unchanged from v0.2; the shared brand caption now reads `v0.3 · REALISTIC FIREPLACE`. Switch with `--lang ru|en` or `FIRELIGHT_LANG`; the selection and its evidence are logged as `lang: selected=…`.
- **Thicker late coals, calmer facade.** The late-burn radial curve retains more bulk, so charcoal blocks are visibly chunkier. A crust/ash-powder/glowing-window cinder finish replaces the late wood-grain read; the exterior key, warm spill and brick bevel are less saturated and softer. A fresh log landing on hot embers gets a small char blush at the contact seams. This is shading plus a physics-coupled affine shape change, not new geometry: angles and ends stay wedge-like where the source mesh is, and a different burn clock now gives a slightly different deterministic pile pose.
- **Adaptive high-resolution rendering.** With no flags, a live window on a surface of at least 2560×1440 pixels (3.69 Mpx) renders the 3D scene at a reduced internal resolution, then uses hardware bilinear filtering with a light bounded sharpen to reach native output; HUD stays native. A GPU-work controller lowers scale when the frame is over budget and raises it slowly with hysteresis. On the reference RTX 3060 at 3840×2160 this reached scale 0.310 (1192×670 internal) during Burning, holding the steady states around 60 fps; it is **not native-4K quality**, and warm-up plus ignition still include sub-60 windows. 1440×810, 1920×1080, deterministic captures and F12 stay native unless a test explicitly passes `--render-scale fixed:F`. The scale controller is opt-in by surface size, not by GPU model; other GPUs were not validated.
- **Point-select any spare.** Hover a spare log on the right-hand rack and its live convex hull is highlighted with a warm seam and a tag; left-click takes exactly that piece, not a default top log. During Burning/BurnedOut the hero framing crops the rack to a right-edge sliver; reaching toward it with the pointer focuses the rack (wide framing) so every spare can be pointed at. A click on ash, a burning log or empty space never picks anything.
- **R reloads the rack, never the world.** R re-stacks untouched spares and revives consumed rack-origin logs as pristine, full-size spares (coldest ash first) until the rack holds 12 again. Burning logs, the combustion clock, ember heat, the log in hand, fresh logs already laid in the hearth, and the three hearth-origin logs are left exactly as they are. After the old ash is cold, lay three fresh logs in the hearth and ignite them again: the world clock keeps running.
- **Mass-sized burn, naturally desynchronised.** Each log's full-burn duration is fixed at enrollment from its own pristine Jolt hull mass: `duration = clamp(600 s · (mass / 0.80 kg)^0.60, 240 s, 960 s)`. The shipped 15 logs span about **364 s (kindling) to 824 s (half-split birch)** and finish one by one. There is no artificial rebuild serialisation.
- **Physics and visuals share one deformation** — `World::setLogBurn` rebuilds each log's `ConvexHullShape` with the same axial/radial scales the vertex shader applies to its mesh, including the late radial recovery (`1 − 0.70k + 0.26k²`, terminal 0.56). Consumed logs keep a low but chunkier coal-lump hull, and mass/inertia are recomputed from that hull. The collision envelope tracks the rendered hull to sub-millimetre tolerance in the native tests; v0.3 keeps the geometry, collider and envelope checks with updated end-state pins (98 checks, not more).
- **Fire follows physical contact** — heat input, flame roots, sparks, and hot-surface lighting are fed from real Jolt contact points and effective log dimensions rather than leftover visual placeholders.
- **Layered real-time rendering** — HLSL fire and environment shaders, displaced/charred material detail, ash and ember fissures, sparks, warm dynamic lights, and a GDI+ HUD. Materials include CC0 scanned PBR maps from Poly Haven.
- **Portable single executable** — all 54 runtime shaders, meshes, and textures are packed into `Firelight.exe` as one verified RCDATA archive; the splash backdrop is a separate small RCDATA resource and is not part of the runtime pack. No DLLs or asset folder need to accompany the executable. On first launch it verifies and unpacks the pack into a local cache (details below).
- **Honest backends** — hardware D3D11 first, automatic Microsoft WARP software fallback, and Jolt CPU physics always. No GPU-compute runtime is used, loaded, or checked for.

## Controls and game loop

The game opens with **three logs settling in the hearth and twelve spares on the right-hand rack**. Point at a spare, left-click to take it, aim and throw three spares into the hearth, and wait for them to settle; that unlocks `ReadyToIgnite`. You then have six logs burning together — for different lengths of time.

| Action | Input |
|---|---|
| Pick a spare log | **Left-click** a highlighted spare on the right-hand rack (point-select) |
| Move the held log | Move the **mouse** over the hold plane |
| Rotate in yaw / tilt in pitch | **← / →** and **↑ / ↓** — 8° per press, pitch clamped to ±65° |
| Throw the held log | **Left-click**, **Space**, or **Enter** |
| Put the held log down gently | **Right-click** while holding |
| Ignite | When three fresh thrown spares are settled: **Space**, **Enter**, or **left-click** outside the rack |
| Refuel while burning | Point at another spare, take it, throw it into the hearth |
| Rekindle after burnout | Throw a fresh log onto a still-warm ember bed |
| Reload the rack (not the fire) | **R** |
| Toggle borderless fullscreen ↔ windowed | **F11** or **Alt+Enter** |
| Save a screenshot | **F12** (default is `<asset cache>/captures/f12.png`; set `--f12 <path>` for a known location) |
| Quit | **Esc** |

**How burning works**

- The burn-duration law is `burnDuration(m) = clamp(kBurnRefDuration · (m / kBurnRefMassKg)^kBurnMassExponent, kBurnDurationMin, kBurnDurationMax)` with `kBurnRefDuration = 600 s`, `kBurnRefMassKg = 0.80 kg`, exponent `0.60`, clamps `[240 s, 960 s]`. Exponent 0.60 sits between the constant-surface-flux limit (`t ∝ m^(1/3)`) and the constant-mass-loss-rate limit (`t ∝ m`); it is stated as a heuristic, not a measured kinetic law.
- `m` is the log's pristine Jolt convex-hull mass at enrollment (its own split-wood variant scaled to its own length/radius spec, times 560 kg/m³). It is read once at enrollment; later staged hull shrinkage never changes the horizon. A refuelled or rekindled log gets its own duration at its own enrollment clock.
- The 0.80 kg reference piece burns for exactly 600 s. The shipped 15 logs measure about **364–824 s** (for example kindling ≈364–370 s, quarter-split ≈530–586 s, half-split birch ≈774–824 s). Several logs enrolled together finish one by one; there is no forced one-rebuild-per-step queue.
- Normalized progress is `u_i = burnClock_i / burnDuration_i`, `burn_i = 1 − (1 − u_i)^1.30`; a log is consumed at `burnClock_i ≥ burnDuration_i`. `FuelEndTime()` is `max(bornAt_i + burnDuration_i)` over enrolled logs.
- A consumed log becomes terminal ash/ember material: it never burns again, but its low collider remains in the physical world. A fresh log laid in the hearth is enrolled at the current clock; the old ash is never resurrected.
- `BurnedOut` with warm embers rekindles when touched by a fresh burning log; the combustion clock continues at its old value. `BurnedOut` with cold embers accepts a new pile: lay three fresh settled logs in the hearth, wait for `ReadyToIgnite`, then ignite. The clock still continues; nothing is reset.
- `R` reloads the rack at any time: fresh rack-origin logs are re-seated, consumed rack-origin logs are recycled into pristine spares (coldest ash first) until 12 spares are back. Burning logs, hearth logs, the held log, embers and all clocks are untouched.
- The simulation advances at a fixed 60 Hz step. `FIRELIGHT_BURN_SCALE` is a test-only clock accelerator; the normal game uses 1.0. The HUD follows the selected English/Russian UI language.
- Small-seed (±10°) pickup yaw variation and throw dither are deterministic for a given seed and input sequence. The simulation itself does not use wall-clock time.

## Download and quick start

Firelight v0.3 is distributed as the standalone `Firelight.exe` for Windows x64 together with the license/notice files. The executable is deliberately **not committed to Git**; it is a release asset. Use the release page for the download link and the published SHA-256 digest; [`RELEASE.md`](RELEASE.md) records the tested asset digest for this source revision.

1. Download `Firelight.exe` from the release page.
2. Optionally verify its SHA-256. In PowerShell:
   ```powershell
   Get-FileHash .\Firelight.exe -Algorithm SHA256
   ```
3. Run `Firelight.exe` from any folder. The splash appears first, then the game fills the primary monitor borderless.
4. **Unsigned-build note:** Firelight has no Authenticode code-signing certificate. Windows SmartScreen may show “Windows protected your PC” or an unknown-publisher warning. Download only from the official release, verify the published hash if you wish, and use **More info → Run anyway** only if you trust the release. A warning does not by itself mean the file is malware; it also does not prove safety. Antivirus false positives are possible for new unsigned executables.
5. Point at a spare and click it, throw three spares in, then press **Space** to light the fire. **F11 / Alt+Enter** switches windowed mode, **R** reloads the rack, **Esc** quits.

> **What gets written to disk?** On first run the executable verifies its embedded pack and extracts the 54 runtime files to `%LOCALAPPDATA%\Firelight\cache\<pack-hash>\` (a temporary fallback is used if `LOCALAPPDATA` is unavailable). It never writes assets beside the executable. You can remove the cache folder later to reclaim the ~95 MB; it will be recreated and checksum-verified on the next run. `F12` screenshots default to the cache's `captures` subfolder unless `--f12` is supplied.

## Windows requirements

- **OS:** 64-bit Windows 10 or Windows 11.
- **CPU:** x64 processor with AVX2. The bundled `Jolt.lib` is compiled with `JPH_USE_AVX2` (plus SSE4.1/4.2, AVX, F16C, LZCNT, TZCNT); this is not an ARM build.
- **Graphics:** Direct3D 11 on Windows with Feature Level 11.0 and Shader Model 5.0. A hardware GPU is strongly recommended for playable real-time performance; see [GPU requirements for good performance](#gpu-requirements-for-good-performance). Microsoft WARP software rendering is a slow compatibility fallback.
- **No GPU-compute backend:** physics is always Jolt on the CPU. Firelight does not use, load, require, or check for any GPU compute runtime or driver. An NVIDIA GPU is not required; any suitable Direct3D 11 GPU is the target.
- **Disk:** about 97 MB for the executable plus about 95 MB for its verified runtime cache on first run. The source checkout with assets and vendored Jolt is larger.
- **Input:** mouse and keyboard. A normal visible Windows desktop session is needed for the interactive window and the input-driven E2E tests. Multi-monitor fullscreen uses the primary monitor.
- **No installer and no bundled external DLLs.** Windows system libraries (D3D11, DXGI, D3DCompiler, WIC, GDI+, Win32) are used directly.

**Reference test host:** Windows on an NVIDIA GeForce RTX 3060 12 GB (driver 610.88), 3840×2160 desktop, the only hardware configuration validated for v0.3. Measured results and recommendations follow.

### GPU requirements for good performance

**A hardware GPU is strongly recommended.** The renderer runs on Windows Direct3D 11 Feature Level 11.0 with Shader Model 5.0.

- **Validated hardware:** NVIDIA GeForce RTX 3060 12 GB on Windows (driver 610.88). In prior measured runs at 1440×810 with vsync, cooling and burning phases ran at about 59–60 FPS. That is one measured reference configuration, not a guaranteed minimum or a cross-GPU benchmark.
- **4K uses adaptive internal scaling and is visibly softer than native.** Native 4K remains far from 60 fps on this GPU, so v0.3 renders the 3D scene at a lower internal resolution and upscales with hardware bilinear filtering plus a light bounded sharpen; HUD and output stay at 3840×2160. On the reference RTX 3060 with vsync, the branch's adaptive path at 4K held **60.0 fps** in the settled Gathering windows at scale 0.500 (1920×1080 internal), reached **scale 0.310 (1192×670 internal)** while Burning, and measured **59.76 fps mean** over 17 two-second Burning windows at that scale. This is **not locked 60**: the first window after launch is a warm-up hitch, and ignition has real sub-60 windows (ReadyToIgnite dipped to 51.3 fps and the first Burning window to 56.1 fps) while the controller steps down. Measured against a native-4K capture the scaled look is softer: at 0.5 PSNR 34.49 dB / SSIM 0.934, at 0.3 PSNR 31.81 dB / SSIM 0.875, with gradient-energy ratio 0.65 at 0.3. Fine wood grain and char texture are the visible loss. All four-K performance runs used the test-only `FIRELIGHT_BURN_SCALE=24` clock accelerator; no normal-speed multi-minute 4K run was made. **The pre-branding merged binary (build `44CD5EFE…D17A67`, same renderer/policy; the title/HUD-only v0.3 rebuild was not re-profiled) was independently checked with one quick hardware-fullscreen profile at the real 3840×2160 client:** it auto-switched 0.500→0.471→0.341→0.318 (1222×688 internal), Gathering 9 windows averaged 60.0 fps, Burning 17 windows averaged **59.82 fps** (min 57.4 first window, rest ≥59.5) at 0.318 with GPU total 12.67 ms mean, BurnedOut 4 windows averaged 60.0; warm-up was 17.5 fps and the single ReadyToIgnite window 52.0 fps. Scale/GPU values differ slightly run to run. See [`RELEASE.md`](RELEASE.md) and `reports/stage12-final/adaptive-4k-summary.json` for this merged run and limits.
- **1440×810 stays native.** Below the high-resolution threshold the automatic adaptive path is off, so ordinary play at 1440×810 uses the original native composite and is unaffected by the 4K tradeoff. The threshold is a surface-size rule, not a GPU model whitelist: other hardware, other refresh rates and untested 4K displays may behave differently. The shipped adaptive measurements are one RTX 3060 / driver 610.88 / 60 Hz host.
- **For 1080p play:** choose a discrete Direct3D 11 GPU of a comparable performance class to the RTX 3060 12 GB. Other GPUs and drivers were not validated for v0.3; no universal minimum-GPU or minimum-FPS claim is made.
- **Integrated GPUs:** untested; they may be much slower than the reference discrete GPU and are not recommended for smooth play.
- **WARP software fallback:** with no usable hardware device, Firelight starts on Microsoft WARP and renders the scene on the CPU. Prior measurements observed only about 0.2–3 FPS (including roughly 0.5 FPS while burning at 800×450 on the reference host). It is a compatibility and testing path, **not suitable for playing**.
- **Physics cost:** Jolt Physics 5.3.0 runs on the CPU at a fixed 60 Hz and is a tiny part of frame cost compared with rendering on the reference hardware. No GPU is used for physics.

### Rendering, physics, and hardware

**Hardware D3D11 first.** By default Firelight tries a hardware D3D11 device. If no usable hardware device can be created it automatically falls back to Microsoft's **WARP** software rasterizer, which runs the same shaders on the CPU. You can force that path for testing with `--software-render` or `FIRELIGHT_FORCE_WARP=1`.

- **With a supported GPU:** the interactive game is intended to run in real time. The reference hardware run passed **46/46** live checks at 1440×810 with the burn clock accelerated 24× for the test; this is a functional check, not a normal-speed benchmark.
- **Without a GPU / on WARP:** the app still starts and renders, but **it is very slow**; see the measured WARP range above. The forced-WARP smoke has a reduced scope and long timeouts. WARP is useful for compatibility and development without a GPU, not for playing a smooth fireplace. No 60 fps WARP claim is made. Deterministic captures work on WARP but take much longer.
- **If both hardware and WARP device creation fail:** Firelight reports a D3D11 startup error and exits; Windows 10/11 with D3D11 normally provides WARP.

**Physics is always Jolt Physics 5.3.0 on the CPU**, in every build. Firelight does not load or initialise any GPU compute runtime or driver, and does not check whether one is present.

## Build from source

### Prerequisites

- Windows 10/11 x64.
- **Visual Studio Build Tools 2022** (or a compatible Visual Studio 2022 installation) with the MSVC v143 x64 C++ toolchain and a Windows 10/11 SDK providing `rc.exe` and D3D headers/libs. `vswhere.exe` must be installed in its standard location.
- **Python 3.9+ (3.12 recommended)** for `scripts/pack_assets.py`. The build prefers `py -3.12`, then `python`/`python3`; the packer uses only the Python standard library. `Pillow` is only needed for optional live-test evidence/capture tooling.
- Git is optional to build; you can download the source archive instead.

The static Jolt library `lib/Jolt.lib` and vendor headers are included in the repository. You do not need CMake or a separate Jolt build.

### Exact build command

From the repository root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Clean
```

`-Clean` removes `obj/` and rebuilds everything with the static CRT (`/MT`). Other switches are `-NoTests` (skip the native selftest executable) and `-TestsOnly` (build the tests without the game). The script writes only `bin/` and `obj/` inside the checkout. It drops the large intermediate resource objects after linking so a clean build fits comfortably on a release volume; the finished exe is self-contained.

Expected outputs:

| Output | Purpose |
|---|---|
| `bin/Firelight.exe` | Standalone game executable, about 97 MB, embedded runtime pack + separate splash RCDATA resource |
| `bin/FirelightSessionTests.exe` | Native CPU deterministic physics/gameplay selftest, about 1.5 MB |
| `obj/assets.pak` | Generated 54-file embedded archive (intermediate; removed after linking) |
| `obj/embedded_pack_id.h`, `obj/embedded_assets.rc` | Generated pack hash header and Windows resource |
| `artifacts/pack-manifest.json`, `artifacts/embedded-files.txt` | Informational per-file hashes and counts, refreshed by the packer |

The packer is deterministic. For v0.3 it must print `PACK_SHA256=8278d9552dce8c7c1077792449b39121f5ee072987224a30b719c16e09b1f071` and pack **54 files / 94,644,724 payload bytes** (+5,835 header/table bytes; 94,650,559 bytes archive). `src/firelight_render.hlsl` (78,249 B, adaptive composite plus cinder shading) and `src/env_render.hlsl` (70,706 B, calmer facade) intentionally differ from the v0.2 base inventory. All four editable shaders (`firelight_render.hlsl`, `env_render.hlsl`, `log_burn_char.hlsl`, `contact_fire.hlsl`) are pinned by size and SHA-256 in [`scripts/pack_assets.py`](scripts/pack_assets.py); the other files are checked against [`artifacts/runtime-bundle.json`](artifacts/runtime-bundle.json) (52/54 match, the two differences are intentional). Deliberate shader changes require updating both places. MSVC binaries are not claimed to be bit-for-bit reproducible across rebuilds: linker timestamps and compiler-generated anonymous-namespace RTTI tags can differ while the embedded pack, tests, and rendered PNG output remain identical.

### Tests

Run the native selftest first. It needs no GPU, window, or asset extraction:

```powershell
.\bin\FirelightSessionTests.exe --out qa-output\session-selftest.json
```

It prints per-check PASS/FAIL lines and a final `RESULT pass=98 fail=0`, writes JSON, and exits 0 only if every check passes. The v0.3 suite keeps the v0.2 **98 checks** (70 earlier + 21 burn/gameplay + 7 language/catalogue); no check count was added or removed. The coal-branch tests were adapted honestly to the new thicker endpoint: terminal radial/axial 0.42×0.56 and terminal hull volume 0.1317 instead of 0.0378, with measured volume fractions at t=0.25/0.50/0.75/0.95/1.00 of 0.5464/0.3275/0.2179/0.1456/0.1316, collider-vs-render envelope delta ≤ 0.0007 m. The jitter, support and staged-rebuild gates were not loosened. On the reference host the suite ran in about 14 s (CPU only).

Interactive tests drive the **real window and real executable** through posted Win32 messages. Run them only in a normal visible Windows desktop session with `bin\Firelight.exe` built:

```powershell
py -3.12 tests\live_e2e.py
py -3.12 tests\warp_live_smoke.py
```

- `tests/live_e2e.py` starts the shell with `--windowed 1440x810`, seed 7, and `FIRELIGHT_BURN_SCALE=24`; it points at and picks three different rack spares, aims with arrow keys, throws with mouse/keyboard messages, reads F12 screenshots and the executable's real Jolt-backed logs, and exercises ignite → mass-sized burn → refuel → extended burnout → rekindle → R refill → cold-hearth restart → R while burning. The driver passes `--lang ru` so the accepted Russian HUD expectations are independent of the host UI language. The merged v0.3 exe was driven through the same real window; see [`RELEASE.md`](RELEASE.md) and `reports/stage12-final/` for this build's measured checks and timing. The v0.2 reference was 46/46 in about 152 s (including two R-recovery retries; named check count stayed 46).
- `tests/shell_contract.py` checks the splash timing/absence, default borderless fullscreen window styles, the post-splash foreground handoff (`GetForegroundWindow()` == the `Firelight v0.3 | …` game window, class `FirelightV03Game`), F11/Alt+Enter toggles, `--windowed`, `--no-splash`, the error path and headless captures against the real executable. The v0.3 pack pins (`8278d955…`, 94,644,724 payload bytes) and release capture pin were updated in the contract. It needs Pillow for its PrintWindow pixel checks; use a Python that has Pillow (for example the bundled runtime) rather than assuming system `py -3.12` has it. This build's shell result is recorded in `RELEASE.md` and `reports/stage12-final/`.
- `tests/i18n_e2e.py` is the localisation evidence suite (Pillow): the language-log contract (`--lang`, `FIRELIGHT_LANG`, auto detection, CLI-over-env precedence, invalid values; 19 checks), paired RU/EN offscreen captures for ready/burning/burned/held with auto/env parity, real cold-cache splash previews in both languages, and paired real-window hover F12 screenshots (`TAKE LOG #11` / `ВЗЯТЬ ПОЛЕНО #11`). See [I18N.md](I18N.md) and `docs/TESTING.md`.
- `tests/warp_live_smoke.py` sets `FIRELIGHT_FORCE_WARP=1` and uses an 800×450 slow-software profile with long timeouts. It was **not rerun** for the merged v0.3 build; treat WARP timings as prior-version observations, not a v0.3 pass.
- Generated outputs go to `reports/` (ignored); pass `--outdir`/`--logdir` to choose a location. Use `--help` on the scripts for options. `live_e2e.py` needs only the standard library; `shell_contract.py` needs Pillow. `tools/proj.py` is the camera projection replica used to plan mouse coordinates.

**Deterministic captures** are the fastest way to check rendering without driving the window. Example from the repository root (the `cmd /c start ... /wait` wrapper makes PowerShell wait for the GUI-subsystem executable):

```powershell
New-Item -ItemType Directory -Force qa-output | Out-Null
cmd /c start "" /wait /b .\bin\Firelight.exe --capture qa-output\burning-060.png --state burning --burn-time 60 --width 1600 --height 900 --seed 7 --log qa-output\burning-060.log
Get-FileHash .\qa-output\burning-060.png -Algorithm SHA256
```

The v0.1 reference capture at `--burn-time 60` hashed `9e3d3dfb…`; v0.2 and v0.3 legitimately differ because burn progress is per-log mass-sized, and v0.3 also changes the cinder and facade shaders and therefore the deterministic pile evolution. Exact hash equality is expected only for the same source, renderer, driver/backend, resolution, seed, and options. Deterministic capture and F12 default to the native path even on 4K; `--render-scale fixed:F` is the explicit deterministic hook into the scaled composite. `--diagnose --log <file>` verifies the embedded pack and reports active backend policy without initializing D3D.

**Capture states:** `empty`, `held`, `flight`, `ready`, `burning`, `burned`, `refuel`, `rekindle`, `refuelmulti`. Read [docs/TESTING.md](docs/TESTING.md) for the exact state semantics, all capture options (`--burn-time`, `--refuel-at`, `--aim-x/--aim-z`, `--aim-yaw/--aim-pitch`, `--flight-steps`), environment switches, and the evidence rules.

### Command line at a glance

| Option | Meaning |
|---|---|
| `--fullscreen` | Default for the interactive GUI: borderless `WS_POPUP` on the primary monitor, not topmost. |
| `--windowed [WxH]` | Normal resizable window with a title bar; client default 1440×810, fitted to the work area. |
| `--no-splash` | Skip the startup splash window. |
| `--lang auto\|ru\|en` | UI language: `auto` (default) follows the Windows user UI language (Russian for `ru-RU`/`ru`, otherwise English); `ru` and `en` force one. Invalid value exits 2. |
| `--width N --height N` | Capture/output size; in the live GUI also selects windowed mode with that client size. Offscreen capture accepts 320–3840 × 240–2160. |
| `--seed F --exposure F --ember F --relief F` | Determinism seed and artistic controls. |
| `--log <file>` | Write diagnostics to a text file. Use it with `--help` or `--diagnose` because Firelight is a GUI-subsystem executable. |
| `--f12 <png>` | Path for F12 screenshots. |
| `--uncapped` | Live only: uncapped presentation instead of 60 Hz vsync. |
| `--render-scale fixed:F \| dynamic[:MIN[:MAX]] \| native` | 3D internal render scale for the live high-resolution path (0.25–1.0; default dynamic only on surfaces ≥2560×1440, native below). `fixed:F` also works on deterministic captures; `dynamic` is live only. HUD/output stay native. |
| `--render-sharpen F` | 0–1, default 0.30: strength of the light scene unsharp mask when upscaling; 0 means pure hardware bilinear. |
| `--software-render` | Force the D3D11 WARP software rasterizer. |
| `--diagnose` | Verify embedded assets, print the static CPU physics and hardware-first/WARP render policy, and exit without D3D initialization. |
| `--capture <png> --state <state>` | Render one deterministic frame offscreen to PNG. |
| `--burn-time T` | Combustion-clock target, 0–1800 seconds. |
| `--refuel-at T` | When to add the spare in `--state refuel` (default 540 s). |
| `--aim-x X --aim-z Z --aim-yaw DEG --aim-pitch DEG` | Scripted hold pose for `held`/`flight` captures. |
| `--flight-steps N` | Fixed steps after release for `--state flight` (default 5). |
| `--jitter-audit <csv>` | Deterministic scripted burn audit written to CSV plus summary lines in the log (no D3D, no window). |

Environment switches: `FIRELIGHT_LANG=ru|en` selects the UI language when `--lang` is absent/auto (invalid values are ignored with a log warning); `FIRELIGHT_BURN_SCALE=<f>` accelerates only the combustion clock (physics remains fixed-step at 60 Hz); `FIRELIGHT_FORCE_WARP=1` forces WARP; `FIRELIGHT_SIMULATE_NO_GPU=1` exercises the automatic no-GPU fallback; `FIRELIGHT_CACHE_ROOT=<dir>` relocates the extraction cache; `FIRELIGHT_ASSET_DIR=<dir>` selects an explicit unpacked asset tree. Full details are in [docs/TESTING.md](docs/TESTING.md).

## Architecture

Firelight is intentionally a small native codebase rather than an engine integration. The main flow is:

```text
Win32 window / splash thread / CLI / posted input
        │
        ▼
GameSession  (final_session.cpp)  ── 60 Hz fixed step, phase state, thermal model,
        │                               per-log mass-sized burn clocks, contact heat caches,
        │                               flames, sparks, R-refill, hover/point-select state
        │  setLogBurn / burnDeformFor
        ▼
world::World  (stage4_physics.cpp) ── Jolt Physics v5.3.0 CPU, convex-hull logs,
        │                               rebuildable hulls, ray casts, contacts, sleeps, tight bounds
        │  GameRenderState (same effective dimensions and contact roots)
        ▼
FinalRenderer  (final_renderer.cpp) ── D3D11 hardware or WARP, runtime-compiled HLSL,
        │                               PBR/char shading, flames, lighting, HUD composition
        ▼
Win32 swap chain / deterministic PNG capture
```

- **`src/final_game.cpp`** owns the Win32 shell: splash lifetime, borderless/windowed display mode, F11/Alt+Enter toggles, pointer hover/rack-focus, live timing, CLI parsing, deterministic capture states, and logging.
- **`src/splash_screen.*`, `src/startup_progress.h`** — the independent early splash window, its GDI+/GDI painting, progress sink, and the asynchronous HLSL compile that keeps the message pump alive.
- **`src/final_session.*`** owns gameplay state, thermal logic and the per-log burn duration. **`src/stage4_physics.*`** owns the Jolt world and is the single source of truth for log poses, collider scale, contacts, hull ray casts, and tight collider bounds.
- **`src/final_renderer.*`**, **`final_frame.h`**, and the HLSL files (`firelight_render.hlsl` and its includes) implement rendering. **`src/final_hud.*`** and `hud_overlay.hlsl` draw the cached GDI+ HUD overlay, including the hover seam/tag and the held-log overlay.
- **`src/embedded_assets.*`** verifies and unpacks the embedded RCDATA pack with optional progress reporting; **`src/backend_probe.*`** formats the static backend policy (Jolt CPU physics and hardware-first/WARP rendering) without probing hardware or drivers. **`src/splitwood_collision.h`** holds the extreme-vertex data used to derive each Jolt convex hull from the rendered mesh.
- **`scripts/pack_assets.py`** validates the runtime inventory, packs the 54 files deterministically, and generates the resource script and pack hash header. **`build.ps1`** drives the MSVC compile, resource compiles (runtime pack + splash), link, and native test build.
- **`lib/Jolt.lib`** is statically linked. **`vendor/JoltPhysics-5.3.0/`** carries the corresponding upstream source/license. All runtime asset bytes live in **`assets/`**; the splash backdrop lives in `assets/splash/` and is embedded separately.

The core burn-geometry invariant: **the shader must not deform a log independently of its collider.** `World::setLogBurn(id, t)` rebuilds the Jolt convex hull from the same mesh vertices using the same axial/radial scale and origin, updates mass/inertia, wakes touching bodies, and lets Jolt regenerate contacts. The renderer uses those effective dimensions. Flame roots, sparks, hot-top lights, and scorch kernels consume real contact data rather than a visual-only remap. When a log is consumed its hull stays as a low dynamic lump, so later logs collide with what is drawn.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for module responsibilities, data flow, and the geometry/physics coupling in more detail.

## Repository layout

```text
src/                  C++20 game, shell/splash, renderer, HUD, session, Jolt world, HLSL shaders
scripts/              pack_assets.py (deterministic embedded asset packer)
tests/                Native session selftest, real-window E2E, shell contract, WARP smoke driver
tools/                Camera projection helper (used by E2E), probes and real-frame GIF encoder
lib/                  Jolt.lib static library + its license
vendor/               Jolt Physics v5.3.0 upstream tree (MIT; sample licenses retained)
assets/               Runtime meshes/textures plus splash art and asset-generation scripts/provenance
artifacts/            Checked-in runtime-bundle inventory and its generated manifests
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
