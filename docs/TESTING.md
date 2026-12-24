# Testing Firelight

Firelight's tests focus on three questions: does the real game loop behave,
does the rendered geometry agree with the physics, and do the same inputs
produce the same outputs? This document lists how to run each layer and what
its results do and do not prove. See [../AGENTS.md](../AGENTS.md) for the rules
about honest PASS/FAIL, independent visual review, and evidence.

## 1. Quick matrix

| Layer | Command (from repo root) | Needs GPU? | Needs visible desktop? | Typical scope / reference v0.4 result |
|---|---|---|---|---|
| Clean build | `powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Clean` | No (compile only) | No | Game exe + native selftest exe |
| Native selftest | `.\bin\FirelightSessionTests.exe --out qa-output\session-selftest.json` | No | No | CPU Jolt/session; **100 pass / 0 fail** (about 10 s); run twice with byte-identical JSON on the final exe |
| Pack verification | `py -3.12 scripts\pack_assets.py` or `--diagnose --log <file>` | No | No | 54 files, 94,661,426 payload bytes, pack SHA-256 `fd732b75…`; inventory 52/54 with two intentional shaders |
| Real-window E2E | `py -3.12 tests\live_e2e.py` | Hardware recommended | **Yes** | **46 / 46** named checks on the final v0.4 exe, launched with `--lang ru`; point-select, burn, refuel, rekindle, R refill, cold restart; see `reports/stage14-final/` for timing and notes |
| Shell contract | `<python with Pillow> tests\shell_contract.py --exe bin\Firelight.exe --out reports\shell-contract` | Hardware recommended | **Yes** | **46 / 46** on the final exe; splash early/cleanup, default borderless fullscreen, F11/Alt+Enter toggles, `--windowed`, `--no-splash`, error paths; v0.4 title prefix/class and pack/capture pins |
| Forced WARP smoke | `py -3.12 tests\warp_live_smoke.py` | No (WARP on CPU) | **Yes** | Not rerun for v0.4; prior-version reference only |
| i18n E2E (`tests/i18n_e2e.py`, Pillow) | `<python-with-Pillow> tests\i18n_e2e.py --exe bin\Firelight.exe --out reports\i18n` | Hardware recommended | **Yes** for splash/hover; offscreen lang/captures headless | language selection contract, paired RU/EN captures, RU/EN splash PrintWindow previews, paired hover F12 |
| Deterministic captures | `--capture ... --state ...` (section 5) | Hardware or WARP | No for offscreen rendering | Native v0.4 1600×900 niche/burning frames; v0.1–v0.3 hashes below are historical |

The reference numbers describe the final v0.4 build used for verification
on the RTX 3060 test host; this run's exe hash, counts and logs are in
`reports/stage14-final/`. If you change the source or thresholds, rerun and
update the docs/PR with **your** measured result; do not copy these numbers as
if they were your run.

## 2. Building

