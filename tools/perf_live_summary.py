"""Summarize FIRELIGHT_PROFILE=1 live-e2e logs for stage6-perf.

Parses every `profile-live:` line, carries the most recent `heartbeat: phase=...`
as phase_at_line, and reports all windows / Burning-phase windows / volumetric
Burning windows (fire_ms >= 4.0, same threshold as reports/stage6-final).
No thresholds discard slow (or fast) frames: tail dips are shown verbatim.

Usage:
  <bundled python> experiments/stage6-perf/tools/perf_live_summary.py ^
      --log baseline-vsync=reports/stage6-perf/logs/live/baseline-vsync/live-e2e-exe.log ^
      --log opt3-vsync=reports/stage6-perf/logs/live/opt3-vsync/live-e2e-exe.log ^
      --out reports/stage6-perf/artifacts/perf.json
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path

WS = Path(__file__).resolve().parent.parents[2]
RE_PHASE = re.compile(r"^heartbeat: phase=(\w+)")
RE_PROFILE = re.compile(
    r"^profile-live: frames=(\d+) period=([\d.]+)ms fps=([\d.]+) .*?"
    r"advance=([\d.]+) submit\(noPresent\)=([\d.]+) presentWait=([\d.]+) loop=([\d.]+) .*?"
    r"gpu ms/frame\(n=(\d+)\): env=([\d.]+) logs=([\d.]+) fire=([\d.]+) bloom=([\d.]+) comp=([\d.]+) hudOverlay=([\d.]+) total=([\d.]+) .*?"
    r"presentMode=(\d+) tearingSupported=(\d+)")
GPU = ("env", "logs", "fire", "bloom", "comp", "hudOverlay", "total")
CPU = ("advance", "submit", "presentWait", "loop")


def parse(path: Path) -> list[dict]:
    out, phase = [], "unknown"
    if not path.exists():
        return out
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = RE_PHASE.match(ln)
        if m:
            phase = m.group(1)
            continue
        m = RE_PROFILE.match(ln)
        if not m:
            continue
        rec = {"phase_at_line": phase, "frames": int(m.group(1)), "period_ms": float(m.group(2)), "fps": float(m.group(3)),
               "gpu_n": int(m.group(8)), "presentMode": int(m.group(16)), "tearingSupported": int(m.group(17))}
        for k, gi in zip(CPU, (4, 5, 6, 7)):
            rec[k + "_ms"] = float(m.group(gi))
        for k, gi in zip(GPU, (9, 10, 11, 12, 13, 14, 15)):
            rec[k + "_ms"] = float(m.group(gi))
        rec["gpu_cpu_bound_ms"] = round(rec["advance_ms"] + rec["submit_ms"] + rec["total_ms"], 3)
        out.append(rec)
    return out


def agg(xs: list[dict], keys: tuple[str, ...]) -> dict:
    d = {"count": len(xs), "fps_values": [round(x["fps"], 1) for x in xs], "fps_mean": round(sum(x["fps"] for x in xs) / max(1, len(xs)), 3)}
    for k in keys:
        v = [x[k + "_ms"] for x in xs]
        d[k] = {"mean": round(sum(v) / len(v), 3), "min": round(min(v), 3), "max": round(max(v), 3)}
    return d


def summarize(entries: list[dict]) -> dict:
    burning = [e for e in entries if e["phase_at_line"] == "Burning"]
    vol = [e for e in burning if e["fire_ms"] >= 4.0]
    tail = burning[-6:]
    return {"windows_all": len(entries), "burning_phase": agg(burning, GPU + CPU),
            "burning_volumetric_fire_ge_4ms": agg(vol, GPU + CPU),
            "burning_last6": agg(tail, GPU + CPU),
            "min_burning_fps": min([e["fps"] for e in burning], default=None),
            "fps_last_windows": [round(e["fps"], 1) for e in entries[-8:]],
            "entries": entries}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--log", action="append", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    res = {"note": "fps values parsed verbatim from profile-live lines; no windows dropped. burning_phase = heartbeat phase at end of window; volumetric = fire_ms>=4.0.", "logs": {}}
    for item in a.log:
        label, p = item.split("=", 1)
        path = Path(p)
        if not path.is_absolute():
            path = WS / path
        entries = parse(path)
        res["logs"][label] = {"path": str(path), **summarize(entries)}
        b, v, t = res["logs"][label]["burning_phase"], res["logs"][label]["burning_volumetric_fire_ge_4ms"], res["logs"][label]["burning_last6"]
        if b["count"]:
            print(f"{label:20s} Burning windows={b['count']} fps={b['fps_values']} mean={b['fps_mean']} | volumetric({v['count']}) mean={v['fps_mean']} fps={v['fps_values']} | fire mean {v['fire']['mean']}ms total {v['total']['mean']}ms | last6 mean={t['fps_mean']} {t['fps_values']}")
        else:
            print(f"{label:20s} no Burning-phase profile windows; all fps={[round(e['fps'],1) for e in entries]}")
    outp = Path(a.out)
    if not outp.is_absolute():
        outp = WS / outp
    outp.parent.mkdir(parents=True, exist_ok=True)
    outp.write_text(json.dumps(res, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
