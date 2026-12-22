"""Parse Stage V live FPS logs into reports/stage5-final/artifacts/fps-summary.json.

All numbers come from actual D3D11 live windows at 1440x810 (FIRELIGHT_PROFILE=1).
Idle: dedicated undisturbed runs, first (window-attach/warm-up) heartbeat excluded.
Burning: 2-second profile windows of the full live E2E run, classified by the
following heartbeat's phase=Burning line.  Baseline/perf prototypes retain their
published Stage IV-perf burning numbers in the report; this script records the
fresh same-method idle checks and the merged-candidate live runs.
"""
from __future__ import annotations

import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WS = ROOT.parents[1]
REP = WS / "reports" / "stage5-final"
LOGS = REP / "logs"
LIVE = REP / "live"
OUT = REP / "artifacts" / "fps-summary.json"


def idle_summary(path: Path) -> dict:
    vals = []
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"heartbeat: t=.* fps=([\d.]+)", ln)
        if m:
            vals.append(float(m.group(1)))
    steady = vals[1:]
    periods = []
    prof = []
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"profile-live: frames=(\d+) period=([\d.]+)ms fps=([\d.]+)", ln)
        if m:
            periods.append(float(m.group(2)))
            prof.append(ln)
    gpu = []
    for ln in prof[1:]:
        m = re.search(r"gpu ms/frame\(n=\d+\): env=([\d.]+) logs=([\d.]+) fire=([\d.]+) bloom=([\d.]+) comp=([\d.]+) hudOverlay=([\d.]+) total=([\d.]+)", ln)
        if m:
            gpu.append({k: float(m.group(i + 1)) for i, k in enumerate(("env", "logs", "fire", "bloom", "comp", "hudOverlay", "total"))})
    avg_gpu = {k: round(sum(g[k] for g in gpu) / len(gpu), 3) for k in gpu[0]} if gpu else {}
    return {"heartbeat_fps": vals, "steady_fps": steady, "steady_avg": round(sum(steady) / len(steady), 2) if steady else None,
            "steady_min": min(steady) if steady else None, "steady_max": max(steady) if steady else None,
            "steady_period_ms_avg": round(sum(periods[1:]) / len(periods[1:]), 3) if len(periods) > 1 else None,
            "gpu_ms_avg_steady": avg_gpu, "log": str(path.relative_to(WS)).replace("\\", "/")}


def e2e_burning(path: Path) -> dict:
    txt = path.read_text(encoding="utf-8", errors="replace")
    blocks = txt.split("profile-live:")[1:]
    rows = []
    for b in blocks:
        head = b.splitlines()[0]
        m = re.match(r" frames=(\d+) period=([\d.]+)ms fps=([\d.]+)", head)
        if not m:
            continue
        fps, period = float(m.group(3)), float(m.group(2))
        pm = re.search(r"heartbeat: phase=(\w+) .*?bt=([\d.]+) .*?flames=(\d+)", b)
        phase = pm.group(1) if pm else ""
        g = re.search(r"gpu ms/frame\(n=\d+\): env=([\d.]+) logs=([\d.]+) fire=([\d.]+) bloom=([\d.]+) comp=([\d.]+) hudOverlay=([\d.]+) total=([\d.]+)", b)
        row = {"fps": fps, "period_ms": period, "phase": phase, "bt_end": float(pm.group(2)) if pm else None, "flames_end": int(pm.group(3)) if pm else None}
        if g:
            row["gpu_ms"] = {k: float(g.group(i + 1)) for i, k in enumerate(("env", "logs", "fire", "bloom", "comp", "hudOverlay", "total"))}
        rows.append(row)
    burning = [r for r in rows if r["phase"] == "Burning"]
    bf = [r["fps"] for r in burning]
    return {"windows": rows, "burning_fps": bf, "burning_all_avg": round(sum(bf) / len(bf), 2) if bf else None,
            "burning_last6_avg": round(sum(bf[-6:]) / len(bf[-6:]), 2) if bf else None,
            "burning_min": min(bf) if bf else None, "burning_max": max(bf) if bf else None,
            "log": str(path.relative_to(WS)).replace("\\", "/")}


def main() -> int:
    out = {"resolution": [1440, 810], "display_hz": 60, "idle": {}, "e2e": {}}
    for key, p in {
        "baseline_ea68_vsync": LOGS / "idle-baseline-vsync.log",
        "perf_5356_vsync": LOGS / "idle-perf-vsync.log",
        "perf_5356_uncapped": LOGS / "idle-perf-uncapped.log",
        "merged_final_vsync": LOGS / "idle-vsync.log",
        "merged_final_uncapped": LOGS / "idle-uncapped.log",
    }.items():
        if p.exists():
            out["idle"][key] = idle_summary(p)
    for key, p in {
        "merged_final_vsync": LIVE / "final-vsync-logs" / "live-e2e-exe.log",
        "merged_final_uncapped": LIVE / "final-uncapped-logs" / "live-e2e-exe.log",
    }.items():
        if p.exists():
            out["e2e"][key] = e2e_burning(p)
    OUT.write_text(json.dumps(out, indent=2), encoding="utf-8")
    print("idle:")
    for k, v in out["idle"].items():
        print(f"  {k:26s} steady avg={v['steady_avg']} range={v['steady_min']}..{v['steady_max']} periods={v['steady_fps']}")
    print("e2e burning windows:")
    for k, v in out["e2e"].items():
        print(f"  {k:26s} fps={v['burning_fps']} all_avg={v['burning_all_avg']} last6_avg={v['burning_last6_avg']}")
    print("wrote", OUT)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
