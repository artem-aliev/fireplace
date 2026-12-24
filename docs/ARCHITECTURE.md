# Firelight architecture

This document describes the v0.4 codebase (the v0.2 shell, gameplay, mass-sized
burn timing and floor pass; the v0.3 thicker coals, calmer facade and
adaptive high-resolution rendering; the v0.4 arched wood niche and the
shared-wave / soft-ash / fire-budget stability work) in the public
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
| Process entry, CLI, live loop | `src/final_game.cpp` | `wWinMain`, options, splash lifetime and progress wiring, borderless/windowed display mode and F11/Alt+Enter toggles, Win32 window/message loop, pointer hover/rack focus, timer pacing, mouse/keyboard handling, F12 save, offscreen capture orchestration (`BuildCaptureState`, `RenderAndCompose`), logging. |
| Startup splash | `src/splash_screen.h/.cpp`, `src/startup_progress.h`, `assets/splash/*` | Separate lightweight Win32/GDI splash window (own class `FirelightSplash`), cached static layer plus fast changing footer, progress sink interface, JPEG backdrop compiled as RCDATA 201 outside the runtime pack. With a sink attached, HLSL compilation runs on a worker while the UI thread pumps messages. |
| Gameplay and thermal session | `src/final_session.h/.cpp` | Owns `world::World`; `Gathering → ReadyToIgnite → Burning → BurnedOut` (and back to `ReadyToIgnite` for a fresh pile on a cold hearth); point-select (`SpareAtRay`/`TryPickSpare`/`TryPickAtRay`), hover id, aim/release; seeded jitter and throw dither; enrollment of fresh logs only; **mass-sized per-log durations fixed at enrollment**; heat/burn progress; the **shared 32 s collapse-wave scheduler** (`SyncBurnShapes`), the **fire-root emission budget** (`UpdateFireRoots`), and the canonical placement of the 15 log bodies (rack spares on the three niche shelves, 5 / 4 / 3); consumed/terminal ash state; ember cooling and rekindle; `RefillRack()` (R: re-seat and recycle rack-origin logs, never reset the world); contact weights feeding heat and fire roots; flame/spark/light inputs; HUD counts and session queries. |
| Physics world | `src/stage4_physics.h/.cpp` | Jolt init/shutdown, static world colliders (hearth slab 1005, floor 1001, walls, the three niche shelf slabs 1010/1015/1016), 15 dynamic log bodies (12 rack spares + 3 starting hearth logs), convex hull creation/rebuild, held-body handling, fixed stepping, contacts and sleep, `burnDeformFor`, `setLogBurn(id, t, applyWhileAwake=false)`, `raycastLog` against each live hull, `respawnRackLog` recycling, soft-ash restitution and the per-step `absorbSoftAshContacts()` velocity brake, collider metrics/tight bounds, deterministic queries. |
| Shared frame types | `src/final_frame.h` | Plain structs passed from session to renderer (`LogPose`, `GameRenderState`, fire roots/flames/sparks/lights, body dims, etc.). |
| Renderer | `src/final_renderer.h/.cpp` | Device/swap-chain creation with D3D11 hardware → WARP fallback, WIC texture loading, runtime HLSL compilation, CMake-independent shaders/resources, camera, niche shelf/mesh geometry (9 `RackBoxDraw` boards, kind 7), log drawing, fire/char/environment passes, lighting and HUD composition. |
| Shaders | `src/firelight_render.hlsl`, `log_burn_char.hlsl`, `contact_fire.hlsl`, `env_render.hlsl`, `legacy_fire.hlsl`, `hud_overlay.hlsl` | Vertex deformation, PBR-ish scanned-material sampling, char/cinder skin and ember fissures, contact-rooted flame tongues, environment/brick/ash shading, the arched wood niche shell/archivolt/corbels in `env_render.hlsl`, shelf/wood shading and recessed-rack attenuation in `firelight_render.hlsl`, HUD layer. The main shader includes the others. |
| HUD | `src/final_hud.h/.cpp` | GDI+ text/panels/rounded plaques/status timer; caches static layers and redraws time-varying HUD at a throttled rate; real counts from `GameSession`. |
| Embedded assets | `src/embedded_assets.h/.cpp` | Locate RCDATA resource 101, validate the FLPAK1 archive, unpack/verify into a content-addressed cache, support explicit asset-root override, atomic-ish cache handling, diagnostics. |
| Backend diagnostic | `src/backend_probe.h/.cpp` | Formats the static physics/render policy lines: Jolt physics on CPU and hardware-first-then-WARP rendering. Performs no hardware, adapter, or driver probing. |
| Hull source data | `src/splitwood_collision.h` | Extreme vertices derived from split-wood meshes, used to construct Jolt `ConvexHullShape`s with the same mesh-to-body mapping as rendering. |
| Build and pack | `build.ps1`, `scripts/pack_assets.py`, `artifacts/runtime-bundle.json` | Resolve MSVC/SDK via `vcvars64.bat`, compile `/std:c++20 /O2 /MT`, run packer + `rc.exe` for the runtime pack and the separate splash resource, link static Jolt, compile native test, drop large intermediate resource objects. Packer validates/serializes the 54 runtime files. |
| Tests and tools | `tests/session_selftest.cpp`, `tests/fire_wave_flash.py`, `tests/rack_niche_probe.cpp`, `tests/rack_ray_probe.cpp`, `tests/hearth_probe.cpp`, `tests/live_e2e.py`, `tests/i18n_e2e.py`, `tests/shell_contract.py`, `tests/warp_live_smoke.py`, `tools/proj.py`, `tools/shell_probe.py`, `tools/make_gif.py` | Native deterministic checks (100); real 12-frame ROI fire-wave regression; diagnostic-only niche/hearth probes (not in the exe); real-window posted-input E2E (46) and forced-WARP smoke; splash/fullscreen/focus shell contract (46); localisation E2E in RU/EN (lang/captures/splash/hover); camera projection for aim coordinates; external window observer; GIF encoding from real frames. |
| Runtime assets | `assets/splitwood/models/**`, `assets/log_model/**` | Four split-wood variants and generated baked maps, round-log mesh, PBR scans and provenance scripts/manifests. |