Prerequisites and the exact command are in [../README.md](../README.md#build-from-source).
`build.ps1` writes only inside `bin/` and `obj/` of the checkout; both
are ignored by Git. It invokes the Python packer and pins the runtime inventory:
any unexpected shader/asset drift fails the build instead of producing a
half-stale embedded executable.

Useful switches: `-Clean` (remove `obj/` first), `-NoTests` (skip native test
exe), `-TestsOnly` (skip game exe/pack). The normal verification command is the
full clean build with no switches besides `-Clean`.

The built v0.4 game exe is ~96.9 MB; the selftest exe is ~1.57 MB. The build
removes the large intermediate resource objects after linking. MSVC GUI-subsystem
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
  `RESULT pass=100 fail=0`; `--out` writes machine-readable JSON including the
  check details. `--trace` adds per-step diagnostics for investigation.
  Use `qa-output\session-selftest.log` with PowerShell redirection if you need
  the complete output saved.
- It links `final_session.cpp` and `stage4_physics.cpp` with the real
  `lib/Jolt.lib` and drives a real `GameSession`/`world::World` at fixed steps.
  No window, GPU, embedded extraction, or input injection is involved. This is
  a core/gameplay test, not a rendering test.
- It takes roughly 10 seconds on the reference machine and uses default 1× burn
  scale. Do not set `FIRELIGHT_BURN_SCALE` for the native selftest; its golden
  per-log duration assertions expect the normal clock.

**Coverage in the 98-check suite (70 earlier + 21 burn/gameplay + 7 language/catalogue added in v0.2)**

- Initial 15-log layout/settle, deterministic energy/pose digest, pickup with
  deterministic jitter and held body out of the solver, held collisions ignored,
  mouse aim-plane and arrow yaw/pitch quaternion rotations, bounds/clamps.
- Release with real velocity/tumble → flight → contact → sleep → in-hearth;
  scripted three-throw setup; ignite; exact ten-minute batch deadline; refuel
  timing; rekindle from warm embers; cold-ember non-rekindle; programmatic reset.
- **v0.2 mass-sized burn (adds 4 checks and updates the timing expectations):**
  the duration mapping is monotone, a clamped power law inside its guards and
  falls back to the reference for invalid mass; the 15 shipped logs' durations
  follow their real hull mass (kindling 364.18–369.92 s, quarter ash
  530.39–547.45 s, quarter oak 566.71–585.50 s, half-split birch
  773.71–823.61 s); every enrolled log uses the pow-1.30 curve of its own
  duration; the six-log batch finishes one by one at
  365.42/530.55/547.60/585.65/773.85/791.97 s instead of together at 600 s.
  Refuel/rekindle deadlines become `bornAt + that log's own duration`.
- **v0.2 gameplay (adds 17 checks):** R before ignition re-stacks only the rack;
  R while burning keeps all six members' thermal state, clocks and poses;
  R after burnout recycles exactly the three spent rack-origin logs into
  pristine spares while keeping the three hearth-origin ashes bit-equal; a
  recycled spare thrown back rekindles the preserved ember bed; R during a
  later burning phase recycles three spent rack logs while the live log burns
  on; point-select finds visible spares, picks exactly the pointed id (not only
  the default top log), and ignores hearth logs, ash and empty space; five
  consecutive batches run on ONE world through R refill and burnout, followed
  by a sixth batch (bt ≈ 3134.6 s after five batches, 3720.2 s after six).
- **v0.2 language/catalogue (adds 7 checks):** `--lang auto|ru|en` request parsing
  and invalid-value rejection; Windows UI classification (LANG_RUSSIAN or a
  preferred tag with primary subtag `ru` → `ru`, else `en`, incl. `uk-UA` and
  `bur-RU`); precedence CLI > env > Windows with invalid env ignored; selection
  log format for auto/env/CLI; catalogue completeness (116 strings: English
  column contains no Cyrillic, Russian is Russian, no empty strings); spot
  wording; `SetCurrent` switches every caller.
- **v0.4 stability (98 -> 100 checks); merged with the niche and re-measured:**
  - `shared_collapse_waves_keep_logs_quiescent_between_waves_no_microtremble`
    (rewrites the old log-jitter gate in place): 47,518 fixed steps, logs are
    rebuilt only on shared 32 s waves; asserts multi-log wave steps, fewer
    revisions than stages (99 < 120), wake bursts <=158, awake fraction
    <=2.5 %, quiescence >=97 %, shortest quiet >=12 s, no awake step >2 s
    after a rebuild, no unattributed wake, no sleeping log without contacts,
    sleeping stage lag bounded by 3 stages, peak awake step <7.5 mm/<40 deg and
    awake velocity bounds. Measured on the final v0.4 exe: 99 rebuilds / 21
    multi-log wave steps / 101 wake bursts / 1.24 % awake / 98.34 % quiescent /
    31.03 s min quiet / 3.47 mm / 8.08 deg / 0.192 m/s / 276.7 deg/s /
    718 mm path. (The stability branch alone measured 107 bursts / 1.36 % /
    98.24 % / 30.82 s / 3.64 mm / 9.14 deg on the old cabinet rack.)
  - `fire_telemetry_does_not_flash_sustained_during_shared_collapse_waves`:
    samples the render state every fixed step from -0.5 to +1.5 s around all
    22 real wave rebuilds, using per-log `bodyThermal` fire strength and the
    fire-root/flame-particle height*intensity sums. Asserts the transient is
    bounded, +1 s and the 0.5..1.5 s mean are back near the pre-wave level,
    and root/flame counts do not drop out. Measured worst: root emission peak
    1.110x / +1 s 1.075x / sustained 1.094x (range 0.455..1.094), flame
    emission 1.392x / 1.161x / 1.154x (range 0.839..1.154), body fire 1.000x,
    min root/flame count fraction 0.583/0.500. Worst wave 544 s.
  - `soft_ash_landing_absorbs_rebound_and_settles_in_real_contact`: drops a
    picked spare with zero throw velocity from the 0.30 m hold plane onto the
    exposed hearth slab; asserts a real drop (>=0.8 m/s down before contact),
    upward post-contact speed <=0.035 m/s, rise <=2 mm, contact-time angular
    speed <=720 deg/s, asleep within 1.5 s after first contact, asleep WITH a
    real 1001/1005 contact and zero rest speed. Measured: 0.2634 m fall,
    2.1205 m/s impact, 0.00117 m/s rebound, 0.306 mm rise, 301.90 deg/s peak,
    0.867 s to sleep (52 steps), rest at y=0.0366 m with a 1005 contact.
- **`tests/fire_wave_flash.py` (separate deterministic image/telemetry
  regression, Pillow+numpy):** launches the final exe `--capture --state
  burning --burn-time {351.0,351.5,351.75,351.9,352.0,352.05,352.12,352.25,
  352.5,352.75,353.0,353.5} --width 1280 --height 720 --seed 7 --lang ru`
  (hardware D3D11), then measures a fixed fire ROI (normalised 0.33..0.60 x,
  0.42..0.82 y, all HUD excluded) for mean/p99 luminance, bright-pixel
  fraction, warm R-B emission, plus log telemetry (flame particles, raw D3D
  flameCount, contact roots, `rootEmission`, meanHeat). It gates each metric's
  peak in 0..0.5 s, value at +1 s and mean over 0.5..1.5 s relative to the
  run's own four pre-wave frames. **Final v0.4 run on the merged exe: 12/12
  frames hardware, 28/29 gates PASS, tool exits 1** (`reports/stage14-final/fire-wave/`).
  All real-pixel gates pass: mean ROI luma peak/pre 1.064, +1 s 0.833,
  sustained 0.880 (no surge), min 0.802 (>=0.70, no dropout); warm emission
  0.999/0.906/0.946, min 0.804; p99 luma 1.015/0.914/0.928. Telemetry flame
  particles 1.070/1.027/1.021, min 0.984; root count 1.000/0.818/0.818, min
  0.636; meanHeat peak 1.008. **The one failed gate is
  `telemetry_rootEmission_no_dropout` (min/pre 0.429, gate >=0.60)**:
  rootEmission peak 1.000, +1 s 0.449, sustained 0.447. Root count drops
  22 -> 14 -> 17 -> 20 -> 18 around the 352 s wave. The native all-wave gate
  (sustained low >=0.30) passes on all 22 waves. This is a real post-wave
  dimming finding on the merged trajectory, not a brightness surge; the
  stricter optional tool is neither weakened nor silently accepted. (The
  stability branch's own exe passed this tool with mean ROI luma 0.961/0.805/0.876;
  that is retained in `reports/stage13-stability/fire-wave/` as branch evidence.)
  Raw frames, logs, JSON and a labelled ROI selection sheet live under
  `reports/stage14-final/fire-wave/`.
- **burn-geometry geometry/physics checks:**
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
- Some earlier checks were adapted when burn-geometry changed real physical rest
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

Defaults: `--windowed 1440x810` (the GUI itself defaults to borderless
fullscreen), seed 7, `FIRELIGHT_BURN_SCALE=24`, output in ignored
`reports/live/hw-scale24/` and logs in `reports/logs/live/hw-scale24/`.
Options include `--exe`, `--cwd` (use an isolated copy in an empty folder for
portability checks), `--width`, `--height`, `--seed`, `--burn-scale`, `--uncapped`,
`--strip-env`, `--env KEY=VALUE`, and `--slow-software`. See `--help`.

What the reference 46-check run covers:

1. Attach and inspect the initial window: 15 logs, all asleep/in-world; rack and
   hearth pose layout.
2. Point at three DIFFERENT rack spares (top-middle, top-left, top-right) and
   left-click: the runtime logs a `hover: spare id=..` and the picked id equals
   the hovered id; the held log follows the mouse on the hold plane and is out
   of Jolt; deterministic ±10° yaw jitter.
3. Arrow keys (yaw about world Y, pitch about camera-right) reach the renderer
   and match the title/session state; click, Space, and Enter throws use real
   release velocities/tumble; thrown logs settle asleep in the hearth.
4. Three spares placed → ignite → accelerated burn advances in real time.
5. Mass-sized timing on the real fire: the initial projected deadline is
   791.83 s; at 540 s the kindling (365 s) and lighter ash (530 s) are already
   ash while four originals still burn; reaching into the hero-framed rack
   sliver focuses the rack and picks a spare by hover raycast; the refuelling
   piece contributes its own `bornAt + duration` deadline; at 840 s the original
   six are ash and the fresh log is the ONLY live member; the extended batch
   burns out at that own deadline.
6. From `BurnedOut`, another hero-sliver spare is picked by pointing, thrown
   onto the warm embers and rekindles; burn clock continues (not reset); the
   new log heats/burns for its own horizon while old ash stays terminal; the
   second burnout leaves eight terminal ashes.
7. **R after burnout** reloads the rack: the title keeps `phase=BurnedOut`, the
   paused clock and `ash=3`; the log line reports recycled=5, rackSpares=12;
   the five spent rack-origin logs (10, 11, 12, plus the two picked later) are
   fresh spares at the rack, the hearth-origin ashes 13–15 keep their place.
   Three more point-picked fresh logs open `ReadyToIgnite` again, Space re-ignites
   without resetting the world clock, the new fire heats the fresh logs while
   old ash stays dead; **R while this fire burns** keeps `burning=3`, clocks
   running and `keptBurning=3 unchanged=1`.

The reference hardware run passed **46/46 checks, exit 0** in about 107 s. The
burn acceleration is 24×; this is an accelerated functional E2E, **not** a
normal-speed gameplay benchmark. For real performance claims, measure with
burn scale 1.0 and report methodology (see AGENTS.md).

Outputs include `live-00-initial.png` through the final third-fire frame,
mid-flight and burning/refuel/rekindle/R-refill/cold-restart frames,
`live-e2e.json` with every check, the driver log, and exe diagnostics. The
public repo does not commit these generated
frames; attach the selected real frames/GIF needed for a PR as required by
CONTRIBUTING.md (GitHub PR attachments are fine; avoid bloating Git history).

### Forced-WARP smoke

```powershell
py -3.12 tests\warp_live_smoke.py
```

This sets `FIRELIGHT_FORCE_WARP=1`, uses `--windowed 800x450` and the
slow-software wait/tolerance profile, and stops after the first burnout and
reset. It deliberately does not run the full 46-check refuel/rekindle suite
because software rendering is too slow for those wall-clock windows. Expect it
to take minutes. It was **not rerun** for v0.4; earlier
versions passed their reduced WARP smoke. Do not infer general hardware speed
or 60 fps from it. For WARP deterministic captures, pass `--software-render`
(or the environment switch) and expect long render times.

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

The v0.1 reference hardware build produced PNG SHA-256
`3b708f2aae546b932105abce82b680a90f47e38f6c2e591b84f9dec7d0428fea` for this
exact command (2,345,699 bytes). **v0.2, v0.3 and v0.4 legitimately produce
different PNGs** because each log follows its own mass-sized burn progress,
and v0.3/v0.4 change shaders and physics (thicker coals and calmer facade;
the arched niche, shared collapse waves, soft ash and the fire budget), so the
deterministic pile evolution changes too; capture fresh hashes from your
build. The v0.4 1600×900 seed-7 `--lang ru` `burning` `--burn-time 60` pin is
`a0973db0d4fb127f4b09beea8b2795fa97e2b3a1e8b84fc554d0b4d48b15aa65`
(pinned in `tests/shell_contract.py`). The table below is the historical
v0.1 reference set only:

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
| `burned` | Runs ready + ignite, steps until `BurnedOut` when the last initial log is consumed (about 792 s clock for the scripted seed-7 batch), and if `--burn-time` exceeds the stopped burn clock, keeps cooling embers for the extra `T - burnClock` seconds. |
| `refuel` | Ignites, advances to `--refuel-at` (default 540 s), performs a scripted spare throw as a new burning log, then advances to `--burn-time` (default 620 s); must still be `Burning`. |
| `rekindle` | Burns the initial batch fully out, script-throws a fresh spare onto the warm embers, and advances to `--burn-time` (default 30 s after it rekindles); must be `Burning`; clock continues; the fresh log's mass-sized horizon applies. |
| `refuelmulti` | Burns while adding five spares at 120/220/320/420/520 s at spread aim points; stops at `--burn-time` (default 620 s); must be `Burning`. |

`--flight-steps` accepts 0–600. `--aim-*` applies to `held`/`flight` (the
scripted later refuels have their own fixed poses in `final_game.cpp`). `--burn-time`
accepts 0–1800 s; `--refuel-at` accepts 1–1799 s. Invalid values/argument errors
exit with code 2; a capture that cannot reach its requested phase returns
non-zero and logs why. Always check exit code and log tail, not just for a PNG
file existing.

Example for a longer aging capture: `--state burned --burn-time 980` renders
after ~188 s of post-burnout ember cooling relative to the ~792 s scripted
finish. A `burning` capture requested past the batch's last mass-sized deadline
will not satisfy the "still Burning" condition.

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
diagnose: PASS assets=54 files 94635140 bytes mode=embedded ... cacheState=... physics-backend=JoltPhysics-CPU render-policy=hardware-first-then-D3D11-WARP warp_forced=0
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
is produced, and (d) cache files are verified under the cache root. Historical
v0.1 verified 54 files/94,614,439 bytes; v0.2 after comment-only shader cleanup
verified 94,635,140; v0.3 verified 54 files / 94,644,724 payload bytes; **v0.4
verified 54 files / 94,661,426 payload bytes**, pack SHA-256
`fd732b75b00db0a0f5b8532ecb1120bf29998015a6d932736b09fc7992ea2600`, with
`cacheState=fresh` then reuse in an independent cache. The final v0.4
`--diagnose` showed PASS, exit 0, `files=54 payloadBytes=94661426` and the
same pack SHA. `--software-render` gives a
reproducible compatibility run; it changes presentation only.

**Physics is CPU-only.** No GPU-compute runtime or driver is required, used, or
checked, and there is no GPU physics backend: diagnostics report the static
`JoltPhysics-CPU` physics policy and the hardware-first/WARP render policy.
WARP is a slow fallback and is not suitable for normal play; see
[GPU requirements for good performance](../README.md#gpu-requirements-for-good-performance).

### Shell contract (`tests/shell_contract.py`)

```powershell
<python-with-Pillow> tests\shell_contract.py --exe bin\Firelight.exe --out reports\shell-contract
```

The contract needs Pillow (for PrintWindow captures/mean RGB); the bundled
DSH runtime Python has it. The default and capture scenarios pass `--lang ru`
so the Russian splash/HUD references are host-independent; one check verifies
`default_language_selected_ru_logged` (46 checks total). It launches the real exe and observes its windows externally
(`tools/shell_probe.py`): the splash is the first visible Firelight window, is
topmost on the primary monitor during startup, paints non-zero pixels, reports
real progress milestones and closes before the game window appears. The
default game window is `WS_POPUP` on `rcMonitor` with no caption/thickframe and
not topmost; the same run records `foreground_at_ready`, requires
`GetForegroundWindow() == game hwnd` with the title `Firelight v0.4 | …` (the
active shell observer and live driver expect the v0.4 prefix; the window class is `FirelightV04Game`), and
checks the `focus: … foreground=1` + `display: shown … foreground=1` log lines.
(When the suite itself is launched unattended by a background agent whose GUI
holds the foreground, the OS may refuse the grant; the check then requires the
complete `focus: after-show / posted-startup / first-frame` attempt log and
reports the externally held foreground honestly.) With `--windowed 1440x810`, F11 and Alt+Enter each toggle to the
popup and back to the saved 1440×810 client four times in total. `--no-splash`
and headless modes never create a splash. `FIRELIGHT_ASSET_DIR` pointing at an
incomplete tree shows the error dialog with the splash still present and keeps
exit code 7. Offscreen `--capture` is exercised with the splash disabled. Pass
`--exe`/`--out` explicitly; the test creates its own isolated probe processes
and closes them.

## 6b. Localisation E2E (`tests/i18n_e2e.py`)

```powershell
<python-with-Pillow> tests\i18n_e2e.py --exe bin\Firelight.exe --out reports\i18n
<python-with-Pillow> tests\i18n_e2e.py --exe bin\Firelight.exe --out reports\i18n --only lang --only captures --only splash --only hover
```

The suite needs Pillow. It drives only the real exe and real windows and never
changes Windows language settings. Sections: `lang` (19 checks) reads
`--diagnose --log` for `--lang ru|en|auto`, `FIRELIGHT_LANG`, precedence,
invalid env warning and invalid CLI exit 2; `captures` renders paired RU/EN
offscreen states (ready, burning 60 s, burned warm, burned cold at 1800 s,
held) and requires `--lang auto` and env override to reproduce explicit-language
PNGs byte-for-byte; `splash` launches real cold-cache windows in RU and EN and
checks every status/detail is localised (English progress has no Cyrillic) with
PrintWindow first-frame/milestone previews; `hover` launches real windowed RU/EN
instances, posts `WM_MOUSEMOVE` at the top-middle spare, verifies `hover=11` and
saves F12 frames showing `TAKE LOG #11` / `ВЗЯТЬ ПОЛЕНО #11`. The branch report
The branch report `reports/stage11-i18n/README.md` documents the original
localisation runs; the integration run on the final exe is under
`reports/stage10-final/i18n-final/`.

Language selection: `--lang` beats `FIRELIGHT_LANG`, which beats Windows when
`--lang` is absent/auto. Windows selects `ru` when `GetUserDefaultUILanguage()`
primary language is Russian or any `GetUserPreferredUILanguages` tag has
primary subtag `ru`; all other languages select English. Developer logs,
`--help` and CLI errors stay English; the live window title stays ASCII.

## 6c. Adaptive high-resolution rendering and coal/cinder captures

`--render-scale fixed:F` (F 0.25..1.0) renders the 3D passes at F and runs the
new native-output scaled composite even on a deterministic `--capture`;
`--render-sharpen 0..1` sets its scene unsharp strength (default 0.30; 0 is
bare hardware bilinear). `--render-scale dynamic[:MIN[:MAX]]` forces the
GPU-work controller for live testing (ignored/logged for captures);
`--render-scale native` is the same as `fixed:1.0`. With no flag, a live
surface below 2560×1440 stays native and only at/above it does the adaptive
controller run. Captures and F12 are native by default. A plain capture cannot
prove the live policy; use profile logs (`FIRELIGHT_PROFILE=1`) or the real
fullscreen driver:

```powershell
py -3.12 tests\perf_drive.py --exe bin\Firelight.exe --fullscreen --screen-captures --outdir ..\..\reports\stage12-final\adaptive-4k --logdir ..\..\reports\stage12-final\adaptive-4k\logs
```

That driver needs a real 3840×2160 primary display and visible desktop,
launches Firelight's default borderless fullscreen, drives real Win32 input
through gathering → burning → burnout, and records the executable's
`profile-live` FPS/GPU lines, render-scale changes and nvidia-smi samples.
The v0.3 merged run is recorded in `reports/stage12-final/adaptive-4k/` and
summarised in its report; the adaptive path is unchanged in v0.4 and was not
re-profiled for v0.4. `tools/perf_scale_summary.py` parses per-phase
windows, `tools/upscale_metrics.py` computes scaled-vs-native PSNR/MAE/SSIM
and gradient/Laplacian ratios, and `tools/inspect_crop.py` builds 1:1 detail
crops. Treat the merged fullscreen run as one RTX 3060 / 60 Hz host profile,
not a cross-GPU guarantee. The branch reports
`reports/stage12-4k/STAGE12-4K-REPORT.md` and
`reports/stage12-coals/README.md` hold the original measured designs and
quality tradeoffs; the merged files combine both source changes.

For the v0.4 niche/stability look, deterministic 1600×900 captures with
`--seed 7 --lang ru` and no burn acceleration are the quickest regression set:

`--state empty` and `--state ready` (no burn time), `--state burning --burn-time
300|480|600`, `--state refuel --burn-time 620`, `--state rekindle --burn-time
630`, `--state burned --burn-time 950`; add `--width 1600 --height 900 --seed 7
--lang ru --capture <png> --log <log>` for each offscreen frame. The full
commands, hashes and pixel checks are in `reports/stage14-final/MEDIA.md` and
`reports/stage14-final/REPORT.md`. The niche geometry/probe commands are in
`reports/stage14-niche/REPORT.md` (`RackNicheProbe`, `RackRayProbe`); the final
merge adds `tests/hearth_probe.cpp` (diagnostic only) to reproduce the three
scripted throws and the six-member ignition check.

This is author/integration self-check evidence, not independent Visual QA.
All cited frames must be opened and judged on their actual pixels; pixel
clipping is checked in the report. WARP, other seeds/resolutions and a normal
speed multi-minute 4K run are not covered by this quick set.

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
  inspect full-resolution captures for detail claims. Note that the HUD follows
  the selected English/Russian language in v0.3 and accelerated-test timers are
  not real wall time.
- **Media provenance (v0.4 release):** `media/hero.gif` is encoded from 12
  real consecutive fixed-step v0.4 `--capture burning` frames from the final
  exe (1600×900 seed7 `--lang ru`, hardware, no burn acceleration), cropped to
  the firebox and resized to 960×540 via
  `reports/stage14-final/tools/hero_encode.py`; `media/screenshots/` are
  byte-for-byte copies of the eight final-exe release captures (empty niche,
  ready, burning 300/480/600, refuel 620, rekindle 630, burned 950). Exact
  commands, hashes, steps and metrics are in `reports/stage14-final/MEDIA.md`.
  The previous v0.1–v0.3 hero/screenshots are historical evidence, not the
  bundled media.
  Keep raw source frames, command, exe/pack hash and state with any PR GIF.
  Never substitute a mockup or AI image.

## 8. Optional GitHub Actions workflow

`.github/workflows/build.yml` runs on `windows-latest` for pushes and pull
requests: checkout, Python 3.12 setup, clean `build.ps1 -Clean`, native selftest
with saved JSON, and an isolated embedded `--diagnose` + small offscreen capture
smoke. It intentionally avoids claiming hardware GPU or WARP interactive E2E on
hosted runners. The workflow mirrors commands verified locally, but its first
run on GitHub-hosted infrastructure is still subject to runner image/toolchain
availability; do not claim a remote CI pass that you have not observed. Check
the Actions log for the real result.
