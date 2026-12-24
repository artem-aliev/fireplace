# Third-party notices

Firelight's original code and generated assets are licensed under the
source-available MIT + NO CLAUDE License (MITNC-1.0,
SPDX-License-Identifier: LicenseRef-MITNC-1.0; see [LICENSE](LICENSE)). It is
not an OSI-approved open-source license. The components and assets below are
third-party work and remain under their own licenses; the MITNC-1.0 terms do
not replace or alter those licenses.

## Jolt Physics v5.3.0

- Project: Jolt Physics v5.3.0 — <https://github.com/jrouwe/JoltPhysics>
- Copyright: Copyright 2021 Jorrit Rouwe
- License: MIT
- Files in this repository: `vendor/JoltPhysics-5.3.0/` (upstream source and
  documentation), `lib/Jolt.lib` (static x64 build), and
  `lib/JoltPhysics-5.3.0.LICENSE.txt`.
  - Use in Firelight: CPU rigid-body physics and convex-hull collision only.
    The library is statically linked into `Firelight.exe` (`/MT` build); no
    GPU-compute runtime is used.

Upstream MIT license text (`vendor/JoltPhysics-5.3.0/LICENSE`):

```text
Copyright 2021 Jorrit Rouwe

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

The vendored upstream tree also contains sample and benchmark data that is not
compiled into Firelight. Its own license files are retained in place, including
`vendor/JoltPhysics-5.3.0/Assets/LICENSE` (sample data included under the
project's MIT terms by permission of Guerrilla Games) and
`vendor/JoltPhysics-5.3.0/Assets/Racetracks/LICENSE.txt` (LGPL-3.0 for that
sample data). These sample files are not part of the Firelight executable.

## Poly Haven textures

- Provider: Poly Haven — <https://polyhaven.com/>
- License: CC0 1.0 Universal (Public Domain Dedication) —
  <https://polyhaven.com/license> — <https://creativecommons.org/publicdomain/zero/1.0/>
- Attribution is not required by CC0; it is provided here because the authors
  and source pages deserve credit and make provenance auditable.
- Source of record: [`assets/log_model/sources.json`](assets/log_model/sources.json)
  (download URLs, per-map checksums, license verification pages, dates, and
  author credits). The downloaded 1K/2K maps under
  `assets/log_model/textures/` and `assets/splitwood/models/textures/` are
  derived from or reuse these CC0 scans. Firelight modifies them only by
  sampling/processing them at runtime and in its procedural generation scripts.

| Poly Haven asset | Author credited in sources.json | Used for | Source |
|---|---|---|---|
| Pine Bark (`pine_bark`) | Dimitrios Savva | Round-log and split-log bark | <https://polyhaven.com/a/pine_bark> |
| Japanese Wooden Wall (`japanese_wooden_wall`) | Charlotte Baglioni | Charred-wood palette | <https://polyhaven.com/a/japanese_wooden_wall> |
| Medieval Red Brick (`medieval_red_brick`) | Rob Tuytel | Firebox brickwork | <https://polyhaven.com/a/medieval_red_brick> |
| Burned Ground 01 (`burned_ground_01`) | Rob Tuytel | Ash, charred ground, ember-bed surface | <https://polyhaven.com/a/burned_ground_01> |
| Rock Surface (`rock_surface`) | Amal Kumar | Stone surface | <https://polyhaven.com/a/rock_surface> |
| Sand 01 (`sand_01`) | Rob Tuytel | Hearth/sand detail | <https://polyhaven.com/a/sand_01> |
| Ash Veneer (`ash_veneer`) | Jenelle van Heerden | Fresh-wood fibre reference | <https://polyhaven.com/a/ash_veneer> |

All listed materials are recorded in `sources.json` as Poly Haven assets under
CC0 1.0 Universal. The `raw_wood_veneer` and `charred_wood` sets are retained in
the source tree even where a particular map is not part of the runtime pack.
CC0 imposes no attribution or share-alike requirement on Firelight's original
code, procedural shaders, or generated assets.

## Original Firelight work

Unless a file states otherwise, the Firelight C++/HLSL source, build scripts,
tests, tools, procedural split-wood and log-generation scripts, generated
meshes, baked maps, documentation, and screenshots/GIF are original project
work by the Firelight authors and are licensed under MITNC-1.0
(LicenseRef-MITNC-1.0). The media in `media/` is captured from the real
application executable; it is not third-party stock imagery.

## Platform components

Firelight uses Windows system APIs and libraries (Win32, Direct3D 11, DXGI,
D3DCompiler, WIC, GDI+, and the Windows CRT). These are provided by Windows
and are not redistributed in this repository. No external DLLs are required
next to `Firelight.exe` beyond the operating system's own components.

## Reporting a licensing concern

Please open a GitHub issue or contact the repository owner if you believe an
attribution or license statement is incomplete. We will correct verified
issues promptly.
