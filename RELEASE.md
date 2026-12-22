# Firelight v0.1 — Stage VIII Rekindle

First public prototype release. Portable Windows x64 single executable; no installer or external runtime files.

- 3D Jolt Physics: pick, aim, throw, collide and refuel split firewood.
- About ten minutes of burning per batch; logs shrink with matching colliders and become ember lumps.
- Refuel while burning, or rekindle from warm embers after burnout.
- Contact-rooted volumetric fire, smoke, warm bounce lighting, HDR bloom and deterministic captures.
- Hardware Direct3D 11 with automatic WARP software fallback; physics is always Jolt CPU. CUDA is not required and not used.

**Asset:** `Firelight.exe` (96,357,888 bytes)

**SHA-256:** `
a0bb0c3dae949cc232c7c77a77e023643bba34554781abc90839f2543dc3d400
`

Known limitations are documented in README.md and README.ru.md: stylized coal remnants, one convex rigid body per log, no fracture solver, slow WARP fallback, unsigned executable. Contributions improving realism are welcome; see CONTRIBUTING.md and include a short GIF from the real app.
