# Contributing to Firelight

Thanks for wanting to make Firelight more convincing. **Pull/merge requests that improve realism with clear evidence are welcome** — especially contact-grounded flames, char/ember materials, coal morphology, wood fracture, lighting, camera feel, and measured performance.

## The one non-negotiable: a real GIF

**Every pull/merge request must include a short GIF made from real frames of the app being changed.** Put it directly in the PR description. Include a brief before/after comparison and at least one metric meaningful to the change.

- Use only real `--capture` output or F12/live frames from the proposed build. No AI art, stock images, diagrams, mockups, or footage from a different build.
- Keep it short (roughly 4–12 seconds) and readable at GitHub's embed width. `tools/make_gif.py` resizes and encodes real frames; it never invents frames:
  ```powershell
  py -3.12 tools\make_gif.py qa-output\my-change.gif qa-output\frame-a.png qa-output\frame-b.png qa-output\frame-c.png --width 960 --fps 1 --last-duration-ms 1800
  ```
- Useful metrics: frame millisecond/percentile before vs after, resolution/backend/step counts, collider-vs-render envelope error in mm, contact gap, hull volume fraction, image difference restricted to the changed region, memory, or binary/pack size.
- If a change is purely internal with no visible difference (a refactor, docs fix, crash-only edge case), say so explicitly and attach the test/log evidence. Do not fake a visual difference.
- A bug fix should add or extend a regression check that fails before and passes after. Do not make a test less strict just to get green; a physical threshold change needs an explanation grounded in geometry or measured behavior.

The full review rules, including the physics/visual invariant and evidence standards, are in [AGENTS.md](AGENTS.md). The PR template repeats the required evidence.

## Good first contributions

- Replace the shrink-to-lump approximation with a physically grounded, still-deterministic fragmentation or mass-loss model — while keeping collider and rendered geometry in sync.
- Improve flames' attachment to real Jolt contact manifolds, smoke/ember motion, ash morphology, charring detail, or the firebox lighting.
- Add regression tests, performance measurements, or documentation that make claims easier to verify.
- Help localize the HUD (v0.1 ships Russian UI text) or improve accessibility without changing simulation truth.

Please open an issue before a large rewrite so the scope and invariants can be agreed first.

## Development workflow

1. Fork and branch from `main`; keep each PR small and about one thing.
2. Install Windows 10/11 x64, Visual Studio Build Tools 2022 with the x64 C++ toolchain and Windows SDK, plus Python 3.12 (standard library is enough for building). `Pillow` is optional for `tools/make_gif.py`.
3. Build from the repository root:
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -Clean
   ```
4. Run the native suite and collect its JSON:
   ```powershell
   .\bin\FirelightSessionTests.exe --out qa-output\session-selftest.json
   ```
5. For live/rendering changes, run relevant deterministic captures and, on real Windows hardware, the interactive test:
   ```powershell
   py -3.12 tests\live_e2e.py
   ```
   WARP/portability changes: `py -3.12 tests\warp_live_smoke.py` (slow).
6. Record the real GIF, gather before/after measurements, and update the PR checklist.

See [docs/TESTING.md](docs/TESTING.md) for states, flags, determinism notes, generated outputs, and honest limits of each test.

## Code and document conventions

- **Language/toolchain:** C++20, MSVC v143, `/MT` static CRT, `/O2`, `/fp:precise`; keep the single-exe portable design and no new runtime DLL requirements.
- **Rendering:** Direct3D 11 / HLSL Shader Model 5.0. Hardware Direct3D 11 Feature Level 11.0 is the target and is strongly recommended for playable performance. Keep runtime-compiled shader paths portable to WARP unless a change is explicitly scoped and tested otherwise; WARP is a slow compatibility fallback, not a playable target. Do not invent untested minimum GPU/FPS guarantees or integrated-GPU performance claims.
  - **Physics:** Jolt Physics v5.3.0 on CPU, always. Do not use wall-clock time or non-deterministic randomness in the fixed-step simulation. **No GPU-compute runtime is used, required, or checked:** do not add GPU-compute probing/detection, a GPU-compute runtime/driver dependency, a flag/field/test for one, or any claim that it is used or required.
- **Style:** match the file's existing brace/indent/naming conventions; prefer small named helpers and invariant comments over broad reformatting. Keep source/README changes in UTF-8. The HUD's Russian strings are user-facing; don't alter behavior silently while doing localization.
- **Source of truth:** visual state must derive from the same dimensions, transforms, and contacts the physics uses. Add bounds or contact checks for geometry changes. Never hide a physical mismatch with a post-hoc visual offset.
- **Assets and licenses:** only add assets you are allowed to redistribute. Record source URL, author, license, and checksums; update [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and `NOTICE` if needed. Original contributions are licensed under the repository's source-available MITNC-1.0 (MIT + NO CLAUDE License, SPDX `LicenseRef-MITNC-1.0`; see `LICENSE`); third-party assets need compatible licenses and attribution. No unlicensed game rips, stock renders, or AI-generated reference imagery.
- **No secrets or private data:** never commit tokens, passwords, SSH keys, `.env` files, private paths/usernames from your machine, or unsanitized personal reports. Check `git diff --cached` and paths before committing.
- **Binaries stay out of Git:** no `bin/`, `obj/`, `qa-output/`, generated reports, or `Firelight.exe` commits. Release executables belong on GitHub Releases with a checksum.
- **Docs:** English is the default README; keep `README.md` and `README.ru.md` in sync when behavior or setup changes. Record user-visible changes in [CHANGELOG.md](CHANGELOG.md). If you change build commands or outputs, update both READMEs, `docs/TESTING.md`, and `build.ps1` comments/CI together.
- **Pinned hashes:** `scripts/pack_assets.py` and `artifacts/runtime-bundle.json` intentionally fail on any unreviewed runtime shader or asset drift. Update pins only for deliberate changes and mention the new pack hash in the PR.

## Evidence and honesty

- Report exactly what was run: OS, GPU/backend, exe hash, resolution, seed, capture state, and commands. Label hardware results separately from WARP results and from native CPU-only tests.
- Do not turn a window title, log message, or TODO into a PASS claim. PASS requires the assertion to read the actual session/physics state or inspect the real output artifact. Screenshots must be opened and reviewed for visual claims.
- Author self-review is fine, but final visual acceptance should come from a reviewer/Visual QA who inspected the frames — not from the author's summary alone.
- Keep prototype limitations visible in docs (`shrink-to-lump`, heuristic burn curve, Russian HUD, WARP speed, unsigned build). Don't rename an approximation as "exact simulation" or "photorealistic".

## Licensing of contributions

By submitting a contribution you confirm you authored it or have the right to submit it, and you license original code, documentation, and generated assets under the repository's `LICENSE` (MITNC-1.0, SPDX `LicenseRef-MITNC-1.0`, source-available — not OSI-approved). Any third-party assets remain under their stated compatible license with attribution. By contributing you agree to the license's terms, including its excluded-party limitation (Section 2). No separate CLA is required.

By participating you agree to keep discussion technical, specific, and respectful. Be generous with evidence and conservative with claims. Thank you for helping Firelight feel more real.
