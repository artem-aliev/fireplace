"""Deterministic capture runner for the stage6-fire experiment (wraps the GUI exe).

Usage:
    python run_capture.py --exe PATH --png PATH --log PATH -- <extra Firelight args...>
Runs one capture, waits for exit, prints exit code / elapsed / png sha256.
Only writes to the paths passed in (reports/stage6-fire/**).
"""
from __future__ import annotations

import argparse
import hashlib
import os
import subprocess
import sys
import time
from pathlib import Path


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--png", required=True)
    ap.add_argument("--log", required=True)
    ap.add_argument("--timeout", type=float, default=1200.0)
    ap.add_argument("rest", nargs=argparse.REMAINDER)
    a = ap.parse_args()
    rest = a.rest
    if rest and rest[0] == "--":
        rest = rest[1:]
    png, log = Path(a.png).resolve(), Path(a.log).resolve()
    png.parent.mkdir(parents=True, exist_ok=True)
    log.parent.mkdir(parents=True, exist_ok=True)
    if png.exists():
        png.unlink()
    cmd = [str(Path(a.exe).resolve()), "--capture", str(png), "--log", str(log)] + rest
    env = os.environ.copy()
    t0 = time.time()
    try:
        p = subprocess.run(cmd, cwd=str(Path(__file__).resolve().parents[3]), env=env, timeout=a.timeout)
        rc = p.returncode
    except subprocess.TimeoutExpired:
        rc = -999
    dt = time.time() - t0
    sha = hashlib.sha256(png.read_bytes()).hexdigest() if png.exists() else ""
    size = png.stat().st_size if png.exists() else 0
    print(f"{png.name} exit={rc} elapsed={dt:.1f}s bytes={size} sha256={sha}", flush=True)
    return 0 if rc == 0 and png.exists() else 1


if __name__ == "__main__":
    sys.exit(main())
