"""Deterministic Stage VI-final capture matrix (offscreen D3D11 + Jolt).

Run from the workspace root:
    py -3.12 experiments/stage6-final/scripts/capture_final.py --group final --jobs 3
    py -3.12 experiments/stage6-final/scripts/capture_final.py --group baseline --jobs 3

`final` captures the merged executable's state frames, exact A/B repeats and
same-exe isolation frames (CF_SMOKE=0 for smoke; zero new-light flux falls back
to the Stage V particle lights for light-only deltas). `baseline` runs the
untouched Stage V default exe with the same state arguments. Every output and
log goes under reports/stage6-final/.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WS = ROOT.parents[1]
REPORT = WS / "reports" / "stage6-final"
FINAL_EXE = ROOT / "bin" / "FirelightStage6Final.exe"
BASE_EXE = WS / "experiments" / "stage5-final" / "bin" / "FirelightStage5Candidate.exe"


def state_args(state: str, w: int, h: int) -> list[str]:
    a = ["--state", state, "--width", str(w), "--height", str(h)]
    if state == "burning":
        raise ValueError("use burning_args")
    return a


def burning_args(t: str, w: int = 1600, h: int = 900) -> list[str]:
    return ["--state", "burning", "--burn-time", t, "--width", str(w), "--height", str(h)]


# name, exe key, args, env overrides (all other environment variables inherited)
FINAL_SHOTS = [
    ("final-ready-1600x900.png", state_args("ready", 1600, 900), {}),
    ("final-bt2.5-1600x900.png", burning_args("2.5"), {}),
    ("final-bt5.0-1600x900.png", burning_args("5.0"), {"CF_TRACE": "1", "FB_TRACE": "1"}),
    ("final-bt7.0-1600x900.png", burning_args("7.0"), {}),
    ("final-burned-1600x900.png", state_args("burned", 1600, 900), {}),
    ("final-ready-1920x1080.png", state_args("ready", 1920, 1080), {}),
    ("final-bt5.0-1920x1080.png", burning_args("5.0", 1920, 1080), {}),
    ("repeat-ready-1600x900.png", state_args("ready", 1600, 900), {}),
    ("repeat-bt5.0-1600x900.png", burning_args("5.0"), {}),
    ("nosmoke-bt2.5-1600x900.png", burning_args("2.5"), {"CF_SMOKE": "0"}),
    ("nosmoke-bt5.0-1600x900.png", burning_args("5.0"), {"CF_SMOKE": "0"}),
    ("nosmoke-bt7.0-1600x900.png", burning_args("7.0"), {"CF_SMOKE": "0"}),
    ("oldlights-bt2.5-1600x900.png", burning_args("2.5"), {"FB_ROOT_FLUX": "0", "FB_TOP_FLUX": "0", "FB_TRACE": "1"}),
    ("oldlights-bt5.0-1600x900.png", burning_args("5.0"), {"FB_ROOT_FLUX": "0", "FB_TOP_FLUX": "0", "FB_TRACE": "1"}),
    ("oldlights-bt7.0-1600x900.png", burning_args("7.0"), {"FB_ROOT_FLUX": "0", "FB_TOP_FLUX": "0", "FB_TRACE": "1"}),
]

BASE_SHOTS = [
    ("base-ready-1600x900.png", state_args("ready", 1600, 900), {}),
    ("base-bt2.5-1600x900.png", burning_args("2.5"), {}),
    ("base-bt5.0-1600x900.png", burning_args("5.0"), {}),
    ("base-bt7.0-1600x900.png", burning_args("7.0"), {}),
    ("base-burned-1600x900.png", state_args("burned", 1600, 900), {}),
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", choices=["final", "baseline", "all"], default="all")
    ap.add_argument("--only", default="", help="substring filter on output PNG name")
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("--outroot", default=str(REPORT / "captures"))
    ap.add_argument("--logroot", default=str(REPORT / "logs" / "captures"))
    args = ap.parse_args()
    outroot, logroot = Path(args.outroot), Path(args.logroot)
    jobs = []
    if args.group in ("final", "all"):
        jobs += [("final", n, a, e) for n, a, e in FINAL_SHOTS if not args.only or args.only in n]
    if args.group in ("baseline", "all"):
        jobs += [("baseline", n, a, e) for n, a, e in BASE_SHOTS if not args.only or args.only in n]
    if not FINAL_EXE.exists() and any(g == "final" for g, *_ in jobs):
        raise SystemExit(f"missing final exe: {FINAL_EXE}")
    if not BASE_EXE.exists() and any(g == "baseline" for g, *_ in jobs):
        raise SystemExit(f"missing Stage V baseline exe: {BASE_EXE}")

    def run_one(job):
        group, name, extra, overrides = job
        outdir, logdir = outroot / group, logroot / group
        outdir.mkdir(parents=True, exist_ok=True)
        logdir.mkdir(parents=True, exist_ok=True)
        png, log, err = outdir / name, logdir / (name[:-4] + ".log"), logdir / (name[:-4] + ".stderr.txt")
        if png.exists():
            png.unlink()
        exe = FINAL_EXE if group == "final" else BASE_EXE
        env = os.environ.copy()
        env.update(overrides)
        t0 = time.time()
        p = subprocess.run([str(exe), "--capture", str(png), "--log", str(log)] + extra,
                           cwd=str(WS), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        dt = time.time() - t0
        err.write_bytes(p.stderr or b"")
        sha = hashlib.sha256(png.read_bytes()).hexdigest() if png.exists() else ""
        return {"group": group, "exe": str(exe.relative_to(WS)).replace("\\", "/"), "png": name,
                "exit": p.returncode, "seconds": round(dt, 2),
                "bytes": png.stat().st_size if png.exists() else 0, "sha256": sha,
                "args": extra, "env": overrides}

    records = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, min(4, args.jobs))) as pool:
        for rec in pool.map(run_one, jobs):
            records.append(rec)
            print(f"{rec['group']:8s} {rec['png']:36s} exit={rec['exit']} {rec['seconds']:5.1f}s "
                  f"bytes={rec['bytes']} sha256={rec['sha256'][:16]}", flush=True)
    for group in sorted({r["group"] for r in records}):
        dest = logroot / group / "manifest.json"
        dest.parent.mkdir(parents=True, exist_ok=True)
        # Keep a single manifest for the complete group when run in pieces.
        existing = {}
        if dest.exists():
            try:
                existing = {r["png"]: r for r in json.loads(dest.read_text(encoding="utf-8"))}
            except Exception:
                existing = {}
        existing.update({r["png"]: r for r in records if r["group"] == group})
        dest.write_text(json.dumps(list(existing.values()), indent=2), encoding="utf-8")
    return 0 if all(r["exit"] == 0 and r["bytes"] > 0 for r in records) else 1


if __name__ == "__main__":
    sys.exit(main())