`src/splitwood_collision.h` is large generated data, not hand-edited code.
Source names retain historical module prefixes (`stage4_physics`, `final_*`)
because this repository was extracted from an early prototype; the module
boundaries above describe the current v0.4 architecture. Comments use feature
names rather than development-stage labels.

## 3. State and data flow

### Live frame

1. `wWinMain` records process-entry time. For a live run it brings up COM/GDI+
   first (a few ms) and immediately creates the splash window, so the splash is
   visible before the ~95 MB embedded archive is verified/extracted and before
   D3D11, textures, shader compilation or the Jolt world. `PrepareEmbeddedAssets(progress)`
   and `FinalRenderer::init(cfg)` report real milestones through the progress
   sink; with a sink the 14 HLSL compiles run on a worker thread while the UI
   thread services the splash message queue.
2. After asset preparation and the static backend report, `wWinMain` creates the
   `WIC` factory, `FinalRenderer` (hardware D3D11 or WARP), `Hud`, `GameSession`
   (settled 800 steps), the game window (borderless fullscreen by default or a
   windowed client from `--windowed [WxH]`/`--width/--height`), closes the
   splash, shows the game window and arms its timer.
3. The window timer accumulates real frame time, clamped to a maximum frame dt.
   `GameSession::Advance(dtWall)` converts it to a whole number of fixed 1/60 s
   simulation steps (plus a bounded accumulator), so physics ticks are discrete
   and independent of display refresh.
4. Each fixed step updates held/flight state in `world::World`, steps Jolt,
   refreshes contact caches, updates thermal/combustion state, rebuilds burning
   hulls when needed, updates flame roots, flames, sparks, and light inputs.
5. When the renderer draws, it builds a `GameRenderState` from the same session:
   effective body dimensions, log poses/scales/burn progress, contact-rooted
   fire and lights. The live host may override `rs.viewMode` to the wide camera
   while the pointer reaches for the rack. `FinalRenderer` renders the D3D
   scene, then composes the HUD (base + held/hover overlay layers).
