"""Parallel deterministic capture batch for the stage6-fire experiment.

Usage:
    python capture_fire.py --exe PATH --outdir DIR --logdir DIR --prefix base \
        --shots bt2.5:1600x900,bt5.0:1600x900,bt7.0:1600x900,bt2.5:1920x1080,... --jobs 3
Writes <prefix>-bt5.0-1600x900.png / .log and <logdir>/<prefix>-manifest.json.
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

WORKSPACE = Path(__file__).resolve().parents[3]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--logdir", required=True)
    ap.add_argument("--prefix", default="after")
    ap.add_argument("--shots", default="bt2.5:1600x900,bt5.0:1600x900,bt7.0:1600x900")
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("--trace", action="store_true")
    ap.add_argument("--tag", default="")
    ap.add_argument("--env", action="append", default=[], help="extra KEY=VALUE for the renderer environment")
    args = ap.parse_args()
    exe = str(Path(args.exe).resolve())
    outdir, logdir = Path(args.outdir).resolve(), Path(args.logdir).resolve()
    outdir.mkdir(parents=True, exist_ok=True)
    logdir.mkdir(parents=True, exist_ok=True)
    shots = []
    for tok in args.shots.split(","):
        tok = tok.strip()
        if not tok:
            continue
        bt, res = tok.split(":")
        shots.append((bt, res))

    def run_one(shot):
        bt, res = shot
        w, h = res.split("x")
        name = f"{args.prefix}-{bt}-{res}.png"
        stem = name[:-4]
        png = outdir / name
        log = logdir / (stem + ".log")
        if png.exists():
            png.unlink()
        cmd = [exe, "--capture", str(png), "--log", str(log), "--state", "burning",
               "--burn-time", bt.replace("bt", ""), "--width", w, "--height", h]
        env = os.environ.copy()
        if args.trace:
            env["CF_TRACE"] = "1"
        for kv in args.env:
            k, _, v = kv.partition("=")
            env[k] = v
        t0 = time.time()
        try:
            with open(logdir / (stem + ".stderr.txt"), "wb") as errf:
                p = subprocess.run(cmd, cwd=str(WORKSPACE), env=env, timeout=1500, stderr=errf)
            rc = p.returncode
        except subprocess.TimeoutExpired:
            rc = -999
        dt = time.time() - t0
        sha = hashlib.sha256(png.read_bytes()).hexdigest() if png.exists() else ""
        rec = {"png": name, "exit": rc, "seconds": round(dt, 1), "bytes": png.stat().st_size if png.exists() else 0,
               "sha256": sha, "burn": bt, "res": res}
        print(f"{name:34s} exit={rc} {dt:6.1f}s bytes={rec['bytes']} sha256={sha[:16]}", flush=True)
        return rec

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, min(4, args.jobs))) as pool:
        manifest = list(pool.map(run_one, shots))
    tag = ("-" + args.tag) if args.tag else ""
    (logdir / f"{args.prefix}-manifest{tag}.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return 0 if all(r["exit"] == 0 for r in manifest) else 1


if __name__ == "__main__":
    sys.exit(main())
