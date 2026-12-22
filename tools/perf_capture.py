"""Deterministic capture driver for stage6-perf.

Runs the optimized stage6-perf exe (and, for a same-session 1440x810
reference, the read-only stage6-final exe) and records exit code, wall time,
bytes, SHA-256 and the exact argv/env overrides in a manifest.

Only writes under reports/stage6-perf/.

Usage (from any cwd):
  <bundled python> experiments/stage6-perf/tools/perf_capture.py --group perf-1600 --jobs 3
  <bundled python> experiments/stage6-perf/tools/perf_capture.py --group perf-1440 --jobs 3
  <bundled python> experiments/stage6-perf/tools/perf_capture.py --group ref-1440 --jobs 3
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import subprocess
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WS = ROOT.parents[1]
REPORT = WS / "reports" / "stage6-perf"
PERF_EXE = ROOT / "bin" / "FirelightStage6Perf.exe"
REF_EXE = WS / "experiments" / "stage6-final" / "bin" / "FirelightStage6Final.exe"


def shot(name: str, state: str, w: int, h: int, extra: list[str] | None = None, env: dict | None = None) -> dict:
    args = ["--state", state, "--width", str(w), "--height", str(h)]
    if state == "burning":
        args += ["--burn-time", name.split("bt")[1].split("-")[0] if "bt" in name else "5.0"]
    args += extra or []
    return {"name": name, "args": args, "env": env or {}}


GROUPS: dict[str, dict] = {
    "perf-1600": {
        "exe": PERF_EXE, "out": REPORT / "captures" / "perf-1600", "w": 1600, "h": 900,
        "shots": [
            shot("perf-ready-1600x900.png", "ready", 1600, 900),
            shot("perf-bt2.5-1600x900.png", "burning", 1600, 900),
            shot("perf-bt5.0-1600x900.png", "burning", 1600, 900, env={"CF_TRACE": "1", "FB_TRACE": "1"}),
            shot("perf-bt7.0-1600x900.png", "burning", 1600, 900),
            shot("perf-burned-1600x900.png", "burned", 1600, 900),
            shot("perf-repeat-bt5.0-1600x900.png", "burning", 1600, 900),
        ],
    },
    "perf-1440": {
        "exe": PERF_EXE, "out": REPORT / "captures" / "perf-1440", "w": 1440, "h": 810,
        "shots": [
            shot("perf-bt2.5-1440x810.png", "burning", 1440, 810),
            shot("perf-bt5.0-1440x810.png", "burning", 1440, 810, env={"CF_TRACE": "1"}),
            shot("perf-bt7.0-1440x810.png", "burning", 1440, 810),
        ],
    },
    "ref-1440": {
        "exe": REF_EXE, "out": REPORT / "captures" / "ref-1440", "w": 1440, "h": 810,
        "shots": [
            shot("ref-bt2.5-1440x810.png", "burning", 1440, 810),
            shot("ref-bt5.0-1440x810.png", "burning", 1440, 810, env={"CF_TRACE": "1"}),
            shot("ref-bt7.0-1440x810.png", "burning", 1440, 810),
        ],
    },
}


def run_one(group: str, cfg: dict, s: dict) -> dict:
    exe, outdir = cfg["exe"], cfg["out"]
    logdir = REPORT / "logs" / "captures" / group
    outdir.mkdir(parents=True, exist_ok=True)
    logdir.mkdir(parents=True, exist_ok=True)
    png = outdir / s["name"]
    log = logdir / (png.stem + ".log")
    for p in (png, log):
        if p.exists():
            p.unlink()
    env = os.environ.copy()
    env.update({str(k): str(v) for k, v in s["env"].items()})
    cmd = [str(exe)] + s["args"] + ["--capture", str(png), "--log", str(log)]
    t0 = time.time()
    with open(logdir / (png.stem + ".stdout.txt"), "wb") as so:
        cp = subprocess.run(cmd, cwd=str(WS), env=env, stdout=so, stderr=subprocess.STDOUT, timeout=900)
    rec = {"group": group, "exe": str(exe.relative_to(WS)).replace("\\", "/"), "png": str(png.relative_to(REPORT)).replace("\\", "/"),
           "exit": cp.returncode, "seconds": round(time.time() - t0, 2), "args": s["args"], "env": s["env"]}
    if png.exists():
        b = png.read_bytes()
        rec.update({"bytes": len(b), "sha256": hashlib.sha256(b).hexdigest()})
    else:
        rec.update({"bytes": 0, "sha256": None, "error": "png not produced"})
    print(json.dumps({k: rec[k] for k in ("group", "png", "exit", "seconds", "bytes", "sha256")}), flush=True)
    return rec


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--group", required=True, choices=sorted(GROUPS))
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("--cf-steps", default="", help="optional CF_STEPS override probe; outputs go to <group>-cf<steps>")
    args = ap.parse_args()
    group = args.group
    cfg = GROUPS[args.group]
    if args.cf_steps:
        import copy
        group = f"{args.group}-cf{int(float(args.cf_steps))}"
        cfg = copy.deepcopy(cfg)
        cfg["out"] = REPORT / "captures" / group
        for s in cfg["shots"]:
            s["env"] = {**s["env"], "CF_STEPS": str(args.cf_steps)}
    recs: list[dict] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as ex:
        futs = [ex.submit(run_one, group, cfg, s) for s in cfg["shots"]]
        for f in futs:
            recs.append(f.result())
    mdir = REPORT / "artifacts" / "captures"
    mdir.mkdir(parents=True, exist_ok=True)
    (mdir / f"{group}.json").write_text(json.dumps(recs, indent=2), encoding="utf-8")
    bad = [r for r in recs if r["exit"] != 0 or not r["sha256"]]
    print(f"CAPTURE GROUP {group}: {len(recs) - len(bad)}/{len(recs)} ok, elapsed recorded per entry")
    return 1 if bad else 0


if __name__ == "__main__":
    raise SystemExit(main())
