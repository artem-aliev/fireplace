"""Steady-state live FPS driver: idle -> pick a log -> aim -> hold still (or optionally rotate).

Reuses tests/live_e2e.py's real window attach / posted-message helpers, so it works for
the pristine baseline exe (baseline-run/bin) and the optimized exe alike.

Usage:
  python tools/perf_states.py --exe <path> --tag baseline|opt --seconds-idle 4 --seconds-hold 6 [--uncapped]
"""
from __future__ import annotations

import argparse
import os
import shutil
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
REPORT = WORKSPACE / "reports" / "stage4-perf"
sys.path.insert(0, str(ROOT / "tests"))
from live_e2e import Live, make_process_dpi_aware, VK_RIGHT, VK_UP, VK_DOWN  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default="")
    ap.add_argument("--tag", default="measure")
    ap.add_argument("--width", type=int, default=1440)
    ap.add_argument("--height", type=int, default=810)
    ap.add_argument("--seconds-idle", type=float, default=4.0)
    ap.add_argument("--seconds-hold", type=float, default=6.0)
    ap.add_argument("--rotate", type=int, default=0, help="extra RIGHT arrow presses spaced 0.08s during the held phase")
    ap.add_argument("--uncapped", action="store_true")
    ap.add_argument("--outroot", default="")
    args = ap.parse_args()
    make_process_dpi_aware()
    outroot = Path(args.outroot) if args.outroot else (REPORT / args.tag)
    outdir, logdir = outroot / "live", outroot / "logs"
    outdir.mkdir(parents=True, exist_ok=True)
    logdir.mkdir(parents=True, exist_ok=True)
    live = Live(outdir, logdir, args.width, args.height, 7.0, exe=(args.exe or None), uncapped=args.uncapped)
    ok = True
    try:
        live.attach()
        print(f"attached {live.cw}x{live.ch} exe={live.exe} uncapped={live.uncapped}", flush=True)
        time.sleep(args.seconds_idle)
        held = live.pick_from_rack()
        live.aim_to(0.50, 0.20)
        if args.rotate:
            for _ in range(args.rotate):
                live.key(VK_RIGHT)
                time.sleep(0.08)
            time.sleep(0.3)
        time.sleep(args.seconds_hold)
        live.record("holds-done", held=held)
    except Exception as e:  # noqa: BLE001
        ok = False
        print("FAILED:", repr(e), flush=True)
    finally:
        rc = live.close()
        data = live.read_log()
        (logdir / "live-e2e-exe.log").write_text(data, encoding="utf-8")
        for ln in data.splitlines():
            if ln.startswith(("heartbeat: t=", "profile-live:", "live presentation", "error", "live render error")):
                print(ln, flush=True)
        print(f"result={'OK' if ok else 'FAILED'} exit={rc} frames={sum(1 for _ in ())}", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
