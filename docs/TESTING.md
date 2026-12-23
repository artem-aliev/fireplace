# Testing Firelight

Firelight's tests focus on three questions: does the real game loop behave,
does the rendered geometry agree with the physics, and do the same inputs
produce the same outputs? This document lists how to run each layer and what
its results do and do not prove. See [../AGENTS.md](../AGENTS.md) for the rules
about honest PASS/FAIL, independent visual review, and evidence.

## 1. Quick matrix

| Layer | Command (from repo root) | Needs GPU? | Needs visible desktop? | Typical scope / reference v0.1 result |
|---|---|---|---|---|
| Clean build | `powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Clean` | No (compile only) | No | Game exe + native selftest exe |
| Native selftest | `.\bin\FirelightSessionTests.exe --out qa-output\session-selftest.json` | No | No | CPU Jolt/session; **70 pass / 0 fail** on Stage VIII source |
| Pack verification | `py -3.12 scripts\pack_assets.py` or `--diagnose --log <file>` | No | No | 54 files, 94,597,933 payload bytes, deterministic pack SHA-256 |
| Real-window E2E | `py -3.12 tests\live_e2e.py` | Hardware recommended | **Yes** | **31 / 31** reference pass; picks, throws, ignite, burn, refuel, rekindle, reset |
| Forced WARP smoke | `py -3.12 tests\warp_live_smoke.py` | No (WARP on CPU) | **Yes** | **18 / 18** reference pass; slow, reduced scope |
| Deterministic captures | `--capture ... --state ...` (section 5) | Hardware or WARP | No for offscreen rendering | Real PNG frames; reference `burning-304` hash below |

The reference numbers describe the Stage VIII build used for v0.1 verification
on the RTX 3060 test host. If you change the source or thresholds, rerun and
update the docs/PR with **your** measured result; do not copy these numbers as
if they were your run.

## 2. Building