6. Hardware presents to the swap chain (vsync by default; `--uncapped` on
   request). F12 captures the fully composed real frame to PNG. Deterministic
   `--capture` follows the same state-building and render/compose path with no
   dependence on window visibility, never creates a splash, then writes PNG and
   exits.

### Input

- Posted Win32 messages are ordinary window messages. `WM_KEYDOWN` handles F11
  and Alt+Enter (also `WM_SYSKEYDOWN` with the context bit) to toggle between
  the borderless popup on the current monitor and the saved
  `WS_OVERLAPPEDWINDOW` rectangle; `WM_SIZE` recreates the swap-chain targets.
- `WM_MOUSEMOVE` stores the logical canvas pointer, updates the rack-focus
  framing during Burning/BurnedOut (hysteresis: the hero close-up reaches out
  to the right-edge sliver, then keeps the wide framing while the pointer is in
  the rack zone), re-evaluates the camera and raycasts the hovered spare hull.
  `UpdateHover`/`SpareAtRay` report the hovered id in the title and log.
- Left click while holding throws the log; otherwise `screenToWorldRay` is
  cast against every pickable spare's live convex hull (`World::raycastLog`)
  and the nearest hit is taken by `TryPickSpare` (`TryPickDefault` remains as a
  legacy front/top helper). Picking removes that log from the Jolt solver
  (`inWorld=false`, held) while the mouse maps a
  view ray onto the y=0.30 m hold plane. Arrow keys rotate yaw about world +Y and
  pitch about the camera-right axis in 8° increments (pitch ±65°). Releasing
  returns the body to Jolt with a launch velocity and tumble derived from the
  held orientation and seed. Right-click releases with zero velocity.
- The Python E2E sends `WM_MOUSEMOVE`, `WM_LBUTTONDOWN`, `WM_RBUTTONDOWN`,
  `WM_KEYDOWN`/up, etc. with `PostMessageW` and checks the real response.

## 4. Physics and the burn-geometry invariant

### Bodies and fixed step

- Jolt Physics v5.3.0 is statically linked from `lib/Jolt.lib` and compiled
  against `vendor/JoltPhysics-5.3.0`. Build defines include
  `JPH_FLOATING_POINT_EXCEPTIONS_ENABLED`, `JPH_CROSS_PLATFORM_DETERMINISTIC`,
  `JPH_USE_AVX2`, `JPH_USE_AVX`, `JPH_USE_SSE4_1`, `JPH_USE_SSE4_2`,
  `JPH_USE_LZCNT`, `JPH_USE_TZCNT`, and `JPH_USE_F16C`.
- The world has 15 logs at reset: ids 1–12 are rack spares on the three niche
  shelves (bottom row 5, middle row 4, top row 3), ids 13–15 start in the
  hearth. Static geometry includes the hearth slab, floor, walls and the three
  niche shelf slabs (1010 top 0.190 m / 0.042 thick, 1015 top 0.3255 m, 1016
  top 0.4605 m; both 0.035 thick; x 0.710…1.510, z −0.520…−0.020). The old
  cabinet boards 1011–1014 and legs are gone. Each log is a dynamic body with a
  `ConvexHullShape` derived from split-wood extreme vertices; the mesh variant
  and body transform are shared with rendering.
- Before entering physics/gameplay, `PhysicsFpEnv()` restores the x87/SSE MXCSR
  to the default 0x1F80 because D3D11/D3DCompiler work on the test driver can
  leave DAZ/denormals flags set. Preserving this detail matters for bit-exact
  agreement between the native selftest and live sessions on the same host.

### Burn deformation as one shared map

`world::World::burnDeformFor(t)` is the single burn scale curve for per-log
normalized burn `t` in 0..1:

| t | axial (local long axis / Y) | radial (X/Z) |
|---|---|---|
| 0.00 | 1.0000 | 1.0000 |
| 0.25 | 0.8215 | 0.8092 |
| 0.50 | 0.6782 | 0.6917 |
| 0.75 | 0.5458 | 0.6113 |
| 0.95 | 0.4447 | 0.5682 |
| 1.00 | 0.4200 | 0.5600 |

