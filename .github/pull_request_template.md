# Summary

<!-- What problem does this change solve? Link the issue: Closes #... -->

## Real-app GIF (required)

<!-- Paste/attach a short GIF made from real --capture or live F12 frames of THIS build. -->
<!-- No AI images, mockups, stock footage, or frames from another build. -->

![Real Firelight capture showing the change](URL_TO_REAL_GIF)

- **Source frames / how recorded:** <!-- commands, state, seed, width×height, backend -->
- **Build / pack hash / commit:** <!-- exe SHA-256 or pack SHA-256; commit -->
- **Accelerated burn clock?** <!-- FIRELIGHT_BURN_SCALE=... or "no, 1.0"; not normal-speed benchmark if accelerated -->

## Before / after and measurements

<!-- Brief visual before/after, plus at least one number relevant to the change. -->

| Metric | Before | After | How measured |
|---|---:|---:|---|
| e.g. frame time / p95 | | | |
| e.g. envelope error (mm) | | | |
| e.g. contact gap / FPS | | | |

**Environment:** Windows version · CPU/GPU · driver · hardware D3D11 or WARP · resolution · seed · test commands.

## Why this is better, and what remains

<!-- Explain the mechanism, not just the screenshots. Note any tradeoff or remaining limitation. -->
<!-- For pure docs/non-visual changes: explain why no visual difference applies and attach log/test evidence. -->

## Checks run

- [ ] `powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Clean`
- [ ] `.\bin\FirelightSessionTests.exe --out qa-output\session-selftest.json` — result: <!-- pass/fail -->
- [ ] Hardware `py -3.12 tests\live_e2e.py` — result: <!-- pass/fail or N/A reason -->
- [ ] Forced-WARP smoke `py -3.12 tests\warp_live_smoke.py` — result: <!-- pass/fail or N/A reason -->
- [ ] Deterministic captures before/after opened and visually reviewed
- [ ] Regression case added/updated for a bug fix (or N/A explained)

## Review checklist

- [ ] Change is small and scoped; no unrelated refactors, generated binaries, QA dumps, secrets, or private paths.
- [ ] Physics and rendered geometry/contacts remain in sync; no hidden visual-only offset. Bounds/contact tests updated where geometry changed.
- [ ] Tests weren't weakened just to pass; any threshold change is explained with measurements.
  - [ ] Hardware/WARP/CPU claims are accurate; WARP is not presented as playable; physics is CPU-only with no GPU-compute runtime.
- [ ] GIF is from the actual proposed build, and the before/after notes are specific.
- [ ] Both READMEs/docs/CHANGELOG updated when needed; pinned runtime hashes updated deliberately.
- [ ] New/changed assets are redistributable; third-party notices updated.
- [ ] Independent visual/reviewer sign-off where visual realism is claimed.
