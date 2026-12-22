"""Deterministic Stage V-final capture set (offscreen, D3D11 + Jolt + splitwood).

Usage:
    py -3.12 experiments/stage5-final/scripts/capture_all.py [--outdir DIR] [--logdir DIR] [--jobs N]

Runs experiments/stage5-final/bin/FirelightStage5Candidate.exe once per state and
checks exit code 0.  All frames are deterministic: same args -> same PNG.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
EXE = ROOT / "bin" / "FirelightStage5Candidate.exe"

SHOTS = [
    ("cap-empty-1600x900.png", ["--state", "empty", "--width", "1600", "--height", "900"]),
    ("cap-held-1600x900.png", ["--state", "held", "--width", "1600", "--height", "900", "--aim-x", "0.50", "--aim-z", "0.22", "--aim-yaw", "14", "--aim-pitch", "-6"]),
    ("cap-flight-1600x900.png", ["--state", "flight", "--width", "1600", "--height", "900", "--aim-x", "0.10", "--aim-z", "0.16", "--aim-yaw", "176", "--aim-pitch", "-8", "--flight-steps", "5"]),
    ("cap-ready-1600x900.png", ["--state", "ready", "--width", "1600", "--height", "900"]),
    ("cap-burning-bt2.5-1600x900.png", ["--state", "burning", "--burn-time", "2.5", "--width", "1600", "--height", "900"]),
    ("cap-burning-bt5.0-1600x900.png", ["--state", "burning", "--burn-time", "5.0", "--width", "1600", "--height", "900"]),
    ("cap-burned-1600x900.png", ["--state", "burned", "--width", "1600", "--height", "900"]),
    ("cap-ready-1920x1080.png", ["--state", "ready", "--width", "1920", "--height", "1080"]),
    ("cap-burning-bt5.0-1920x1080.png", ["--state", "burning", "--burn-time", "5.0", "--width", "1920", "--height", "1080"]),
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--outdir", default=str(WORKSPACE / "reports" / "stage5-final" / "artifacts" / "final"))
    ap.add_argument("--logdir", default=str(WORKSPACE / "reports" / "stage5-final" / "logs"))
    ap.add_argument("--only", default="")
    ap.add_argument("--determinism", action="store_true", help="render ready twice into _det-a/_det-b and compare")
    ap.add_argument("--jobs", type=int, default=1, help="parallel capture processes (1..4); outputs are independent/deterministic")
    args = ap.parse_args()
    outdir, logdir = Path(args.outdir), Path(args.logdir)
    outdir.mkdir(parents=True, exist_ok=True)
    logdir.mkdir(parents=True, exist_ok=True)
    jobs = []
    for name, extra in SHOTS:
        if args.only and args.only not in name:
            continue
        jobs.append((name, extra, name[:-4]))
    if args.determinism:
        jobs += [("det-ready-a.png", ["--state", "ready", "--width", "1600", "--height", "900"], "det-ready-a"),
                 ("det-ready-b.png", ["--state", "ready", "--width", "1600", "--height", "900"], "det-ready-b")]

    def run_one(job):
        name, extra, stem = job
        png = outdir / name
        log = logdir / (stem + ".log")
        if png.exists():
            png.unlink()
        t0 = time.time()
        p = subprocess.run([str(EXE), "--capture", str(png), "--log", str(log)] + extra, cwd=str(WORKSPACE))
        dt = time.time() - t0
        sha = hashlib.sha256(png.read_bytes()).hexdigest() if png.exists() else ""
        return {"png": name, "exit": p.returncode, "seconds": round(dt, 2), "bytes": png.stat().st_size if png.exists() else 0, "sha256": sha, "args": extra}

    manifest = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, min(4, int(args.jobs)))) as pool:
        for rec in pool.map(run_one, jobs):
            if rec["png"].startswith("det-ready-"):
                print(f"determinism {rec['png']}: exit={rec['exit']} sha256={rec['sha256']}")
            else:
                manifest.append(rec)
                print(f"{rec['png']:38s} exit={rec['exit']} {rec['seconds']:5.1f}s bytes={rec['bytes']} sha256={rec['sha256'][:16]}", flush=True)
    if args.determinism:
        # Determinism probes are listed separately, not among the state frames.
        hashes = [hashlib.sha256((outdir / f"det-ready-{tag}.png").read_bytes()).hexdigest() for tag in ("a", "b")]
        manifest.append({"determinism_ready": hashes, "equal": hashes[0] == hashes[1]})
    (Path(args.logdir) / "capture-manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return 0 if all(m.get("exit", 0) == 0 for m in manifest if "exit" in m) else 1


if __name__ == "__main__":
    sys.exit(main())
