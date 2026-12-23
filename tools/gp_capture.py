#!/usr/bin/env python3
"""stage7-final deterministic D3D capture sweep (real 600 s combustion clock, embedded assets).

Runs experiments/stage7-final/bin/Firelight.exe with
FIRELIGHT_BURN_SCALE unset (default 1.0) for every requested state and writes
PNG + exe log + a manifest.  Jobs are "name:state:burnTime" triples; the default
set is the original batch at 0/60/180/360/540 s (burning), the consumed batch at
600 s (state burned -> BurnedOut at ~600.17 s), refuel at 620 s and rekindle at
630 s (all on the same core-per-log burn-clock semantics).

Usage:
  py -3.12 experiments/stage7-final/tools/gp_capture.py --outdir reports/stage7-final/captures
  ... --jobs "burning-060:burning:60,burned-600:burned:600" --width 1600 --height 900
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
DEFAULT_EXE = os.path.join(ROOT, "experiments", "stage8-burnfix", "bin", "Firelight.exe")
DEFAULT_CWD = os.path.join(ROOT, "experiments", "stage8-burnfix")
DEFAULT_JOBS = ("burning-000:burning:0,burning-060:burning:60,burning-180:burning:180,"
                "burning-360:burning:360,burning-540:burning:540,burned-600:burned:600,"
                "refuel-620:refuel:620,rekindle-630:rekindle:630")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=DEFAULT_EXE)
    ap.add_argument("--cwd", default=DEFAULT_CWD)
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--logdir", default=None)
    ap.add_argument("--jobs", default=DEFAULT_JOBS)
    ap.add_argument("--width", type=int, default=1600)
    ap.add_argument("--height", type=int, default=900)
    ap.add_argument("--seed", default="7.0")
    ap.add_argument("--timeout", type=int, default=1200)
    ap.add_argument("--manifest", default=None)
    ap.add_argument("--resume", action="store_true")
    args = ap.parse_args()
    SHADER_SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "src")

    outdir = os.path.abspath(args.outdir)
    logdir = os.path.abspath(args.logdir or os.path.join(outdir, "logs"))
    os.makedirs(outdir, exist_ok=True)
    os.makedirs(logdir, exist_ok=True)
    env = dict(os.environ)
    env.pop("FIRELIGHT_BURN_SCALE", None)  # default 1.0: real 600 s combustion clock
    records = []
    for job in [j for j in args.jobs.split(",") if j.strip()]:
        name, state, tstr = job.split(":")
        t = float(tstr)
        png = os.path.join(outdir, name + ".png")
        log = os.path.join(logdir, name + ".log")
        cmd = [args.exe, "--capture", png, "--state", state,
               "--burn-time", f"{t:.3f}", "--width", str(args.width), "--height", str(args.height),
               "--seed", str(args.seed), "--log", log]
        if args.resume and os.path.exists(png) and os.path.getsize(png) > 0:
            rec = {"name": name, "state": state, "burnTimeArg": t, "exit": 0, "elapsed_s": 0.0,
                   "png": png, "png_sha256": sha256(png), "png_bytes": os.path.getsize(png), "log": log,
                   "resumedExisting": True}
            records.append(rec)
            print(json.dumps(rec), flush=True)
            continue
        if os.path.exists(png):
            os.remove(png)
        t0 = time.time()
        try:
            cp = subprocess.run(cmd, cwd=args.cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=args.timeout)
            rc = cp.returncode
        except subprocess.TimeoutExpired:
            rc = -1
        elapsed = round(time.time() - t0, 2)
        has = os.path.exists(png)
        rec = {"name": name, "state": state, "burnTimeArg": t, "exit": rc, "elapsed_s": elapsed,
               "png": png if has else None,
               "png_sha256": sha256(png) if has else None,
               "png_bytes": os.path.getsize(png) if has else None, "log": log}
        records.append(rec)
        print(json.dumps(rec), flush=True)
        if rc != 0 or not has:
            print("FAILED job, tail of log:", flush=True)
            if os.path.exists(log):
                print(open(log, errors="replace").read()[-3000:], flush=True)
            break
    manifest = os.path.abspath(args.manifest or os.path.join(outdir, "capture-manifest.json"))
    with open(manifest, "w", encoding="utf-8") as f:
        json.dump({"exe": args.exe, "exe_sha256": sha256(args.exe) if os.path.exists(args.exe) else None,
                   "shader_sha256": {n: sha256(os.path.join(SHADER_SRC, n)) for n in
                                     ("firelight_render.hlsl", "log_burn_char.hlsl", "env_render.hlsl", "contact_fire.hlsl")},
                   "width": args.width, "height": args.height, "seed": args.seed,
                   "burnScaleEnv": env.get("FIRELIGHT_BURN_SCALE", "<unset -> 1.0>"), "records": records}, f, indent=2)
    ok = len(records) > 0 and all(r["exit"] == 0 and r["png"] for r in records)
    print(("OK " if ok else "INCOMPLETE ") + f"{sum(1 for r in records if r['exit'] == 0 and r['png'])}/{len(records)} captures -> {outdir}")
    return 0 if ok else 2


if __name__ == "__main__":
    sys.exit(main())