The current implementation uses `k = t^0.85`, `axial = 1 - 0.58*k`,
`radial = 1 - 0.70*k + 0.26*k²`: a front-loaded heuristic, not a physical
mass-loss law. The quadratic term is the v0.3 late radial recovery: the
terminal radius fraction is 0.56 instead of v0.2's 0.30, so the convex blocks
are chunkier and the hull volume fraction is 0.1316 instead of 0.0378. Early
and mid burn shrink almost as before; only the late cinders keep bulk. The
morph is still affine and every collider/mass/inertia update consumes this same
curve. The thicker terminal hull changes deterministic pile poses, so old and
new frames at one clock are not pixel-aligned.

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
contacts. burn-geometry makes Jolt hulls and the rendered mesh follow the same map
and validates their bounds. Any proposal that reintroduces a hidden visual offset
is out of scope, even if a particular screenshot looks plausible.

## 5. Session, burn clock, and fire

`GameSession` is deterministic apart from caller-supplied frame dt conversion.
It owns:

- **Phases:** `Gathering` (until three fresh rack-origin logs are settled in the
  hearth), `ReadyToIgnite`, `Burning`, `BurnedOut`. Ignition enrolls only fresh
  logs resting in the hearth at the current clock (`bornAt = burnTime_`); ash
  and already-burning members are skipped and no thermal record is erased.
  `BurnedOut` first tries a warm-ember rekindle; otherwise three fresh settled
  logs in the firebox reopen `ReadyToIgnite` (cold-hearth restart).
- **Mass-sized burn duration:** each enrolled log fixes `burnMassKg` from its
  pristine Jolt hull mass and `burnDuration = clamp(kBurnRefDuration *
  (burnMassKg / kBurnRefMassKg)^kBurnMassExponent, kBurnDurationMin,
  kBurnDurationMax)` (600 s, 0.80 kg, exponent 0.60, 240 s..960 s). The 0.80 kg
  reference piece gets exactly 600 s; the 15 shipped logs span about
  364.18..823.61 s. Progress is `u_i = burnClock_i / burnDuration_i`,
  `burn_i = 1 - (1 - u_i)^1.30`, consumed at `burnClock_i >= burnDuration_i`.
  `FuelEndTime()` is the maximum of `bornAt_i + burnDuration_i` over enrolled
  logs. `SyncBurnShapes` applies collider stages only on shared 32 s
  wall-clock collapse waves (`kBurnWaveIntervalSec`, indexed by the global
  `burnTime_`); every burning log snaps to its own target stage in that one
  fixed step, later-enrolled logs join the next wave, and terminal lumps ride
  the next wave (flushed at once when the last member is consumed). Between
  waves the applied stage is held exactly in both collider and rendered
  dimensions. Per-log clocks, heat, consumption deadlines and char colour
  stay mass-sized and continuous. The duration law is a documented engineering
  heuristic, not measured combustion kinetics.
- **Soft ash contact:** static ash supports (room floor 1001, hearth slab 1005)
  use zero restitution. After each physics step, an active log with a real
  contact against 1001/1005 or an ember/ash log (applied stage >=18) has its
  upward normal velocity scaled by 0.10, tangential by 0.80 and angular by
  0.70; downward velocity/poses are untouched and sleep remains Jolt's. The
  angular value was retuned from the stability branch's 0.75 for the merged
  niche layout (see `reports/stage14-final/REPORT.md`). See
  `absorbSoftAshContacts()` in `stage4_physics.cpp`.
- **Fire-root emission budget:** `UpdateFireRoots` limits the rise of total
  root emission (sum height*intensity) to 6 % per combustion second after a
  6 s ignition ramp; real drops are immediate. This prevents Jolt's contact-
  cache regeneration at a collapse wave (17 -> 29 roots at the 352 s wave from
  the same logs) from multiplying visible flame brightness. Positions/seeds/
  counts still come from real contacts; only uniform intensity scaling changes.
