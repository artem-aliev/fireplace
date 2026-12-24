# AGENTS.md — working rules for Firelight contributors (human and AI)

These rules come from the development of Firelight up to v0.4. They replace
older prototype notes that referred to removed experiments, stale controls, or
documents outside this repository. Read this file, [docs/TESTING.md](docs/TESTING.md),
and [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) before changing code.

## 1. Mission and honesty

Firelight is a real-time fireplace prototype for Windows. The goal is a
convincing, interactive fire with coherent physics — not a checklist of
features or a wall of impressive adjectives.

- Call it a **prototype** until independent evidence supports a stronger claim.
  “Photorealistic”, “exact simulation”, “physically accurate”, and “production
  ready” require proof that matches those words.
- A title, log line, comment, TODO, plan, or generated report heading is **not**
  a PASS. PASS comes from an assertion reading actual session/physics/output
  state, an artifact that was produced by a real run, and a reviewer verifying it.
- Never invent measurements, hashes, screenshots, frame rates, compatibility,
  license permissions, or test results. If something was not run, write “not
  run” or leave it out.
- State the environment with every result: commit/build hash, OS, GPU/backend
  (hardware D3D11 or WARP), resolution, seed, test flags, and exit code. Keep
  hardware, WARP, and CPU-only native results separate.
- When a limitation is known (shrink-to-lump burn, heuristic curve, Russian HUD,
  slow WARP, unsigned build), keep it visible in user docs and release notes.

## 2. Ownership, scope, and independent QA

- Stay inside the paths assigned to your task. Do not edit another agent's or
  contributor's owned files just to make your own test pass. Report needed
  cross-scope changes to the integrator.
- Generated output goes to ignored paths: `bin/`, `obj/`, `qa-output/`,
  `captures/`, `reports/`. Never commit executables, object files, PDBs, logs,
  caches, archives, or raw QA dumps.
- **QA owns test reports/artifacts**; implementation authors own production
  code/assets. QA should prefer reproducible commands and captured evidence over
  editing the implementation. If QA fixes a test bug, say so explicitly.
- **Visual QA is independent.** For visual claims, open every evaluated frame
  with an image-viewing tool and judge the real pixels. Do not accept an image
  because a log says it was saved, a filename looks right, or the author says it
  looks good. Authors may inspect their work, but do not self-certify final
  realism. Do not inflate scores to be polite.
- The integrator (or delegated release owner) reviews the final diff, reruns
  relevant checks, and decides what is merged/tagged. An agent finishing its
  local task is not acceptance of the whole release.

## 3. Build and reproducibility

