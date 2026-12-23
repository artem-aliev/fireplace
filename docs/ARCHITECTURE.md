# Firelight architecture

This document describes the v0.1 (Stage VIII “Rekindle”) codebase in the public
repository. It is deliberately concrete: when code and prose disagree, the
source is authoritative and this document should be fixed in the same PR.

## 1. Design goals and constraints

1. **A real game loop in one native executable.** C++20, Win32, Direct3D 11,
   HLSL Shader Model 5.0, a GDI+ HUD overlay, and Jolt Physics statically linked.
   No engine, installer, external DLLs, account, or network dependency.
2. **One source of truth for geometry and contacts.** Render geometry, Jolt hulls,
   mass properties, thermal contacts, flame roots, sparks, and lights all derive
   from the same dimensions and poses. Visual-only workarounds for physical
   mismatches are forbidden.
3. **Deterministic core.** Fixed 60 Hz simulation steps, seeded procedural input
   variation, deterministic offscreen capture, and a CPU-only native selftest.
4. **Portable packaging and honest fallbacks.** All runtime assets are embedded
   and checksum-verified. Hardware D3D11 is preferred; WARP is a functional but
   slow software fallback. Jolt on the CPU is always the physics engine.
5. **A prototype that states its limits.** The fire is layered procedural
   shading, not path tracing; a burning log shrinks as one convex body rather
   than fracturing; WARP interactive performance is poor.

## 2. Source map

| Area | Files | Responsibility |
|---|---|---|
| Process entry, CLI, live loop | `src/final_game.cpp` | `wWinMain`, options, Win32 window/message loop, timer pacing, mouse/keyboard handling, F12 save, offscreen capture orchestration (`BuildCaptureState`, `RenderAndCompose`), logging. |
| Gameplay and thermal session | `src/final_session.h/.cpp` | Owns `stage4::World`; `Gathering → ReadyToIgnite → Burning → BurnedOut`; pickup/aim/release; seeded jitter and throw dither; enrollment of burning logs; 600 s per-log horizons; heat/burn progress; consumed/terminal ash state; ember cooling and rekindle; contact weights feeding heat and fire roots; flame/spark/light inputs; HUD counts and session queries. |
| Physics world | `src/stage4_physics.h/.cpp` | Jolt init/shutdown, static world colliders (hearth slab, floor, etc.), 15 dynamic log bodies (12 rack spares + 3 starting hearth logs), convex hull creation/rebuild, held-body handling, fixed stepping, contacts and sleep, `burnDeformFor`, `setLogBurn`, collider metrics/tight bounds, deterministic queries. |
| Shared frame types | `src/final_frame.h` | Plain structs passed from session to renderer (`LogPose`, `GameRenderState`, fire roots/flames/sparks/lights, body dims, etc.). |
| Renderer | `src/final_renderer.h/.cpp` | Device/swap-chain creation with D3D11 hardware → WARP fallback, WIC texture loading, runtime HLSL compilation, CMake-independent shaders/resources, camera, rack/mesh geometry, log drawing, fire/char/environment passes, lighting and HUD composition. |
| Shaders | `src/firelight_render.hlsl`, `log_burn_char.hlsl`, `contact_fire.hlsl`, `env_render.hlsl`, `legacy_fire.hlsl`, `hud_overlay.hlsl` | Vertex deformation, PBR-ish scanned-material sampling, char/cinder skin and ember fissures, contact-rooted flame tongues, environment/brick/ash shading, HUD layer. The main shader includes the others. |
| HUD | `src/final_hud.h/.cpp` | GDI+ text/panels/rounded plaques/status timer; caches static layers and redraws time-varying HUD at a throttled rate; real counts from `GameSession`. |
| Embedded assets | `src/embedded_assets.h/.cpp` | Locate RCDATA resource 101, validate the FLPAK1 archive, unpack/verify into a content-addressed cache, support explicit asset-root override, atomic-ish cache handling, diagnostics. |
| Backend diagnostic | `src/backend_probe.h/.cpp` | Formats the static physics/render policy lines: Jolt physics on CPU and hardware-first-then-WARP rendering. Performs no hardware, adapter, or driver probing. |
| Hull source data | `src/splitwood_collision.h` | Extreme vertices derived from split-wood meshes, used to construct Jolt `ConvexHullShape`s with the same mesh-to-body mapping as rendering. |
| Build and pack | `build.ps1`, `scripts/pack_assets.py`, `artifacts/runtime-bundle.json` | Resolve MSVC/SDK via `vcvars64.bat`, compile `/std:c++20 /O2 /MT`, run packer + `rc.exe`, link static Jolt, compile native test. Packer validates/serializes the 54 runtime files. |
| Tests and tools | `tests/session_selftest.cpp`, `tests/live_e2e.py`, `tests/warp_live_smoke.py`, `tools/proj.py`, `tools/make_gif.py` | Native deterministic checks; real-window posted-input E2E and forced-WARP smoke; camera projection for aim coordinates; GIF encoding from real frames. |
| Runtime assets | `assets/splitwood/models/**`, `assets/log_model/**` | Four split-wood variants and generated baked maps, round-log mesh, PBR scans and provenance scripts/manifests. |