- **R refill and point-select:** `RefillRack()` re-seats fresh rack-origin logs
  outside the hearth and recycles consumed rack-origin logs into pristine
  spares (coldest `emberHeat` first, then id) until 12 are back. Burning logs,
  the held log, fresh logs in the hearth, ember bed, `burnTime_`, phase and
  step counter are untouched; nothing is reseeded. `IsRackSpare`/`RackSpareIds`
  define the fresh pickable set; `SpareAtRay` tests every spare with
  `World::raycastLog`; `TryPickSpare(id)` performs the pickup. Hover is a UI-only
  id validated lazily by `HoverId()`. `Reset()`/`ResetToStart()` remain the
  explicit programmatic new-game reset and are not bound to R.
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
- **Environment floor/ash pass (v0.2):** `env_render.hlsl` ray-marches a
  hand-laid worn flagstone room floor with bevels, packed-dirt joints and
  direct contact occlusion, a shallow brick-lined firewood bay behind the
  lower half of the cabinet rack as it existed in v0.2/v0.3 (v0.4 removes the
  cabinet and opens the arched niche there), sooted
  firebox flags and a layered grey ash bed with charcoal crumbs, powder grain
  and damp variation. It is a visual layer only: Jolt colliders/poses, the
  camera, fire/smoke code and gameplay are untouched.
- **Arched wood niche (v0.4):** the freestanding dark-oak cabinet on four legs
  is gone. `env_render.hlsl` ray-marches a segmental-arched niche in the right
  wing (opening x 0.630…1.590 m, sill y 0.000, springline 0.430, rise 0.150,
  crown 0.580, back wall z −0.520), dressed by `envNicheSurround()`: flushed
  dressed-stone archivolt of 13 radial voussoirs with a keystone wedge and
  two-course bed-jointed jamb stones aligned to the brick courses. Interior
  lining is facade-aligned brick on the back wall, wrapped jamb brickwork and
  a radial brick barrel soffit, shaded as an interior (dim cool mouth fill,
  live fire bounce, corner/floor/arch AO). Six stepped limestone corbels are
  added to `envPropsSDF` (two per shelf at x 0.790 / 1.466). The room floor
  keeps its worn flagstone bond, loses the cabinet-foot AO/feet, and gains a
  bay-depth AO gradient. `firelight_render.hlsl` `RackPS` is the niche shelf
  wood shader (9 thick boards, kind 7: aged walnut/oak tone, 7.2 mm bevel,
  long/end grain, fibre, wear, analytic recess AO, live fire light), and
  `PSMain` attenuates key/fill/ambient/rim for stored spares by depth in the
  niche (held/hearth/burning logs keep the original rig). The geometry is
  visual SDF/ray-march plus the real Jolt shelf boxes; niche surfaces are not
  ray-traced against each other. Measured shelf tops and spare rows are listed
  in `reports/stage14-niche/REPORT.md` and re-probed by `tests/rack_niche_probe.cpp`.
- **Coal/cinder shading and calmer facade (v0.3):** the late `pieceMix` in
  `firelight_render.hlsl` replaces wood-grain char read with isotropic cinder
  fields, two-octave crust plates with bump-driven normal relief, fly-ash
  powder strongest on cooling crust, mineral speckles, and orange glowing
  windows/veins between plates. A fresh log resting on hot terminal embers
  gets a `+0.22·emberSeat·freshSeat` char blush at its contact seams. The same
  shader's `envBrick` and the exterior key/spill colours in `env_render.hlsl`
  are less saturated with softer bevels and darker, less cream ash;
  `final_renderer.cpp` makes bounce lights less orange and broadens the
  ember-bed light (`FB_EMBER_FLUX` 0.140, y 0.092, radius 0.085). These are
  shading/light changes only; the coal silhouette comes from the shared burn
  map above, not from a renderer-only remesh.