- Build from the repository root with:
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Clean
  ```
  It must produce `bin/Firelight.exe` and `bin/FirelightSessionTests.exe` and
  write only inside this checkout. See the README for prerequisites (MSVC Build
  Tools 2022 x64, Windows SDK, Python 3.9+, 3.12 recommended).
- Keep the build self-contained: static CRT (`/MT`), static `lib/Jolt.lib`, no
  new runtime DLL dependencies. Do not depend on files outside the repo.
- `scripts/pack_assets.py` is deterministic and intentionally strict. It checks
  the 54 runtime files (6 HLSL, 17 splitwood, 31 log_model; v0.4 payload
  94,661,426 bytes) against the v0.2 `artifacts/runtime-bundle.json` and pins
  the four editable runtime shaders separately. In v0.4 two of them
  intentionally differ from that inventory (52/54 match): `firelight_render.hlsl`
  carries the niche shelf/wood shader, recessed-rack attenuation and adaptive
  composite entry points, and `env_render.hlsl` carries the arched stone niche,
  brick lining and corbels over the v0.3 calmer facade. Pack SHA-256 is
  `fd732b75b00db0a0f5b8532ecb1120bf29998015a6d932736b09fc7992ea2600`
  (54 files, 94,667,261-byte archive including header/table).
- If you deliberately edit a runtime shader/asset, update the inventory and the
  pinned size/SHA-256 in `pack_assets.py` together, rebuild, verify the pack
  hash, and record the intentional change. Never “fix” a pack error by copying
  stale files or deleting the check.
- A local rebuild may not be byte-identical to another rebuild (PE timestamp
  and compiler-generated anonymous-namespace RTTI names are common sources).
  Do not claim binary reproducibility from size alone. For behavior, compare
  the embedded pack hash, test results, and rendered output. Exact PNG hashes
  are valid only when source, backend, driver, resolution, seed, and flags match.
- After any build-script or layout change, test the exact documented command
  from a clean checkout/root. If commands or outputs change, update both
  READMEs, `docs/TESTING.md`, this file, and CI together.

## 4. Physics ↔ rendered geometry invariant

The collider-synchronized burn model exists because a previous version shrunk
the mesh in the vertex shader and detached visual chunks while Jolt kept
full-size original hulls.
The result was floating logs, fake supports, and flame roots disconnected from
the visible surface. Do not repeat that class of bug.

- **One deformation, one source of truth.** `world::World::burnDeformFor(t)`
  defines the burn scale. Jolt hulls are rebuilt by `World::setLogBurn(id, t)`
  from the same extreme vertices and mesh→body transform; the renderer receives
  the same effective dimensions. Do not add a second visual shrink curve, a
  hidden vertical drop, a “grounding” offset, or a post-hoc visual contact
  remap to hide a stale collider.
- When a collider changes, update mass/inertia from the remaining hull, wake
  affected bodies, and let Jolt regenerate contacts. Flames, sparks, lights,
  heat, and scorch kernels must use real contacts/effective dimensions. A cooked
  constant that only looks right at one screenshot is not acceptable.
- A consumed log must not retain its original full-size hull. It stays as a low
  dynamic coal-lump body that can support others. Since v0.3 the shared late
  radial curve retains more bulk (`1 − 0.70k + 0.26k²`, terminal axial×radial
  0.42×0.56, ~13.2% hull volume): early/mid burn is unchanged, the terminal
  lumps are thicker and stubbier, and the mesh stays an affine wedge rather
  than rounded cinders. Never add a renderer-only curve or tone down the jitter,
  support or envelope gates. The native suite is 100 checks on v0.4 (fire-wave
  telemetry and soft-ash landing added; the shared-wave log gate rewritten in
  place); terminal volume/radius pins and envelope bounds retain measured
  evidence.
- **Test bounds against the actual hull vertices**, not just Jolt's generic
  `GetWorldSpaceBounds` (it transforms the local AABB and over-estimates rotated
  tapered logs). Add tests for collider-vs-rendered envelope at multiple burn
  stages, volume/mass fractions, determinism, and real support cases (mid-burn
  on remaining logs, late-burn slab contact, refuel/rekindle).
- Do not “improve” results by loosening a geometric tolerance or rewriting the
  reference script. If physical behavior legitimately changes (for example a new
  support location), explain the measured geometry and adapt the expectation
  with evidence.
- If watching the real window reveals jitter, oscillation, flicker, or popping
  caused by your rebuild/update path, that is a real defect. Measure it, fix the
  interaction between physics updates, render state, and camera timing, and
  include a real live GIF showing before/after.

## 5. Determinism, captures, and visual evidence

- The simulation advances by fixed 60 Hz steps with a seeded deterministic RNG.
  Never use wall-clock time, OS randomness, hash-map iteration order, or
  uninitialized memory in simulation/physics decisions. `FIRELIGHT_BURN_SCALE`
  may accelerate only the combustion clock for tests; physics dt stays fixed.
- `--capture <png> --state ... --width ... --height ... --seed ...` renders
  offscreen deterministically. Re-run the same command and compare SHA-256.
  Record the build/pack hash and hardware/WARP backend. A repeat hash on one
  machine is not proof of cross-driver or cross-platform determinism.
- Use real captures or live F12 frames only. **Never use AI-generated images,
  stock renders, procedural diagrams, or borrowed frames as evidence of the
  app's appearance.** Labels/diagrams are fine in reports as long as clearly
  separate from raw captures; GIF evidence must encode untouched real frames
  (resizing/encoding allowed).
- Open the PNG/GIF frames you cite. Contact sheets are selection aids; inspect
  full-resolution frames for claims about detail. Do not cite sheet filenames
  or report JSON as if you visually reviewed pixels you never viewed.
- Keep raw captures and logs with hashes; note the exact command in the PR/report.
  Capture states are documented in [docs/TESTING.md](docs/TESTING.md).
- When fixing a visible defect, capture both before and after from comparable
  camera/state/seed. State whether burn clock acceleration was used; never
  present accelerated test timing as real-time performance.

## 6. Testing with real input and honest E2E

- Native selftest (`bin\FirelightSessionTests.exe --out qa-output\session-selftest.json`)
  covers deterministic physics/gameplay quickly. Run it after every change to
  `src/`, build flags, Jolt defines, or asset pins. Expect exit code 0 and the
  documented check count; do not edit the count or suppress failures.
- Live tests (`py -3.12 tests\live_e2e.py`, `py -3.12 tests\warp_live_smoke.py`)
  must drive the real executable window through actual posted Win32 mouse/key
  messages and read F12 PNGs plus executable diagnostics. A scripted direct call
  into session internals is a unit test, not proof of input/picking/camera/HUD.
- Verify behavior transitions from real state in logs/screenshots/title fields
  backed by the session (`placed`, `settled`, `heat`, `burnClock`, `fuelEnd`,
  `burning`, `consumed`, pose/Jolt values), not from a hard-coded wait alone.
- E2E tests require a visible interactive Windows desktop. Do not run them
  concurrently with another instance using the same focus/resources unless the
  test is designed for it. Close the tested window cleanly and confirm no
  orphaned processes remain. Use isolated exe copies and empty working dirs for
  portability checks.
- Add a regression check for every bug fix when feasible. It should fail on the
  old behavior and pass on the fix. Keep the old passing checks intact; explain
  any intentional threshold change in the PR.
- Keep backend diagnostics truthful: they report the static physics/render
  policy. Do not add hardware, adapter, or driver probes to startup or
  `--diagnose`, and do not add flags that pretend to select a compute backend.
- For large runs, record exit codes, runtime, counts, and artifact paths. Do not
  busy-wait on a job forever: collect results, set reasonable timeouts, and
  report a hang/blocker instead of turning it into PASS.

## 7. Portability and backend truth

- `Firelight.exe` is a single GUI-subsystem executable with all 54 runtime files
  embedded. First launch unpacks and verifies them under
  `%LOCALAPPDATA%\Firelight\cache\<pack-hash>` (or `FIRELIGHT_CACHE_ROOT`
  override; temp fallback). Nothing may be written beside the exe.
- Test portability from an isolated copy in an empty working directory when you
  touch embedding, asset loading, cache logic, or startup. `--diagnose --log
  <file>` must report pack hash/count/payload and the active backend policy.
- Hardware D3D11 is tried first; WARP is the automatic/forced software fallback.
  Never promise 60 fps or “same speed” on WARP. It is extremely slow (about
  0.2–3 fps observed across prior tests, including about 0.5 fps while burning
  at 800×450 on the reference host); its smoke test is reduced and has extended
  timeouts. A WARP screenshot has a different performance profile from
  hardware, even if it shows the same feature. Keep the READMEs clear that a
  hardware Direct3D 11 GPU is strongly recommended for playable performance.
- **Physics is CPU-only.** No GPU-compute runtime or driver is used, required,
  loaded, or checked; there is no GPU physics or render-compute backend, and no
  detection code, flags, log fields, or tests for one. All physics is
  `JoltPhysics-CPU`, always. Diagnostics must describe that static policy
  without probing hardware or drivers.
- Keep Jolt compile defines aligned with `lib/Jolt.lib` (AVX2/AVX/SSE4/FMA etc.).
  Changing them requires matching library rebuild/replacement and a documented
  CPU requirement. Do not silently add architecture-specific requirements.

## 8. Performance measurements

- Measure before and after on the same machine/backend/resolution/settings.
  Record warm-up, sample count, min/median/p95 (and fps only if clearly
  defined), frame count/time window, GPU driver, and whether vsync was on.
- Distinguish offscreen render time, live frame pacing, HUD redraw cost, and
  physics fixed-step time. Do not quote a single best frame as stable fps.
- `FIRELIGHT_BURN_SCALE=24` changes how fast the fire evolves, not the physics
  dt; it does not turn an accelerated E2E into a normal-speed benchmark.
- Do not accept a universal performance regression for a visual improvement
  without measuring and stating the tradeoff. Do not hide a regression by
  removing quality settings silently; make any tradeoff explicit in docs.
- Do not invent a universal minimum GPU or minimum-FPS guarantee. The validated
  v0.1 hardware is one RTX 3060 12 GB host (1440×810, vsync, cooling/burning
  about 59–60 FPS in prior measured runs); integrated GPUs are untested and may
  be slow. State these limits when adding performance guidance.

## 9. Change and PR quality

- Small, scoped changes are required. One logical fix/feature with its tests,
  docs, evidence, and minimal formatting noise. No drive-by refactors mixed
  with a visual fix.
- **Every PR/MR must include a short GIF from the real app showing the changed
  behavior**, plus brief before/after notes and a relevant metric. Use
  `tools/make_gif.py` or equivalent on real captures/live frames. Pure docs or
  non-visual internal changes must say why no visible difference exists and
  attach test/log evidence instead.
- Include the exact commands, build hash, backend, and results in the PR body.
  Use the template in `.github/pull_request_template.md`; link related issues.
- If you add or change third-party code/assets, update
  [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)/`NOTICE` and ensure license
  compatibility. Keep upstream license files intact under `vendor/`. Original
  contributions are licensed under the repository's source-available MITNC-1.0
  (MIT + NO CLAUDE License, SPDX `LicenseRef-MITNC-1.0`; see `LICENSE`); it is
  not OSI-approved. Generated assets/captures are original project work unless
  stated otherwise.
- Never commit secrets, credentials, SSH keys, private tokens, personal paths,
  raw private logs, or unsanitized reports. Scan the staged diff and filenames
  before committing. Do not weaken `.gitignore` to sneak outputs in.
- Code style: C++20/Win32 conventions already in each file; HLSL SM5 compatible;
  clear invariants and units in comments (metres, seconds, degrees vs radians).
  Update related comments, tests, and docs with behavior. Both READMEs stay in
  sync; add a `CHANGELOG.md` entry for user-visible changes.

## 10. Automation and agents

- Follow the task's explicit ownership and pause/continue instructions. Report
  blockers and scope conflicts early; do not push remote or change global
  configuration unless explicitly authorized.
- Before deleting/moving anything, verify the resolved absolute path is the
  intended one. Do not use wildcards on computed paths. Prefer reproducible
  scripts over ad-hoc destructive commands.
- Keep tool runs bounded with timeouts; collect outputs and exit codes. An
  empty exit code/output from a GUI-subsystem process does not prove success.
  Use `cmd /c start "" /wait /b ...` or an equivalent that waits and check the
  log/artifact. Clean up any process you started; never kill the user's own
  Firelight instance.
- Sandbox denials are blockers to report, not invitations to bypass security.
  Never ask for or print passwords/one-time codes.
- Do not create commits, tags, releases, or remote pushes on behalf of another
  owner without the assigned scope. When authorized:
  - Confirm `git status --short` contains no unexpected files/outputs and no
    executable is staged.
  - Use local git identity `artem-aliev` / `artem.aliev@gmail.com` unless told
    otherwise.
  - Make a focused commit, create the agreed tag only on the verified commit,
    and leave remote push/release upload to the lead unless explicitly assigned.
  - Attach release executables, checksums, `LICENSE`, `NOTICE`, and
    `THIRD_PARTY_NOTICES.md` to the GitHub Release — not to Git history.
- Before calling a release ready, rerun `build.ps1 -Clean`, the native selftest,
  relevant deterministic captures/E2E, check the final diff, verify license and
  third-party notices, review the media you cite, and hash the release exe.

## 11. Definition of done for a code change

- Build succeeds from the clean documented command; expected binaries exist.
- Relevant tests pass with real assertions and reproducible evidence; a
  regression case was added or updated for a bug fix.
- Deterministic captures were inspected where visuals changed; real GIF is in
  the PR; before/after metrics are recorded.
- Physics and rendered dimensions/contacts remain the same source of truth;
  bounds/contact tests cover changed geometry.
- Portability (single exe, empty cwd, hardware/WARP, CPU-only Jolt truth) is
  unaffected or explicitly tested and documented.
- Both READMEs, `CHANGELOG.md`, architecture/testing docs, pinned hashes, and
  licenses/notices are updated when affected.
- The diff is reviewed; no secrets, private paths, generated binaries, or QA
  dumps are staged. The integrator decides whether it is accepted and released.