`src/splitwood_collision.h` is large generated data, not hand-edited code.
Source names retain historical stage prefixes (`stage4_physics`, `final_*`)
because this repository was extracted from a staged prototype; the module
boundaries above describe the current v0.1 architecture.

## 3. State and data flow

### Live frame

1. `wWinMain` prepares embedded assets (`PrepareEmbeddedAssets`) and records the
   static backend policy. For a live run, it initializes COM/GDI+, creates a `FinalRenderer`
   (hardware D3D11 or WARP), a `GameSession`, and the Win32 window.
2. The window timer accumulates real frame time, clamped to a maximum frame dt.
   `GameSession::Advance(dtWall)` converts it to a whole number of fixed 1/60 s
   simulation steps (plus a bounded accumulator), so physics ticks are discrete
   and independent of display refresh.
3. Each fixed step updates held/flight state in `stage4::World`, steps Jolt,
   refreshes contact caches, updates thermal/combustion state, rebuilds burning
   hulls when needed, updates flame roots, flames, sparks, and light inputs.
4. When the renderer draws, it builds a `GameRenderState` from the same session:
   effective body dimensions, log poses/scales/burn progress, contact-rooted
   fire and lights. `FinalRenderer` renders the D3D scene, then composes the HUD.
5. Hardware presents to the swap chain (vsync by default; `--uncapped` on
   request). F12 captures the fully composed real frame to PNG. Deterministic
   `--capture` follows the same state-building and render/compose path with no
   dependence on window visibility, then writes PNG and exits.

### Input

- Posted Win32 messages are ordinary window messages; the live handler interprets
  left/right clicks by screen ray and UI hit tests. Picking a rack log removes
  that log from the Jolt solver (`inWorld=false`, held) while the mouse maps a
  view ray onto the y=0.30 m hold plane. Arrow keys rotate yaw about world +Y and
  pitch about the camera-right axis in 8° increments (pitch ±65°). Releasing
  returns the body to Jolt with a launch velocity and tumble derived from the
  held orientation and seed. Right-click releases with zero velocity.
- The Python E2E sends `WM_MOUSEMOVE`, `WM_LBUTTONDOWN`, `WM_RBUTTONDOWN`,
  `WM_KEYDOWN`/up, etc. with `PostMessageW` and checks the real response.

## 4. Physics and the Stage VIII invariant

### Bodies and fixed step

- Jolt Physics v5.3.0 is statically linked from `lib/Jolt.lib` and compiled
  against `vendor/JoltPhysics-5.3.0`. Build defines include
  `JPH_FLOATING_POINT_EXCEPTIONS_ENABLED`, `JPH_CROSS_PLATFORM_DETERMINISTIC`,
  `JPH_USE_AVX2`, `JPH_USE_AVX`, `JPH_USE_SSE4_1`, `JPH_USE_SSE4_2`,
  `JPH_USE_LZCNT`, `JPH_USE_TZCNT`, and `JPH_USE_F16C`.
