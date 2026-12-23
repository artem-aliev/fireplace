# Changelog

All notable changes to Firelight are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and releases use
[Semantic Versioning](https://semver.org/) once the prototype matures.

## [Unreleased] — Stage IX “Rekindle” refresh

### Changed

- Burning wood becomes progressively less elastic: restitution falls from 0.02
  to zero, friction and damping rise, late speed caps are lowered, and
  contact restitution combines as a minimum so fresh wood or stone cannot
  re-energise a coal. Anchored ash clods at the late stages become a fused
  static bed until their next staged rebuild, eliminating coal jumps when a
  fresh log lands on them.
- Early charring is no longer a uniform veil: a contact-hotness field from the
  real Jolt contacts drives an anisotropic, fibre-following scorch front with
  unburnt wood between hot spots; carbonisation converges only in later burn.
- The front wall, arch returns and mantel share one masonry course frame with
  aligned mortar joints, bevel/cavity shading, rounded arris highlights and
  moulded stone details. The rack is rendered as chamfered dark-walnut boards
  with posts, rails, cleats and pegs; spare logs are seasoned grey-brown.
- Removed the unused diagnostic CUDA probe and documented hardware GPU
  requirements for good performance. CUDA is not used or checked.
- Release asset refreshed; embedded pack is 54 files / 94,614,439 payload bytes.

## [0.1] — 2026-12-22

First public prototype release, **Stage IX “Rekindle”**. Windows x64 single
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
  can be rekindled. `R` resets the world.
- Deterministic offscreen captures (`--capture`, `--state`, fixed-step clock,
  seeded scene) and a posted-Win32-message live E2E suite.
- **Stage VIII collider-synchronized burn deformation:** `World::setLogBurn`
  rebuilds each burning log's `ConvexHullShape` from the rendered mesh's own
  vertices with the same axial/radial affine scales the vertex shader uses.
  Mass and inertia follow the remaining hull. Flames, sparks, hot-top lights,
  and heat input use Jolt contacts and effective log dimensions rather than a
  visual-only shrink. At consumption a log leaves a low dynamic coal-lump hull
  (42% length, 30% radius, about 3.8% volume) instead of a full-size ghost.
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
  physics backend; CUDA is not used, required, or checked for.
- Native session selftest expanded to 70 checks, including hull-vs-rendered
  envelope agreement, volume/mass fractions, deterministic rebuilds, mid-burn
  support on remaining logs, and late-burn support on the hearth slab.
- Public documentation: English and Russian READMEs, architecture and testing
  guides, setup/contribution rules, PR/issue templates, Apache-2.0 license,
  Jolt MIT notice, Poly Haven CC0 credits, and real-capture hero/screenshots.
  Both READMEs include a **GPU requirements for good performance** section:
  hardware Direct3D 11 Feature Level 11.0 is strongly recommended; the
  validated RTX 3060 12 GB reference host measured about 59–60 FPS during
  cooling/burning at 1440×810 with vsync; WARP starts without a GPU but only
  reached about 0.2–3 FPS and is not suitable for play. No universal minimum
  FPS is claimed.

### Changed

- Refreshed the v0.1 release asset: removed the unused CUDA driver check and all
  associated diagnostic fields, CLI/log strings, environment switches, tests,
  and CI settings. `--diagnose` now reports only the static
  `JoltPhysics-CPU` physics policy and hardware-first/WARP render policy, with
  no runtime probing. Rendering, shaders, and physics behavior are unchanged.

### Known limits

- Visuals are a stylised real-time prototype, not photorealistic or path
  traced. The v0.1 HUD text is Russian only.
- Burn deformation is a deterministic heuristic shrink-to-lump with one convex
  body per log; it is not a fracture, fragmentation, or combustion-chemistry
  solver.
- Because colliders contract, the pile may slide or roll during the burn; a
  late refuel can come to rest on the slab next to tiny lumps. This is real
  support by visible geometry, not a floating log.
- WARP software rendering is far slower than hardware D3D11 and is not suitable
  for smooth interactive play; no 60 fps WARP claim is made.
- Validated hardware is one RTX 3060 12 GB machine. Integrated GPUs were not
  tested and may be slow; other discrete GPUs were not validated. A comparable
  discrete Direct3D 11 GPU is recommended for 1080p play, not a guaranteed
  minimum specification.
- The executable is unsigned. Windows SmartScreen may warn on first launch.
- Tested reference hardware is one Windows machine with an NVIDIA RTX 3060
  12 GB; no broad GPU compatibility or performance matrix is claimed.

[0.1]: https://github.com/artem-aliev/fireplace/releases/tag/v0.1