- **Adaptive high-resolution path (v0.3):** live windows on surfaces of at
  least 2560×1440 pixels default to a GPU-work controller in `final_game.cpp`.
  `FinalRenderer` renders the 3D targets (depth, HDR scene/fire, bloom chain)
  at `renderW_×renderH_`, while the LDR composite target, swap chain, staging
  and HUD layers remain native. `CompositeTrimPS` evaluates the 20×11
  emission trim once into a 1×1 R32_FLOAT target; native-output
  `CompositeScalePS` samples reduced targets with hardware bilinear
  filtering, optionally applies a bounded 5-tap unsharp at one source-texel
  radius to the scene only (`--render-sharpen`, default 0.30), and uses the
  same trim/highlight rolloff/tone map/gamma/vignette as `CompositePS`.
  The original `CompositePS` branch is untouched. No flag: native below the
  threshold, adaptive only at/above it (initial scale 0.500 on ≥0.8 of a
  3840×2160 surface, else 0.85; floor 0.25, ceiling 1.0). The controller reads
  GPU work = whole-GPU frame interval − composite interval from hardware
  timestamps in 0.5 s chunks, targets 12.5 ms, reduces proportionally when
  work exceeds 14 ms, and raises slowly only after six <10 ms evaluations at
  ≥59 fps with a 4 s lockout. Every resize/fullscreen toggle re-evaluates the
  policy. `--render-scale fixed:F | dynamic[:MIN[:MAX]] | native` and
  `--render-sharpen F` are the explicit test/debug hooks; `fixed:F` is the
  deterministic capture hook, `dynamic` is live only, and F12/`--capture`
  otherwise stay native at scale 1.0. Output/HUD stay native but the scaled
  3D scene is softer than native 4K; see the v0.3 release notes for measured
  quality and pacing tradeoffs.
- **HUD:** GDI+ draws the wordmark/status/rack caption/hint strip/panels into a
  cached bitmap/overlay. The caption reads `v0.4 · REALISTIC FIREPLACE`; the text follows the selected English/Russian
  UI language. Static portions are cached; burning-clock
  redraws are throttled (~10 Hz). `DrawHeldOverlay` draws the held-log marker
  while holding, or (when not holding) the point-select hover hint: a soft warm
  seam along the hovered spare's live pose plus a `ВЗЯТЬ ПОЛЕНО #id` tag.
  Every user-visible string comes from `src/i18n_strings.inc` (116 entries) in the
  language selected once at start (`i18n::SelectLanguage`: `--lang` >
  `FIRELIGHT_LANG` > Windows user UI language; Russian for `ru`, English
  otherwise). Logs, `--help` and CLI errors stay English. Status text counts FRESH fuel in the firebox (`FreshPlacedCount`,
  `FreshPlacedSettledCount`); terminal ash is not counted as placeable fuel.
  F12 and `--capture` compose the same HUD into the output PNG. HUD counts come
  from real physical membership (`RackRemainingCount`, `FireboxLogCount`);
  do not replace them with naive count formulas.

## 7. Asset pipeline and embedded archive

- **Runtime inventory:** `artifacts/runtime-bundle.json` lists 54 files:
  6 HLSL sources under `src/`, 17 splitwood runtime files, and 31 log_model
  files. It records byte count, SHA-256, group, and role for each. It is checked
  in so the build never reads files outside the repository.
- **Packing (`scripts/pack_assets.py`):** validates every inventory hash and
  byte count, also pins the four modified shaders (`firelight_render.hlsl`,
  `log_burn_char.hlsl`, `contact_fire.hlsl`, `env_render.hlsl`) by size and
  SHA-256, sorts entries by relative path, and writes:
  - `obj/assets.pak`: little-endian FLPAK1 header (magic, version, count,
    payload bytes, payload offset), sorted entry table (path length, offset,
    size, SHA-256, ASCII path), concatenated payload;
  - `obj/embedded_assets.rc`: `101 RCDATA "assets.pak"`;
  - `obj/embedded_pack_id.h`: pack SHA-256, file count, payload bytes, resource id;
  - informational manifest/files list in `obj/generated/`.
  No timestamps enter the archive. v0.4 produces 54 files, 94,661,426 payload
  bytes (+5,835 header/table; archive 94,667,261 bytes), pack SHA-256
  `fd732b75b00db0a0f5b8532ecb1120bf29998015a6d932736b09fc7992ea2600`
  (cache key `fd732b75b00db0a0f5b8532ecb1120bf`). The inventory is still the
  v0.2 baseline: 52/54 match, with `firelight_render.hlsl` and
  `env_render.hlsl` intentionally pinned at 81,673 B / 83,984 B in
  `pack_assets.py`.
  The splash JPEG is NOT in this pack: `assets/splash/splash.rc` compiles it
  separately as RCDATA 201 and the link adds that second resource object.