- The world has 15 logs at reset: ids 1–12 are rack spares, ids 13–15 start in
  the hearth. Static geometry includes the hearth slab, floor, walls/rack
  supports as configured in `stage4::World`. Each log is a dynamic body with a
  `ConvexHullShape` derived from split-wood extreme vertices; the mesh variant
  and body transform are shared with rendering.
- Before entering physics/gameplay, `PhysicsFpEnv()` restores the x87/SSE MXCSR
  to the default 0x1F80 because D3D11/D3DCompiler work on the test driver can
  leave DAZ/denormals flags set. Preserving this detail matters for bit-exact
  agreement between the native selftest and live sessions on the same host.

### Burn deformation as one shared map

`stage4::World::burnDeformFor(t)` is the single burn scale curve for per-log
normalized burn `t` in 0..1:

| t | axial (local long axis / Y) | radial (X/Z) |
|---|---|---|
| 0.00 | 1.0000 | 1.0000 |
| 0.25 | 0.8215 | 0.7845 |
| 0.50 | 0.6782 | 0.6117 |
| 0.75 | 0.5458 | 0.4518 |
| 0.95 | 0.4447 | 0.3299 |
| 1.00 | 0.4200 | 0.3000 |

The current implementation uses `k = t^0.85`, `axial = 1 - 0.58*k`,
`radial = 1 - 0.70*k`: a front-loaded heuristic, not a physical mass-loss law.

- **Jolt side:** `World::setLogBurn(id, t)` rebuilds the convex hull from the
  same extreme vertices with the same affine scale applied to the mesh. It
  calls `BodyInterface::SetShape` with mass-property update and activation; Jolt
  adjusts the stored center of mass while the body origin stays put, so the
  body is never teleported. Volume and density give the remaining mass/inertia.
  Rebuilds are bounded (only when the scale has changed enough since the applied
  shape, with cadence limiting and immediate terminal collapse); Jolt's fixed
  stepping makes them deterministic. The team is actively investigating visible
  jitter that can arise from rebuild/update timing, so check the current code's
  cadence constants and related tests rather than assuming this paragraph lists
  final tuning.
- **Renderer side:** the vertex shader applies only the shared affine scale to
  the drawn mesh; there is no independent visual shrink, hidden drop, or
  detached visual chunk motion. `LogPose` and `GameRenderState` carry effective
  radius/length and burn progress. Every rendered vertex lies inside the
  collider's convex hull, and the hull bounds the drawn vertices.
- **Contacts and heat:** after a shape rebuild, touching in-world logs are
  activated as needed and Jolt recomputes manifolds. The contact listener feeds
  `GameSession`'s per-log contact patches; those real points drive thermal
  weights, flame-root placement, sparks, and hot-top lights. Scorch mapping also
  uses effective dimensions. Consumed logs clear their active thermal/flame
  inputs.
- **Terminal lump:** at `t = 1.0` the body keeps a low dynamic coal-lump hull
  (42% of length, 30% of radius, about 3.8% volume). It is still physically
  present, can support other logs, and receives no flame/heat sources after
  consumption. This removes the invisible full-size pedestal of earlier builds.

**Why this matters.** In an earlier stage the vertex shader shrunk the visible
log and detached fake chunks while the collider stayed full-size. Fresh logs then
landed on invisible hulls and hovered; flame roots were a visual remap of stale
contacts. Stage VIII makes Jolt hulls and the rendered mesh follow the same map
and validates their bounds. Any proposal that reintroduces a hidden visual offset
is out of scope, even if a particular screenshot looks plausible.

## 5. Session, burn clock, and fire

`GameSession` is deterministic apart from caller-supplied frame dt conversion.
It owns:

- **Phases:** `Gathering` (until three thrown rack spares are settled in the
  hearth), `ReadyToIgnite`, `Burning`, `BurnedOut`. `TryIgnite()` enrolls the
  resting logs, resets their ownership/horizon as appropriate, and initializes
  burning `bornAt`/fuel horizon. The initial six-log batch has a 600 s horizon;
  each later enrolled log contributes its own 600 s horizon and extends the
  deadline. `FuelEndTime()` exposes the projected deadline.
- **Thermal model:** heat from real contact patches, burn progress integrating
  while burning, ember heat that decays after burnout, and rekindle when fresh
  burning material touches warm embers. A consumed log is terminal: it cannot
  re-enroll or resurrect thermally. The constants and curve are explicit in
  `final_session.cpp`/`.h`; exact timings are asserted by the native selftest.
- **Contact caches:** per-log weighted patches (up to three merged top patches
  for fire/thermal use) derived from Jolt contacts. They are recomputed when
  hulls change, and queried by tests through `LogContactSources`. Flame roots
  and hot-top lights use the contact points and effective log dimensions.
- **Flames/sparks:** deterministic procedural inputs generated from seed, burn
  state, contact locations, and simulation time. They produce render data, not a
  fluid or chemical flame solver.
- **Burn clock acceleration:** `FIRELIGHT_BURN_SCALE` (`burnScale_`) only scales
  how fast combustion progress/thermal clock advances in tests; the world still
  takes fixed 1/60 s Jolt steps. Default 1.0.

## 6. Rendering and HUD

- **Device selection (`FinalRenderer::initialize`):** try hardware D3D11 at
  feature level 11.1 then 11.0. If hardware creation fails, fall back to
  `D3D_DRIVER_TYPE_WARP` at the same feature levels. `--software-render` or
  `FIRELIGHT_FORCE_WARP=1` bypass hardware deliberately.
  `FIRELIGHT_SIMULATE_NO_GPU=1` exists for QA of the automatic fallback. If WARP
  also fails, report a fatal D3D11 error and exit.
  Direct3D 11 Feature Level 11.0 is the rendering target and a hardware GPU is
  strongly recommended for playable performance. WARP is a slow compatibility
  path only; the READMEs document the validated hardware and measured limits.
- **Shaders:** compiled at runtime from the verified asset cache using
  `D3DCompileFromFile` (SM5). WARP supports these shaders; that is why the app
  runs without a GPU, only much slower. Shader files are part of the embedded
  pack, not compiled into the exe as bytecode.
- **Assets:** WIC loads the runtime textures from the verified cache. The
  embedded archive includes only files needed at runtime; manifests, source
  scripts, height maps, and some supporting texture sets remain in `assets/` for
  contributors/provenance but are not unpacked by the exe.
- **Scene:** the renderer uses the shared frame state to draw brick/environment
  geometry, the rack and log meshes with scanned PBR maps, char/ash shading,
  contact-rooted procedural flames, embers, sparks, and local lights. Vertex
  shader mesh deformation matches the physics effective scales.
- **HUD:** GDI+ draws the wordmark/status/rack caption/hint strip/panels into a
  cached bitmap/overlay. The HUD text is Russian in v0.1. Static portions are
  cached; burning-clock redraws are throttled (~10 Hz). F12 and `--capture`
  compose the same HUD into the output PNG. HUD counts come from real physical
  membership (`RackRemainingCount`, `FireboxLogCount = max(PlacedCount,
  BurningCount + ConsumedCount)`); do not replace them with naive count formulas.

## 7. Asset pipeline and embedded archive

- **Runtime inventory:** `artifacts/runtime-bundle.json` lists 54 files:
  6 HLSL sources under `src/`, 17 splitwood runtime files, and 31 log_model
  files. It records byte count, SHA-256, group, and role for each. It is checked
  in so the build never reads files outside the repository.
