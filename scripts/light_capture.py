"""Stage VI-light deterministic capture driver.

Runs either the frozen stage5-final baseline exe (baseline-stage5/bin) or the
stage6-light exe (bin/FirelightStage6Light.exe) with explicit args and optional
FB_* / CF_* environment overrides.  Used for the before/after matrix, the
flicker series and the gain sweeps in reports/stage6-light.

Usage:
  py -3.12 experiments/stage6-light/scripts/light_capture.py --exe after --tag try2 \
      --outdir reports/stage6-light/artifacts/try2 --logdir reports/stage6-light/logs/try2 \
      --env FB_ROOT_FLUX=2.2,FB_DIFF=0.75 --shots bt5,bt5b,ready
Shots: bt5, bt5b (identical repeat), bt25, ready, burned, bt5-1080, and flick00..flick07
(burn-time 4.80..5.10 by 0.05 s).  `--shots` accepts 'all' or a comma list; `--only` is a
substring filter of the shot name.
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
WORKSPACE = ROOT.parents[1]
EXES = {
    "after": ROOT / "bin" / "FirelightStage6Light.exe",
    "before": ROOT / "baseline-stage5" / "bin" / "FirelightStage5Candidate.exe",
}
W, H = "1600", "900"


def base(w=W, h=H):
    return ["--width", w, "--height", h]


SHOTS = {
    "bt5": ["--state", "burning", "--burn-time", "5.0"] + base(),
    "bt5b": ["--state", "burning", "--burn-time", "5.0"] + base(),
    "bt25": ["--state", "burning", "--burn-time", "2.5"] + base(),
    "ready": ["--state", "ready"] + base(),
    "empty": ["--state", "empty"] + base(),
    "burned": ["--state", "burned"] + base(),
    "bt5-1080": ["--state", "burning", "--burn-time", "5.0"] + base("1920", "1080"),
}
for i in range(8):
    t = 4.80 + 0.05 * i
    SHOTS[f"flick{i:02d}"] = ["--state", "burning", "--burn-time", f"{t:.2f}"] + base()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", choices=sorted(EXES), default="after")
    ap.add_argument("--tag", default="run")
    ap.add_argument("--outdir", default=str(ROOT / "reports-tmp" / "run"))
    ap.add_argument("--logdir", default=str(ROOT / "reports-tmp" / "run-logs"))
    ap.add_argument("--shots", default="bt5")
    ap.add_argument("--only", default="")
    ap.add_argument("--env", default="", help="comma list KEY=VAL exported for the capture processes")
    ap.add_argument("--trace", action="store_true", help="set FB_TRACE=1 and save stderr")
    ap.add_argument("--jobs", type=int, default=3)
    args = ap.parse_args()
    outdir, logdir = Path(args.outdir).resolve(), Path(args.logdir).resolve()
    outdir.mkdir(parents=True, exist_ok=True)
    logdir.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    for kv in [s for s in args.env.split(",") if s.strip()]:
        k, v = kv.split("=", 1)
        env[k.strip()] = v.strip()
    if args.trace:
        env["FB_TRACE"] = "1"
    names = list(SHOTS) if args.shots == "all" else [s.strip() for s in args.shots.split(",") if s.strip()]
    names = [n for n in names if n in SHOTS and (not args.only or args.only in n)]
    exe = str(EXES[args.exe])

    def run_one(name):
        png = outdir / f"{name}.png"
        log = logdir / f"{name}.log"
        if png.exists():
            png.unlink()
        t0 = time.time()
        p = subprocess.run([exe, "--capture", str(png), "--log", str(log)] + SHOTS[name],
                           capture_output=True, text=True, env=env, cwd=str(WORKSPACE))
        (logdir / f"{name}.stderr.txt").write_text(p.stderr or "", encoding="utf-8")
        dt = time.time() - t0
        sha = hashlib.sha256(png.read_bytes()).hexdigest() if png.exists() else ""
        return {"exe": args.exe, "shot": name, "png": str(png), "log": str(log), "args": SHOTS[name],
                "env": {k: v for k, v in env.items() if k.startswith(("FB_", "CF_", "LF_", "FLAME_"))},
                "exit": p.returncode, "seconds": round(dt, 2), "bytes": png.stat().st_size if png.exists() else 0,
                "sha256": sha}

    recs = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        for rec in pool.map(run_one, names):
            recs.append(rec)
            print(f"{args.exe:6s} {rec['shot']:9s} exit={rec['exit']} {rec['seconds']:5.1f}s bytes={rec['bytes']} sha={rec['sha256'][:16]}", flush=True)
    (logdir / f"manifest-{args.tag}.json").write_text(json.dumps(recs, indent=2), encoding="utf-8")
    return 0 if all(r["exit"] == 0 for r in recs) else 1


if __name__ == "__main__":
    sys.exit(main())