- **Build (`build.ps1`):** uses `vswhere.exe` to find the latest VS installation
  with the x64 C++ tools, imports `vcvars64.bat`, compiles `stage4_physics.cpp`
  with Jolt defines, runs the Python packer, compiles the resource with `rc.exe`,
  compiles the splash resource, compiles the remaining game sources (including
  `splash_screen.cpp`) with `/MT /std:c++20 /O2 /fp:precise`, links only Windows
  system libs plus `lib/Jolt.lib`, then builds the console selftest executable.
  Large intermediate resource objects are removed after a successful link.
- **Startup verification (`embedded_assets.cpp`):** locates RCDATA 101 in the
  module, verifies magic/version/count/payload size, and either reuses a cache
  whose marker/files match or extracts all files under
  `%LOCALAPPDATA%\Firelight\cache\<first-32-hex-of-pack-sha>` (with temp
  fallback; `FIRELIGHT_CACHE_ROOT` overrides the root for QA). Extraction uses
  per-file validation; failures report instead of silently using stale files.
  `FIRELIGHT_ASSET_DIR` selects an explicit unpacked/modded tree. Optional
  progress callbacks during verification and extraction feed the splash
  (`embedded_assets.cpp`). No runtime asset is read from beside the executable
  or current working directory by default, so the exe can run from an empty
  cwd/model.

## 8. Diagnostics and backend truth

`backend_probe.h/.cpp` is a static policy formatter, not a hardware or driver
probe. `DescribeBackend()` returns the fixed product facts and `BackendReport()`
writes:

```text
backend: physics=JoltPhysics-CPU active_physics=JoltPhysics-CPU render-policy=hardware-first-then-D3D11-WARP
backend: note="Physics is always JoltPhysics-CPU. Rendering uses hardware D3D11 when available and falls back to Microsoft WARP software rendering."
```

The module reads no environment switches and performs no adapter or driver
detection. Physics is CPU-only; no GPU-compute runtime is used, required, or
checked for. The live renderer reports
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
  v0.4 has 100 checks (v0.3's 98 plus the fire-wave telemetry gate and the
  soft-ash landing gate; the old log-jitter gate was rewritten in place for
  shared waves). `tests/fire_wave_flash.py` is the separate real
  image/telemetry fire regression around one shared wave. The diagnostic-only
  probes (`rack_niche_probe`, `rack_ray_probe`, `hearth_probe`) are not part of
  the exe or the suite.
- `tests/live_e2e.py` drives the real window (46 checks; the top-row pointer
  pins and settled rack poses were re-pinned for the niche); it starts the
  GUI with `--windowed 1440x810`, seed 7, `--lang ru`, `FIRELIGHT_BURN_SCALE=24`.
  `tools/proj.py` reproduces the renderer camera projection to pick aim points.
  `tests/shell_contract.py` + `tools/shell_probe.py` observe real Win32 window
  classes/styles/timings/foreground for the splash and fullscreen contract (46
  checks on the final exe; title prefix `Firelight v0.4 |`, class
  `FirelightV04Game`; the v0.4 pack hash and `burning-060` reference are pinned).
  `tests/i18n_e2e.py` covers the language log contract, paired RU/EN offscreen
  captures and splash/hover frames. `tests/warp_live_smoke.py` forces WARP
  through environment variables and reuses the `Live` driver; it was not rerun
  for v0.4. `tests/perf_drive.py` drives the real 4K fullscreen window
  for adaptive-profile evidence; `tools/perf_scale_summary.py`,
  `tools/upscale_metrics.py` and `tools/inspect_crop.py` parse its logs and
  measure scaled-vs-native quality.
- Ignored output directories (`bin/`, `obj/`, `qa-output/`, `captures/`,
  `reports/`, `/release/`) separate build/test products from source.

For commands, capture states, test expectations, and evidence rules see
[TESTING.md](TESTING.md) and [../AGENTS.md](../AGENTS.md).
