#!/usr/bin/env python3
"""stage7-final QA harness (stdlib only; run with py -3.12 or the bundled Python).

What it does
  * copies ONLY bin/Firelight.exe into a clean isolated directory and runs it with an
    arbitrary/empty cwd (never the exe dir);
  * checks --diagnose: embedded pack metadata, CPU-only physics and render policy, cache fresh -> reuse,
    stripped environment (FIRELIGHT_CACHE_ROOT only), FIRELIGHT_ASSET_DIR override,
    corrupt cache self-repair, concurrent first-run extraction, and two fatal error paths
    (missing override tree; no writable cache location);
  * renders the 1600x900 hardware-GPU reference matrix from the isolated exe and checks
    exact PNG SHA-256 against the accepted stage7-final frames (the Stage VII gameplay
    timeline hashes equal the accepted reports/stage7-gameplay captures);
  * renders forced-WARP, simulated-automatic-no-GPU and --software-render frames;
  * asserts that nothing besides Firelight.exe was created next to the exe.

Live interactive E2E is run separately with tests/live_e2e.py (see the report).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
REPORT = WORKSPACE / "reports" / "stage7-final"
QA = ROOT / "qa"

# Accepted stage7-final 1600x900 reference captures (hardware GPU).
# Timeline states (burning 000/060/180/360/540, burned 600, refuel 620, rekindle 630)
# are byte-identical to the accepted reports/stage7-gameplay/captures frames.
EXPECTED_HW = {
    "hw-ready-1600x900": "4ac72dbb609bc54a9d2fa7f24a20eb4743360a3a703f6d18d7a3a1a73605892d",
    "hw-bt2.5-1600x900": "cb63d9cea9ccfe83267d2c230d5e434fa794fbf0c51f9d677408e51886f92cf6",
    "hw-bt5.0-1600x900": "a949c35b70fd0e64788f8238898cc04336e0afbd932668fb21a35d964d7e3a5c",
    "hw-bt7.0-1600x900": "1074f33cef2ef1b2d986529e342dbf8b4bf9e865a16cbfb81b3250cf507f05e8",
    "hw-burning000-1600x900": "a4e1d377dd3b2fae75b243983aeabc9b29d59d483c0ce65fede5f8830f89402c",
    "hw-burning060-1600x900": "95d61dcf71df7a07dc4f0bae22ce44f8895a80bf45768ce1c52d6e2e24e27d35",
    "hw-burning180-1600x900": "8b5f68a849139bd0497ef28565e7540fdbd74c14fa5c85a482c7db877b436bef",
    "hw-burning360-1600x900": "e7c4a4891d4d5b90c97dbf65137aefd0eb15674ad0b92da4ee668b6b54265754",
    "hw-burning540-1600x900": "ab59011538cd16b2681d1d917e5b18c848cc62afde27f6113ef98c6d2f0b4aa3",
    "hw-burned600-1600x900": "ee0855ba79960809dc01bb073f463d909caa2aae6d45985110f622b97c7264c9",
    "hw-burned-default-1600x900": "ee0855ba79960809dc01bb073f463d909caa2aae6d45985110f622b97c7264c9",
    "hw-refuel620-1600x900": "6467fa090f783a39d381597a100e0938006283b56d9f1ec078e491af7019d7da",
    "hw-rekindle630-1600x900": "7828ed340e610047b25f0eddd59ce127eceb8fc234226197cde3c555f1ab62df",
}
WARP_NOTICE_AUTO = "No GPU detected — WARP software rendering active"
WARP_NOTICE_FORCED = "WARP software rendering active (forced; hardware GPU bypassed)"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def read_text(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except FileNotFoundError:
        return ""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(ROOT / "bin" / "Firelight.exe"))
    ap.add_argument("--no-captures", action="store_true", help="skip the 1600x900 renders (diagnostics/cache/error tests only)")
    args = ap.parse_args()
    exe_src = Path(args.exe).resolve()
    if not exe_src.is_file():
        raise SystemExit(f"exe not found: {exe_src}")

    manifest = json.loads((ROOT / "artifacts" / "pack-manifest.json").read_text(encoding="utf-8"))
    pack_sha = manifest["pack_sha256"]
    cache_key = manifest["cache_key_first32"]
    expected_files = {e["rel"]: e["sha256"] for e in manifest["entries"]}

    (REPORT / "artifacts").mkdir(parents=True, exist_ok=True)
    (REPORT / "logs" / "captures").mkdir(parents=True, exist_ok=True)
    (REPORT / "captures").mkdir(parents=True, exist_ok=True)
    qa_isolated = QA / "isolated"          # ONLY Firelight.exe lives here
    qa_cwd = QA / "cwd-empty"              # arbitrary, empty start directory
    for d in (qa_isolated, qa_cwd):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True)
    exe = qa_isolated / "Firelight.exe"
    shutil.copyfile(exe_src, exe)
    exe_sha = sha256_file(exe)
    exe_bytes = exe.stat().st_size

    checks: list[dict] = []
    data: dict = {"exe_source": str(exe_src), "isolated_exe": str(exe), "exe_sha256": exe_sha, "exe_bytes": exe_bytes,
                  "pack_sha256": pack_sha, "cache_key": cache_key, "started": time.strftime("%Y-%m-%dT%H:%M:%S%z"), "runs": {}}

    def check(name: str, cond: bool, detail: str = "") -> bool:
        checks.append({"name": name, "pass": bool(cond), "detail": detail})
        print(f"[{'PASS' if cond else 'FAIL'}] {name} {detail}", flush=True)
        return bool(cond)

    def isolated_ok() -> bool:
        items = sorted(p.name for p in qa_isolated.iterdir())
        return items == ["Firelight.exe"]

    def run_case(name: str, extra_args: list[str], env_mode: str = "inherit", env_extra: dict | None = None,
                 cwd: Path | None = None, timeout: int = 900, log_path: Path | None = None) -> dict:
        """env_mode: inherit | strip | stripped_cache (inherit + explicit cache root)."""
        log_path = log_path or (REPORT / "logs" / f"{name}.log")
        if log_path.exists():
            log_path.unlink()
        base = os.environ.copy() if env_mode == "inherit" else {k: os.environ[k] for k in ("SystemRoot", "WINDIR", "SystemDrive") if k in os.environ}
        for k, v in (env_extra or {}).items():
            base[str(k)] = str(v)
        cmd = [str(exe), "--log", str(log_path)] + extra_args
        t0 = time.time()
        try:
            cp = subprocess.run(cmd, cwd=str(cwd or qa_cwd), env=base, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
            rc = cp.returncode
            out = cp.stdout.decode("utf-8", errors="replace")
        except subprocess.TimeoutExpired:
            rc = "TIMEOUT"
            out = ""
        rec = {"case": name, "argv": extra_args, "env_mode": env_mode, "env_extra": env_extra or {}, "cwd": str(cwd or qa_cwd),
               "exit": rc, "seconds": round(time.time() - t0, 2), "log": str(log_path), "stdout_bytes": len(out)}
        if log_path.exists():
            rec["log_text"] = read_text(log_path)
        data["runs"][name] = rec
        return rec

    # ---------------- diagnostics / cache / error paths ----------------
    cache_root = QA / "cache-root"
    if cache_root.exists():
        shutil.rmtree(cache_root)
    cache_root.mkdir(parents=True)
    r1 = run_case("diag-default-env", ["--diagnose"])
    check("diagnose_default_exit0", r1["exit"] == 0, f"exit={r1['exit']} {r1['seconds']}s")
    t1 = r1.get("log_text", "")
    check("diagnose_pack_metadata", f"packSha256={pack_sha}" in t1 and "files=54" in t1 and f"payloadBytes={manifest['payload_bytes']}" in t1,
          "54 files / payload bytes / pack sha match the generated manifest")
    check("diagnose_physics_cpu_only", "backend: physics=JoltPhysics-CPU active_physics=JoltPhysics-CPU render-policy=hardware-first-then-D3D11-WARP" in t1 and "physics-backend=JoltPhysics-CPU render-policy=hardware-first-then-D3D11-WARP" in t1,
          "Jolt physics on CPU; hardware-first-then-WARP render policy")
    m = re.search(r"^assets: mode=embedded .*cacheState=(\w+)", t1, re.M)
    default_cache_state = m.group(1) if m else "?"
    m2 = re.search(r"^assets: root=(.+?) cacheBase=", t1, re.M)
    default_cache_dir = m2.group(1) if m2 else ""
    data["default_env_cache"] = {"state": default_cache_state, "dir": default_cache_dir}
    print(f"   default-env cache: state={default_cache_state} dir={default_cache_dir}")
    local_primary = os.environ.get("LOCALAPPDATA", "").rstrip("\\/")
    if local_primary and default_cache_dir.lower().startswith((local_primary + "\\Firelight\\cache\\").lower()):
        check("diagnose_default_env_uses_localappdata_cache", default_cache_dir.lower().endswith("\\" + cache_key), default_cache_dir)
    else:
        temp_base = os.environ.get("TEMP", "").rstrip("\\/")
        is_temp = bool(temp_base) and default_cache_dir.lower().startswith((temp_base + "\\Firelight\\cache\\").lower()) and default_cache_dir.lower().endswith("\\" + cache_key)
        check("diagnose_default_env_temp_fallback", is_temp,
              f"primary LocalAppData not writable in this QA session -> verified temp fallback {default_cache_dir}")

    # Fresh -> reuse with an explicit writable cache root.
    r_fresh = run_case("diag-cache-fresh", ["--diagnose"], env_extra={"FIRELIGHT_CACHE_ROOT": str(cache_root)})
    r_reuse = run_case("diag-cache-reuse", ["--diagnose"], env_extra={"FIRELIGHT_CACHE_ROOT": str(cache_root)})
    tf, tr = r_fresh.get("log_text", ""), r_reuse.get("log_text", "")
    root_fresh = str(cache_root / "Firelight" / "cache" / cache_key)
    check("cache_first_run_extracts_fresh", r_fresh["exit"] == 0 and "cacheState=fresh" in tf and "extracted=1" in tf, f"elapsedMs={re.search(r'elapsedMs=([0-9.]+)', tf).group(1) if re.search(r'elapsedMs=([0-9.]+)', tf) else '?'}")
    check("cache_second_run_reuses_verified_copy", r_reuse["exit"] == 0 and "cacheState=reuse" in tr and "cacheReused=1" in tr and root_fresh in tr, f"elapsedMs={re.search(r'elapsedMs=([0-9.]+)', tr).group(1) if re.search(r'elapsedMs=([0-9.]+)', tr) else '?'}")
    extracted_dir = Path(root_fresh)
    actual = {}
    if extracted_dir.is_dir():
        for p in extracted_dir.rglob("*"):
            if p.is_file() and p.name != ".complete":
                actual[p.relative_to(extracted_dir).as_posix()] = sha256_file(p)
    missing = sorted(set(expected_files) - set(actual))
    extra = sorted(set(actual) - set(expected_files))
    bad = sorted(k for k in expected_files if k in actual and actual[k] != expected_files[k])
    check("cache_has_exactly_54_verified_files", not missing and not extra and not bad and len(actual) == 54, f"actual={len(actual)} missing={len(missing)} extra={len(extra)} mismatched={len(bad)}")
    check("cache_complete_marker_present", (extracted_dir / ".complete").is_file() and read_text(extracted_dir / ".complete").strip() == pack_sha, ".complete contains the full pack SHA-256")

    # Corrupt a cached shader (same size, flipped byte) -> must be detected and re-extracted.
    victim = extracted_dir / "src" / "hud_overlay.hlsl"
    b = bytearray(victim.read_bytes())
    b[len(b) // 2] ^= 0x01
    victim.write_bytes(bytes(b))
    r_repair = run_case("diag-cache-corrupt-repair", ["--diagnose"], env_extra={"FIRELIGHT_CACHE_ROOT": str(cache_root)})
    r_after = run_case("diag-cache-after-repair", ["--diagnose"], env_extra={"FIRELIGHT_CACHE_ROOT": str(cache_root)})
    check("corrupt_cache_detected_and_repaired", r_repair["exit"] == 0 and "cacheState=fresh" in r_repair.get("log_text", "") and sha256_file(victim) == expected_files["src/hud_overlay.hlsl"],
          "flipped bit in cached hud_overlay.hlsl -> SHA-256 mismatch -> fresh re-extract; restored hash matches")
    check("repaired_cache_reused_again", r_after["exit"] == 0 and "cacheState=reuse" in r_after.get("log_text", ""), "")
    leftovers = [p.name for p in (cache_root / "Firelight" / "cache").iterdir() if p.name != cache_key] if (cache_root / "Firelight" / "cache").is_dir() else []
    check("no_staging_or_stale_leftovers", not leftovers, f"entries={leftovers}")

    # Concurrent first-run extraction into a fresh cache root (3 processes at once).
    race_root = QA / "cache-race"
    if race_root.exists():
        shutil.rmtree(race_root)
    race_root.mkdir(parents=True)
    env_race = os.environ.copy()
    env_race["FIRELIGHT_CACHE_ROOT"] = str(race_root)
    procs = []
    for i in range(3):
        lp = REPORT / "logs" / f"diag-cache-race-{i}.log"
        if lp.exists():
            lp.unlink()
        procs.append((i, lp, subprocess.Popen([str(exe), "--diagnose", "--log", str(lp)], cwd=str(qa_cwd), env=env_race, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)))
    race_rc = []
    for i, lp, p in procs:
        race_rc.append(p.wait(timeout=300))
    race_texts = [read_text(REPORT / "logs" / f"diag-cache-race-{i}.log") for i in range(3)]
    race_states = [re.search(r"cacheState=(\w+)", t).group(1) if re.search(r"cacheState=(\w+)", t) else "?" for t in race_texts]
    race_ok = all(rc == 0 for rc in race_rc) and all(f"cacheState={s}" in t for s, t in zip(race_states, race_texts))
    race_dir = race_root / "Firelight" / "cache" / cache_key
    race_files_ok = race_dir.is_dir() and len([p for p in race_dir.rglob("*") if p.is_file() and p.name != ".complete"]) == 54 and (race_dir / ".complete").is_file()
    race_leftovers = [p.name for p in (race_root / "Firelight" / "cache").iterdir() if p.name != cache_key] if (race_root / "Firelight" / "cache").is_dir() else []
    check("concurrent_first_run_three_processes_ok", race_ok and race_files_ok and not race_leftovers, f"rc={race_rc} states={race_states} leftovers={race_leftovers}")
    data["race_states"] = race_states

    # Env stripped to SystemRoot/WINDIR/SystemDrive + FIRELIGHT_CACHE_ROOT only.
    stripped_root = QA / "cache-stripped"
    if stripped_root.exists():
        shutil.rmtree(stripped_root)
    stripped_root.mkdir(parents=True)
    r_strip = run_case("diag-stripped-env", ["--diagnose"], env_mode="strip", env_extra={"FIRELIGHT_CACHE_ROOT": str(stripped_root)})
    ts = r_strip.get("log_text", "")
    check("stripped_env_passes_with_explicit_cache_root", r_strip["exit"] == 0 and "cacheState=fresh" in ts and str(stripped_root / "Firelight" / "cache" / cache_key) in ts and "diagnose: PASS" in ts, "env = SystemRoot/WINDIR/SystemDrive + FIRELIGHT_CACHE_ROOT only (no PATH/LOCALAPPDATA/TEMP/FIRELIGHT_*)")

    # The backend report is a static product policy, not a hardware probe.
    r_help = run_case("help-backends", ["--help"])
    th = r_help.get("log_text", "")
    check("help_documents_cpu_physics_and_warp_rendering", r_help["exit"] == 0 and "Physics: JoltPhysics 5.3.0 static CPU solver, always active." in th and "Rendering: hardware D3D11 GPU is tried first; on failure the app automatically falls back to WARP software rendering." in th,
          "help documents fixed Jolt CPU physics and the hardware-first/WARP render policy")
    r_warp_diag = run_case("diag-software-render-flag", ["--diagnose", "--software-render"], env_extra={"FIRELIGHT_CACHE_ROOT": str(cache_root)})
    tw = r_warp_diag.get("log_text", "")
    check("diagnose_software_render_keeps_cpu_physics_report", r_warp_diag["exit"] == 0 and "physics=JoltPhysics-CPU" in tw and "active_physics=JoltPhysics-CPU" in tw and "render-policy=hardware-first-then-D3D11-WARP" in tw,
          "presentation override does not change the reported physics backend")
    check("diagnose_software_render_flag_reported", r_warp_diag["exit"] == 0 and "warp_forced=1" in tw, "render-policy reported (D3D not initialized in --diagnose)")

    # Fatal: incomplete FIRELIGHT_ASSET_DIR override -> clear error, exit 7, no D3D init.
    r_badov = run_case("error-bad-override", ["--diagnose"], env_extra={"FIRELIGHT_ASSET_DIR": str(QA / "no-such-asset-tree")})
    tbo = r_badov.get("log_text", "")
    check("bad_override_reports_clear_error_exit7", r_badov["exit"] == 7 and "FIRELIGHT_ASSET_DIR override is incomplete" in tbo and "assets: FATAL" in tbo, f"exit={r_badov['exit']}")
    check("bad_override_does_not_start_d3d", r_badov["exit"] == 7 and "renderer-backend" not in tbo and "renderer: backend" not in tbo, "no D3D init was attempted")

    # Fatal: no writable cache location anywhere -> clear error, exit 7, no D3D init (no dialog because --log is given).
    blocker = QA / "blocker-file"
    blocker.write_text("this is a regular file, not a directory\n", encoding="ascii")
    bad_root = blocker / "sub"
    r_nocache = run_case("error-no-writable-cache", ["--diagnose"],
                         env_extra={"FIRELIGHT_CACHE_ROOT": str(bad_root), "TEMP": str(bad_root), "TMP": str(bad_root)})
    tnc = r_nocache.get("log_text", "")
    check("no_writable_cache_reports_clear_error_exit7", r_nocache["exit"] == 7 and "assets: FATAL could not unpack embedded runtime assets" in tnc and "D3D11 renderer not started" in tnc,
          f"exit={r_nocache['exit']} log has pack sha + attempted-candidate errors")
    check("no_writable_cache_does_not_start_d3d", "renderer-backend" not in tnc and "renderer: backend" not in tnc, "")

    # Valid FIRELIGHT_ASSET_DIR override: copy of the verified cache tree -> mode=override.
    override_tree = QA / "override-tree"
    if override_tree.exists():
        shutil.rmtree(override_tree)
    shutil.copytree(extracted_dir, override_tree)
    r_ov = run_case("diag-override-tree", ["--diagnose"], env_mode="strip", env_extra={"FIRELIGHT_ASSET_DIR": str(override_tree)})
    tov = r_ov.get("log_text", "")
    check("valid_override_tree_mode_override", r_ov["exit"] == 0 and "mode=override" in tov and "override=1" in tov and "cacheState=n/a" in tov and str(override_tree) in tov, "no cache writes in override mode")
    check("isolated_dir_only_exe_after_diagnostics", isolated_ok(), f"contents={[p.name for p in qa_isolated.iterdir()]}")

    # ---------------- deterministic captures ----------------
    captures = {
        "hw-ready-1600x900": ([], ["--capture", None, "--state", "ready", "--width", "1600", "--height", "900"], Path(r"C:\Users\A"), "inherit"),
        "hw-bt2.5-1600x900": ([], ["--capture", None, "--state", "burning", "--burn-time", "2.5", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-bt5.0-1600x900": ([], ["--capture", None, "--state", "burning", "--burn-time", "5.0", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-bt7.0-1600x900": ([], ["--capture", None, "--state", "burning", "--burn-time", "7.0", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-burning000-1600x900": ([], ["--capture", None, "--state", "burning", "--burn-time", "0", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-burning060-1600x900": ([], ["--capture", None, "--state", "burning", "--burn-time", "60", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-burning180-1600x900": ([], ["--capture", None, "--state", "burning", "--burn-time", "180", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-burning360-1600x900": ([], ["--capture", None, "--state", "burning", "--burn-time", "360", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-burning540-1600x900": ([], ["--capture", None, "--state", "burning", "--burn-time", "540", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-burned600-1600x900": ([], ["--capture", None, "--state", "burned", "--burn-time", "600", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-burned-default-1600x900": ([], ["--capture", None, "--state", "burned", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-refuel620-1600x900": ([], ["--capture", None, "--state", "refuel", "--burn-time", "620", "--width", "1600", "--height", "900"], None, "inherit"),
        "hw-rekindle630-1600x900": ([], ["--capture", None, "--state", "rekindle", "--burn-time", "630", "--width", "1600", "--height", "900"], None, "inherit"),
        "warp-ready-1600x900": (["FIRELIGHT_FORCE_WARP=1"], ["--capture", None, "--state", "ready", "--width", "1600", "--height", "900"], None, "inherit"),
        "warp-bt5.0-1600x900": (["FIRELIGHT_FORCE_WARP=1"], ["--capture", None, "--state", "burning", "--burn-time", "5.0", "--width", "1600", "--height", "900"], None, "inherit"),
        "warp-auto-nogpu-ready-1600x900": (["FIRELIGHT_SIMULATE_NO_GPU=1"], ["--capture", None, "--state", "ready", "--width", "1600", "--height", "900"], None, "inherit"),
        "warp-cli-ready-800x450": ([], ["--software-render", "--capture", None, "--state", "ready", "--width", "800", "--height", "450"], None, "inherit"),
        "override-ready-1600x900": ([], ["--capture", None, "--state", "ready", "--width", "1600", "--height", "900"], None, "inherit", {"FIRELIGHT_ASSET_DIR": str(override_tree)}),
    }
    if not args.no_captures:
        for name, spec in captures.items():
            envs = spec[0]
            argv_t = list(spec[1])
            cwd = spec[2] if len(spec) > 2 and spec[2] is not None else qa_cwd
            mode = spec[3] if len(spec) > 3 else "inherit"
            extra_env = spec[4] if len(spec) > 4 else None
            png = REPORT / "captures" / f"{name}.png"
            log = REPORT / "logs" / "captures" / f"{name}.log"
            for p in (png, log):
                if p.exists():
                    p.unlink()
            env = dict(extra_env or {})
            if mode == "strip":
                pass
            for kv in envs:
                k, v = kv.split("=", 1)
                env[k] = v
            argv = [a if a is not None else str(png) for a in argv_t]
            # run_case always prefixes --log; place --capture as given
            rec = run_case(f"capture:{name}", argv, env_mode=mode, env_extra=env, cwd=cwd, timeout=900, log_path=log)
            rec["png"] = str(png)
            if png.exists():
                rec["png_sha256"] = sha256_file(png)
                rec["png_bytes"] = png.stat().st_size
                text = rec.get("log_text", "")
                if name.startswith("hw-"):
                    check(f"capture {name} exit0 + exact reference hash", rec["exit"] == 0 and rec["png_sha256"] == EXPECTED_HW[name],
                          f"sha256={rec['png_sha256']} bytes={rec['png_bytes']} seconds={rec['seconds']}")
                elif name == "warp-auto-nogpu-ready-1600x900":
                    check(f"capture {name} exit0 + automatic WARP notice", rec["exit"] == 0 and "renderer-backend: backend=warp software=1 forced=0" in text and WARP_NOTICE_AUTO in text and "No GPU detected" in text,
                          f"sha256={rec['png_sha256']} bytes={rec['png_bytes']} seconds={rec['seconds']}")
                elif name == "warp-cli-ready-800x450":
                    ok_cli = rec["exit"] == 0 and "renderer-backend: backend=warp software=1 forced=1" in text and "--software-render" in text and WARP_NOTICE_FORCED in text
                    check(f"capture {name} exit0 + CLI --software-render uses WARP", ok_cli, f"sha256={rec['png_sha256']} bytes={rec['png_bytes']} seconds={rec['seconds']}")
                elif name.startswith("warp-"):
                    check(f"capture {name} exit0 + forced WARP notice", rec["exit"] == 0 and "renderer-backend: backend=warp software=1 forced=1" in text and WARP_NOTICE_FORCED in text,
                          f"sha256={rec['png_sha256']} bytes={rec['png_bytes']} seconds={rec['seconds']}")
                elif name.startswith("override-"):
                    check(f"capture {name} exit0 + override tree used", rec["exit"] == 0 and "mode=override" in text and "override=1" in text and rec["png_sha256"] == EXPECTED_HW["hw-ready-1600x900"] and str(override_tree) in text,
                          f"sha256={rec['png_sha256']} bytes={rec['png_bytes']} seconds={rec['seconds']}")
                    ov_changed = [rel for rel, h in {p.relative_to(override_tree).as_posix(): sha256_file(p) for p in override_tree.rglob('*') if p.is_file() and p.name != '.complete'}.items() if expected_files.get(rel) != h]
                    check("override_tree_not_modified_by_run", not ov_changed, f"modified={ov_changed[:5]}")
            else:
                check(f"capture {name} produced png", False, f"exit={rec['exit']} log={log}")
            # ensure no stray file in exe dir and cwd-empty stays empty
            if not isolated_ok():
                check("isolated_exe_dir_strict", False, f"unexpected files created next to exe: {[p.name for p in qa_isolated.iterdir()]}")
        check("isolated_dir_only_exe_after_all_runs", isolated_ok(), f"contents={[p.name for p in qa_isolated.iterdir()]}")
        check("empty_cwd_still_empty_after_all_runs", not any(qa_cwd.iterdir()), f"contents={[p.name for p in qa_cwd.iterdir()]}")

    ok = all(c["pass"] for c in checks)
    data["checks"] = checks
    data["result"] = "PASS" if ok else "FAIL"
    data["pass"] = sum(1 for c in checks if c["pass"])
    data["fail"] = sum(1 for c in checks if not c["pass"])
    data["finished"] = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    # Strip embedded log text from the compact summary (keep it under logs/).
    for rec in data["runs"].values():
        rec.pop("log_text", None)
    (REPORT / "artifacts" / "portable-qa.json").write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"\nPORTABLE QA RESULT: {data['result']} pass={data['pass']} fail={data['fail']}", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