Prerequisites and the exact command are in [../README.md](../README.md#build-from-source).
`build.ps1` writes only inside `public-repo/bin/` and `public-repo/obj/`; both
are ignored by Git. It invokes the Python packer and pins the runtime inventory:
any unexpected shader/asset drift fails the build instead of producing a
half-stale embedded executable.

Useful switches: `-Clean` (remove `obj/` first), `-NoTests` (skip native test
exe), `-TestsOnly` (skip game exe/pack). The normal verification command is the
full clean build with no switches besides `-Clean`.

The built game exe is ~96.3 MB; the selftest exe is ~1.44 MB. MSVC GUI-subsystem
process invocation from PowerShell does not always wait; for capture commands
use the `cmd /c start "" /wait /b ...` form shown below, or run the console test
directly (PowerShell waits for console programs). Build output may carry
different PE timestamps/anonymous RTTI tags between rebuilds; do not use binary
SHA-256 alone as a behavior check.

## 3. Native selftest (CPU, deterministic)

```powershell
New-Item -ItemType Directory -Force qa-output | Out-Null
.\bin\FirelightSessionTests.exe --out qa-output\session-selftest.json
```

- Exit code 0 only when all checks pass; stdout includes per-check lines and
  `RESULT pass=70 fail=0`; `--out` writes machine-readable JSON including the
  check details. `--trace` adds per-step diagnostics for investigation.
  Use `qa-output\session-selftest.log` with PowerShell redirection if you need
  the complete output saved.
- It links `final_session.cpp` and `stage4_physics.cpp` with the real
  `lib/Jolt.lib` and drives a real `GameSession`/`stage4::World` at fixed steps.
  No window, GPU, embedded extraction, or input injection is involved. This is
  a core/gameplay test, not a rendering test.
- It takes roughly 30 seconds on the v0.1 reference machine and uses default
  1× burn scale. Do not set `FIRELIGHT_BURN_SCALE` for the native selftest; its
  600 s horizon assertions expect the normal clock.

**Coverage in the 70-check suite**

- Initial 15-log layout/settle, deterministic energy/pose digest, pickup with
  deterministic jitter and held body out of the solver, held collisions ignored,
  mouse aim-plane and arrow yaw/pitch quaternion rotations, bounds/clamps.
- Release with real velocity/tumble → flight → contact → sleep → in-hearth;
  scripted three-throw setup; ignite; exact ten-minute batch deadline; refuel
  timing; rekindle from warm embers; cold-ember non-rekindle; reset.
- **Stage VIII geometry/physics checks:**
  - `burn_collider_matches_visible_log_envelope_at_25_50_75_95_100` — live Jolt
    tight hull bounds vs rendered log envelope at each burn fraction; worst
    observed delta ~0.68 mm (Jolt convex radius).
  - `burn_collider_volume_mass_and_size_follow_the_remaining_hull` — volume
    and mass fractions (≈0.5055, 0.2536, 0.1113, 0.0482, 0.0377) and shrinking
    AABB diagonal.
  - `burn_hull_rebuild_is_deterministic` — two worlds with identical requests
    have equal shape revisions, bounds, poses, and mass.
  - `live_burning_logs_continuously_shrink_collider_and_rendered_dims_together`
    — real session from 60 s to 540 s: mean radial scale falls, total hull volume
    shrinks, render dimensions match effective pose dimensions, and the worst
    envelope delta was ~0.80 mm on the reference run.
  - `consumed_logs_leave_only_low_lump_colliders_matching_the_visible_coals` —
    all six consumed logs are low lumps (~3.77% volume or less), matching the
    rendered coal envelope; all 15 bodies asleep after settling.
  - `midburn_refuel_rests_on_the_visible_remaining_logs_not_on_air` — at 300 s a
    fresh log has real wood contact patches on the shrunken burning logs.
  - `lateburn_refuel_rests_on_the_visible_slab_not_on_the_old_full_hulls` — at
    540 s a fresh log contacts the slab, has zero wood contacts, and rests at
    slab height (no invisible old hull support).
- Some earlier checks were adapted when Stage VIII changed real physical rest
  positions (for example a late fresh log now rests on the slab and waits for
  collapsed lumps to settle). Those adaptations were justified by measured
  geometry, not unexplained tolerance loosening. If you change burn behavior,
  explain any check changes with such measurements.

## 4. Interactive E2E through the real window

These tests need a **visible interactive Windows desktop**, a normal user
session, and the built `bin\Firelight.exe`. They launch the real executable as
a subprocess, find its real window by PID/title, post Win32 input messages,
save real F12 frames, and read executable diagnostics. They are not headless
unit tests and should not run over a disconnected/locked desktop. Do not start
a second test while another one drives the app.

### Hardware profile

```powershell
py -3.12 tests\live_e2e.py
```

Defaults: 1440×810, seed 7, `FIRELIGHT_BURN_SCALE=24`, output in ignored
`qa-output/live/hardware-scale24/` and logs in `qa-output/logs/live/hardware-scale24/`.
Options include `--exe`, `--cwd` (use an isolated copy in an empty folder for
portability checks), `--width`, `--height`, `--seed`, `--burn-scale`, `--uncapped`,
`--strip-env`, `--env KEY=VALUE`, and `--slow-software`. See `--help`.

What the reference 31-check run covers:

1. Attach and inspect the initial window: 15 logs, all asleep/in-world; rack and
   hearth pose layout.
2. Real left-click picking from the 3D rack; held log follows the mouse on the
   hold plane and is out of Jolt; deterministic ±10° yaw jitter.
3. Arrow keys (yaw about world Y, pitch about camera-right) reach the renderer
   and match the title/session state; click, Space, and Enter throws use real
   release velocities/tumble; thrown logs settle asleep in the hearth.
4. Three spares placed → ignite → accelerated burn advances in real time.
5. While burning, the rack remains pickable; picking switches to wide aiming,
   throwing a fourth log enrolls it, extends the deadline by 600 s; after the
   original deadline the original six are consumed and the fresh log is the sole
   live member; extended batch eventually burns out with no flames.
6. From `BurnedOut`, a fresh spare thrown onto warm embers rekindles; burn clock
   continues (not reset); new log heats/burns while old ash stays terminal; its
   own ten-minute horizon completes; **R** resets to a fresh 15-log world.

The reference hardware run passed **31/31 checks, exit 0**. The burn acceleration
is 24×; this is an accelerated functional E2E, **not** a normal-speed gameplay
benchmark. The executable's heartbeat log reported 60.0 fps on the RTX 3060 at
1440×810 with vsync during the run. For real performance claims, measure with
burn scale 1.0 and report methodology (see AGENTS.md).

Outputs include `live-00-initial.png` through the final reset, mid-flight and
burning/refuel/rekindle frames, `live-e2e.json` with every check, the driver
log, and exe diagnostics. The public repo does not commit these generated
frames; attach the selected real frames/GIF needed for a PR as required by
CONTRIBUTING.md (GitHub PR attachments are fine; avoid bloating Git history).

### Forced-WARP smoke

```powershell
py -3.12 tests\warp_live_smoke.py
```

This sets `FIRELIGHT_FORCE_WARP=1`, uses 800×450 and the slow-software
wait/tolerance profile, and stops after the first
burnout and reset. It deliberately does not run the full 31-check refuel/
rekindle suite because software rendering is too slow for those wall-clock
windows. Expect it to take minutes even for 18 checks; the reference run passed
**18/18**. Do not infer general hardware speed or 60 fps from it. For WARP
deterministic captures, pass `--software-render` (or the environment switch)
and expect long render times.

## 5. Deterministic offscreen captures

Syntax:

```text
Firelight.exe --capture <out.png> --state <state>
  [--burn-time T] [--refuel-at T]
  [--aim-x X --aim-z Z --aim-yaw DEG --aim-pitch DEG] [--flight-steps N]
  [--width W --height H] [--seed F]
  [--exposure F --ember F --relief F]
  [--software-render] [--log <file>]
```

Width is 320–3840 and height 240–2160; the reference captures are 1600×900
(GPU). `--seed` defaults to 7, exposure/ember/relief to 1.0. `--capture` does
not touch the interactive window or require it to be visible.

From PowerShell at the repo root, a reliable invocation is:

```powershell
New-Item -ItemType Directory -Force qa-output | Out-Null
cmd /c start "" /wait /b .\bin\Firelight.exe --capture qa-output\burning-304.png --state burning --burn-time 304 --width 1600 --height 900 --seed 7 --log qa-output\burning-304.log
Get-FileHash .\qa-output\burning-304.png -Algorithm SHA256
```

The Stage VIII reference hardware build produces PNG SHA-256
`3b708f2aae546b932105abce82b680a90f47e38f6c2e591b84f9dec7d0428fea` for this
exact command (2,345,699 bytes). Other reference captures from `gp_capture.py`:

| Name | State / `--burn-time` | Reference PNG SHA-256 |
|---|---|---|
| `burning-000` | `burning`, 0 | `ec4aa329c0879c75e96884e0a9125ffd43d526c37db34e05c471b98e3467c995` |
| `burning-070` | `burning`, 70 | `0198d3bc9d655e492f19ef3921ef47aa3f7bd62b386e5c908e3b7a5bd06aa0d9` |
| `burning-304` | `burning`, 304 | `3b708f2aae546b932105abce82b680a90f47e38f6c2e591b84f9dec7d0428fea` |
| `burning-540` | `burning`, 540 | `a464066fb991de97ab5666d3bf3ce9e874051f892c26cce74f492e9659989780` |
| `burned-600` | `burned`, 600 | `01dd29eb333392d097b9a7aabc2f9d2ccd69b6704b1d92b13a41192fe0d7492c` |
| `refuel-620` | `refuel`, 620 | `1a1a898bd58b53c004470c630d0a214c05212e090884de0dfc40a9830bc45981` |

These hashes are exact only for the same source, hardware/driver/backend,
resolution, seed, and flags. A different GPU/driver or WARP can produce a
different PNG bitstream or pixel result; compare visually/regionally and record
which backend was used. The reference also re-ran `burning-304` in an independent
isolated copy and got the same hash, as did a rebuild of the public tree.

### Capture states

| State | What the script does before rendering |
|---|---|
| `empty` | Settles the initial world: 3 logs in the hearth, 12 on the rack; no log picked or thrown. |
| `held` | Picks the default front/top spare; poses it at the hold plane using `--aim-x/--aim-z` and `--aim-yaw/--aim-pitch` (defaults 0.10, 0.05, 96°, −8°). |
| `flight` | As `held`, releases with the real throw velocity/tumble, advances `--flight-steps` fixed steps (default 5), then renders the released pose. |
| `ready` | Runs the scripted three spare throws to settled logs; stops at `ReadyToIgnite` before ignition. |
| `burning` | Runs the ready script, ignites, advances the combustion clock to `--burn-time` (default 2.5 s) while still `Burning`. `burning-000` uses 0. |
| `burned` | Runs ready + ignite, steps until `BurnedOut` (~600.167 s), and if `--burn-time` exceeds the stopped burn clock, keeps cooling embers for the extra `T - burnClock` seconds. |
| `refuel` | Ignites, advances to `--refuel-at` (default 540 s), performs a scripted spare throw as a new burning log, then advances to `--burn-time` (default 620 s); must still be `Burning`. |
| `rekindle` | Burns the initial batch fully out, script-throws a fresh spare onto the warm embers, and advances to `--burn-time` (default 30 s after it rekindles); must be `Burning`; clock continues. |
| `refuelmulti` | Burns while adding five spares at 120/220/320/420/520 s at spread aim points; stops at `--burn-time` (default 620 s); must be `Burning`. |

`--flight-steps` accepts 0–600. `--aim-*` applies to `held`/`flight` (the
scripted later refuels have their own fixed poses in `final_game.cpp`). `--burn-time`
accepts 0–1800 s; `--refuel-at` accepts 1–1799 s. Invalid values/argument errors
exit with code 2; a capture that cannot reach its requested phase returns
non-zero and logs why. Always check exit code and log tail, not just for a PNG
file existing.

Example for a longer aging capture: `--state burned --burn-time 780` renders
after ~180 s of post-burnout ember cooling. A `burning` capture requested past
the batch deadline will not satisfy the "still Burning" condition.

## 6. Diagnostics, portability, and environment switches

These are real startup/diagnostic features; they do not require the interactive
window. Use `--log <file>` because Firelight is a GUI-subsystem exe:

```powershell
# From a PowerShell window; the cmd wrapper waits for exit and returns its code.
cmd /c start "" /wait /b .\bin\Firelight.exe --diagnose --log qa-output\diagnose.log
Get-Content qa-output\diagnose.log
```

On success the log includes:

```text
backend: physics=JoltPhysics-CPU active_physics=JoltPhysics-CPU render-policy=hardware-first-then-D3D11-WARP
backend: note="Physics is always JoltPhysics-CPU. Rendering uses hardware D3D11 when available and falls back to Microsoft WARP software rendering."
diagnose: PASS assets=54 files 94597933 bytes mode=embedded ... cacheState=... physics-backend=JoltPhysics-CPU render-policy=hardware-first-then-D3D11-WARP warp_forced=0
```

The process exits 0. `--diagnose` runs **before D3D initialization** and reports
this static policy; it does not query adapters/drivers or prove that a particular
GPU can create a device. The normal live/capture log's `renderer-backend` line
reports the D3D11 device actually selected.

| Environment variable | Use |
|---|---|
| `FIRELIGHT_FORCE_WARP=1` | Force WARP (same idea as `--software-render`). |
| `FIRELIGHT_SIMULATE_NO_GPU=1` | QA-only: skip the hardware device attempt and exercise automatic WARP fallback. |
| `FIRELIGHT_BURN_SCALE=<float>` | Accelerate only combustion clock for tests (clamped 0.01–1000); physics dt stays 1/60 s. Default 1.0. |
| `FIRELIGHT_CACHE_ROOT=<dir>` | Override cache root. Cache lands in `<dir>\Firelight\cache\<pack-hash>\`. |
| `FIRELIGHT_ASSET_DIR=<dir>` | Use an explicit unpacked/modded asset tree (layout `src\*.hlsl`, `assets\splitwood\models`, `assets\log_model`) instead of embedded extraction. |

**Portable smoke to run manually:** copy only `bin\Firelight.exe` into a fresh
empty folder, create a separate empty working directory, optionally set
`FIRELIGHT_CACHE_ROOT` to a test-owned path, run `--diagnose --log <outside>`
and a deterministic capture from that empty cwd, and confirm (a) exit 0/log
lines, (b) the exe folder contains only `Firelight.exe` afterwards, (c) the PNG
is produced, and (d) cache files are verified under the cache root. The Stage
VIII reference run verified 54 files/94,597,933 bytes and `cacheState=fresh`
then reuse in an independent isolated copy. `--software-render` gives a
reproducible compatibility run; it changes presentation only.

**No CUDA runtime or driver is required, used, or checked.** There is no GPU
physics backend: diagnostics report the static `JoltPhysics-CPU` physics policy
and the hardware-first/WARP render policy. WARP is a slow fallback and is not
suitable for normal play; see [GPU requirements for good performance](../README.md#gpu-requirements-for-good-performance).

## 7. Evidence standards and common traps

- **Wait for GUI processes.** PowerShell `& .\bin\Firelight.exe ...` may return
  immediately for a GUI-subsystem binary with an empty `$LASTEXITCODE`. Use the
  `cmd /c start "" /wait /b` form, Python `subprocess.run`, or poll for process
  exit/log completion. Empty exit status is not success.
- **Check the log tail and artifact hash**, not just file existence. A zero-byte
  log or a PNG from an older run is not evidence of the new run. Use fresh output
  paths/cache or clean them deliberately.
- **Do not run multiple instances that compete** for the same assets/cache or
  user attention during live E2E. Leave the user's own running game untouched.
- **Capture command quoting/paths:** passing relative `--capture`/`--log` paths
  resolves relative to the process cwd. `tests/live_e2e.py` resolves out/log dirs
  to absolute paths because it deliberately launches the exe from an arbitrary
  `--cwd`.
- **F12 timing:** F12 output is written to `--f12` (default cache-root
  `captures/f12.png`); in live E2E the driver deletes stale `live-f12-current.png`
  before each shot and reads its fresh frames/log. A file being present does not
  prove the screenshot reflects the attempted action; read the actual pose/log.
- **Captures vs live:** deterministic `--capture` never opens the interactive
  window and is the best regression baseline. It does not test Win32 picking,
  mouse ray, keyboard, HUD pacing, or real-time display. Live E2E is required for
  those. Conversely, a live run is not a deterministic full-burn substitute for
  the native selftest.
- **Performance:** capture elapsed time includes build/state stepping, shader
  compile, offscreen rendering, PNG encode, and extraction on first run. Do not
  present it as live fps. Use heartbeat/frame timing with stated settings for
  live claims; report warm-up, sample count, min/median/p95, vsync, GPU/driver.
- **Visual review:** open every cited frame. Use contact sheets only to select;
  inspect full-resolution captures for detail claims. Note that the HUD is
  Russian in v0.1 and accelerated-test timers are not real wall time.
- **Media provenance:** hero.gif is encoded from 12 real `reports/stage8-burnfix/live/hw-scale24`
  F12 frames via `tools/make_gif.py` (Pillow); the checked-in screenshots are
  byte-for-byte copies of the v0.1 reference captures. Keep the source frames,
  tool command, source exe/pack hash, and state with any PR GIF. Never substitute
  a mockup or AI image.

## 8. Optional GitHub Actions workflow

`.github/workflows/build.yml` runs on `windows-latest` for pushes and pull
requests: checkout, Python 3.12 setup, clean `build.ps1 -Clean`, native selftest
with saved JSON, and an isolated embedded `--diagnose` + small offscreen capture
smoke. It intentionally avoids claiming hardware GPU or WARP interactive E2E on
hosted runners. The workflow mirrors commands verified locally, but its first
run on GitHub-hosted infrastructure is still subject to runner image/toolchain
availability; do not claim a remote CI pass that you have not observed. Check
the Actions log for the real result.