- **Packing (`scripts/pack_assets.py`):** validates every inventory hash and
  byte count, also pins `firelight_render.hlsl` (62,394 B), `log_burn_char.hlsl`
  (29,716 B), and `contact_fire.hlsl` (18,560 B) by SHA-256, sorts entries by
  relative path, and writes:
  - `obj/assets.pak`: little-endian FLPAK1 header (magic, version, count,
    payload bytes, payload offset), sorted entry table (path length, offset,
    size, SHA-256, ASCII path), concatenated payload;
  - `obj/embedded_assets.rc`: `101 RCDATA "assets.pak"`;
  - `obj/embedded_pack_id.h`: pack SHA-256, file count, payload bytes, resource id;
  - informational manifest/files list in `obj/generated/`.
  No timestamps enter the archive. v0.1 produces 54 files, 94,597,933 payload
  bytes, pack SHA-256 `17e751eed5348c2bcf2f0f1c40057af5e1bb338b5c6eeffa876f620f50f84f37`.
- **Build (`build.ps1`):** uses `vswhere.exe` to find the latest VS installation
  with the x64 C++ tools, imports `vcvars64.bat`, compiles `stage4_physics.cpp`
  with Jolt defines, runs the Python packer, compiles the resource with `rc.exe`,
  compiles the remaining game sources with `/MT /std:c++20 /O2 /fp:precise`,
  links only Windows system libs plus `lib/Jolt.lib`, and then builds the console
  selftest executable.
- **Startup verification (`embedded_assets.cpp`):** locates RCDATA 101 in the
  module, verifies magic/version/count/payload size, and either reuses a cache
  whose marker/files match or extracts all files under
  `%LOCALAPPDATA%\Firelight\cache\<first-32-hex-of-pack-sha>` (with temp
  fallback; `FIRELIGHT_CACHE_ROOT` overrides the root for QA). Extraction uses
  per-file validation; failures report instead of silently using stale files.
  `FIRELIGHT_ASSET_DIR` selects an explicit unpacked/modded tree. No runtime
  asset is read from beside the executable or current working directory by
  default, so the exe can run from an empty cwd/model.

## 8. Diagnostics and backend truth

`backend_probe.h/.cpp` is a static policy formatter, not a hardware or driver
probe. `DescribeBackend()` returns the fixed product facts and `BackendReport()`
writes:

```text
backend: physics=JoltPhysics-CPU active_physics=JoltPhysics-CPU render-policy=hardware-first-then-D3D11-WARP
backend: note="Physics is always JoltPhysics-CPU. Rendering uses hardware D3D11 when available and falls back to Microsoft WARP software rendering."
```

The module reads no environment switches and performs no adapter or driver
detection. CUDA is not used, required, or checked for. The live renderer reports
the D3D11 device actually chosen (`renderer-backend` / `renderer ready` lines);
`--diagnose` does not initialize D3D.

`--diagnose --log <file>` runs asset preparation and prints this static policy
before D3D initialization. On success it records a `diagnose: PASS ...` line
containing `physics-backend=JoltPhysics-CPU`, `render-policy=hardware-first-then-D3D11-WARP`,
and `warp_forced=<0|1>`, then exits 0; asset failure exits 7.
`--software-render` changes only the presentation override; the reported physics
backend remains `JoltPhysics-CPU`.

## 9. Capture and test hooks

- `--capture` runs `BuildCaptureState` offscreen with fixed-step simulation then
  `RenderAndCompose`, writes PNG (1600×900 in the reference captures), logs HUD
  telemetry and diagnostics, and returns 0 on success.
- The native selftest directly compiles `final_session.cpp` + `stage4_physics.cpp`
  and drives `GameSession` deterministically, including bounds/metrics helpers.
- `tests/live_e2e.py` drives the real window; `tools/proj.py` reproduces the
  renderer camera projection to pick aim points. `tests/warp_live_smoke.py`
  forces WARP through environment variables and reuses the `Live` driver.
- Ignored output directories (`bin/`, `obj/`, `qa-output/`, `captures/`,
  `reports/`, `/release/`) separate build/test products from source.

For commands, capture states, test expectations, and evidence rules see
[TESTING.md](TESTING.md) and [../AGENTS.md](../AGENTS.md).
