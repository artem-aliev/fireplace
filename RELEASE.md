# Firelight v0.1 — Stage VIII Rekindle

First public prototype release. Portable Windows x64 single executable; no installer or external runtime files.

- 3D Jolt Physics: pick, aim, throw, collide and refuel split firewood.
- About ten minutes of burning per batch; logs shrink with matching colliders and become ember lumps.
- Refuel while burning, or rekindle from warm embers after burnout.
- Contact-rooted volumetric fire, smoke, warm bounce lighting, HDR bloom and deterministic captures.
- Hardware Direct3D 11 (Feature Level 11.0) is strongly recommended for playable performance. On the validated NVIDIA GeForce RTX 3060 12 GB reference host, prior measured runs at 1440×810 with vsync ran at about 59–60 FPS during cooling and burning. A discrete Direct3D 11 GPU of comparable class is recommended for 1080p; integrated GPUs are untested and may be slow. The automatic Microsoft WARP software fallback starts without a hardware GPU but was observed at only about 0.2–3 FPS and is not suitable for playing. Physics is always Jolt on the CPU (a tiny share of frame cost compared with rendering). CUDA is not used, required, or checked for.

This refreshed v0.1 asset removes the unused diagnostic-only CUDA driver check. Rendering, shaders, and physics are unchanged.

**Asset:** `Firelight.exe` (96,352,256 bytes)

**SHA-256:** `c1447f76375e94254bbff9967132f4bfd2572d55d0a19867a443658192571414`

Known limitations are documented in README.md and README.ru.md: stylized coal remnants, one convex rigid body per log, no fracture solver, slow WARP fallback, unsigned executable. Contributions improving realism are welcome; see CONTRIBUTING.md and include a short GIF from the real app.
