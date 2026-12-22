"""Deterministic offscreen capture matrix for Firelight Stage IV-perf.

Runs the pristine baseline exe (baseline-run/bin, unchanged baseline sources) and the
optimized exe on the same states and sizes, storing PNG + exe log per capture.

Usage: python tools/capture_matrix.py --which baseline|opt --tag baseline|opt [--sizes 1440x810] [--states all]
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
REPORT = WORKSPACE / "reports" / "stage5-final"

STATES = [
    ("empty", "2.5"), ("held", "2.5"), ("flight", "2.5"), ("ready", "2.5"),
    ("burning", "2.5"), ("burning", "5.0"), ("burned", "2.5"),
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--which", choices=["baseline", "opt"], default="opt")
    ap.add_argument("--tag", default="")
    ap.add_argument("--sizes", nargs="+", default=["1440x810"])
    ap.add_argument("--states", nargs="+", default=[f"{s}:{b}" for s, b in STATES])
    ap.add_argument("--extra-env", nargs="*", default=[])
    ap.add_argument("--outroot", default="")
    ap.add_argument("--exe", default="")
    args = ap.parse_args()
    exe = Path(args.exe) if args.exe and args.which != "baseline" else ((ROOT / "baseline-run" / "bin" / "FirelightStage4Final.exe") if args.which == "baseline" else (ROOT / "bin" / "FirelightStage5Candidate.exe"))
    tag = args.tag or args.which
    outroot = Path(args.outroot) if args.outroot else (REPORT / tag)
    caps, logs = outroot / "captures", outroot / "capture-logs"
    caps.mkdir(parents=True, exist_ok=True)
    logs.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env.pop("FIRELIGHT_PROFILE", None)
    env.pop("LF_STEPS", None)
    for kv in args.extra_env:
        k, v = kv.split("=", 1)
        env[k] = v
    for size in args.sizes:
        w, h = size.split("x")
        for state_spec in args.states:
            state, bt = state_spec.split(":")
            name = f"cap-{state}" + (f"-bt{bt}" if state in ("burning", "burned") else "") + f"-{w}x{h}"
            png, log = caps / (name + ".png"), logs / (name + ".log")
            for p in (png, log):
                if p.exists():
                    p.unlink()
            cmd = [str(exe), "--capture", str(png), "--state", state, "--burn-time", bt, "--width", w, "--height", h, "--log", str(log)]
            t0 = time.time()
            r = subprocess.run(cmd, cwd=str(WORKSPACE), env=env, timeout=240)
            print(f"{tag:16s} {name:36s} exit={r.returncode} {time.time()-t0:5.1f}s png={'yes' if png.exists() else 'NO'}", flush=True)
            if r.returncode != 0:
                return r.returncode
    return 0


if __name__ == "__main__":
    sys.exit(main())
