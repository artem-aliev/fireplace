"""Summarize Firelight hi-res adaptive live logs (FIRELIGHT_PROFILE=1).

Parses every `profile-live:` line together with the phase of the latest
`heartbeat: phase=...` and the optional `| render=WxH scale=S adaptive=A` tail
(stage12-4k build).  Prints a compact table and writes the parsed windows +
policy/scale-change events to JSON.  No window is discarded.

Usage:
  py -3.12 tools/perf_scale_summary.py --log label=path [--log ...] --out out.json
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path

RE_PHASE = re.compile(r"^heartbeat: phase=(\w+)")
RE_PROFILE = re.compile(
    r"^profile-live: frames=(\d+) period=([\d.]+)ms fps=([\d.]+) .*?"
    r"advance=([\d.]+) submit\(noPresent\)=([\d.]+) presentWait=([\d.]+) loop=([\d.]+) .*?"
    r"gpu ms/frame\(n=(\d+)\): env=([\d.]+) logs=([\d.]+) fire=([\d.]+) bloom=([\d.]+) comp=([\d.]+) hudOverlay=([\d.]+) total=([\d.]+) .*?"
    r"presentMode=(\d+) tearingSupported=(\d+)(?:\s*\|\s*render=(\d+)x(\d+) scale=([\d.]+) adaptive=(\d))?")
GPU = ("env", "logs", "fire", "bloom", "comp", "hudOverlay", "total")
CPU = ("advance", "submit", "presentWait", "loop")


def parse(path: Path) -> dict:
    windows, events = [], []
    phase = "unknown"
    if not path.exists():
        return {"windows": [], "events": [], "error": "missing log"}
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = RE_PHASE.match(ln)
        if m:
            phase = m.group(1)
            continue
        if ln.startswith("render scale:") or ln.startswith("render resolution policy:") or ln.startswith("renderer ready:"):
            events.append(ln)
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
        if m.group(18):
            rec["render_w"] = int(m.group(18)); rec["render_h"] = int(m.group(19))
            rec["scale"] = float(m.group(20)); rec["adaptive"] = int(m.group(21))
        windows.append(rec)
    return {"windows": windows, "events": events}


def agg(ws: list[dict]) -> dict:
    if not ws:
        return {"count": 0}
    d = {"count": len(ws), "fps_values": [round(w["fps"], 1) for w in ws],
         "fps_mean": round(sum(w["fps"] for w in ws) / len(ws), 2),
         "fps_min": round(min(w["fps"] for w in ws), 1), "fps_max": round(max(w["fps"] for w in ws), 1),
         "below_59": sum(1 for w in ws if w["fps"] < 59.0)}
    for k in GPU:
        v = [w[k + "_ms"] for w in ws]
        d[k + "_ms"] = {"mean": round(sum(v) / len(v), 3), "min": round(min(v), 3), "max": round(max(v), 3)}
    scales = [w.get("scale") for w in ws if w.get("scale") is not None]
    if scales:
        d["scale"] = {"min": min(scales), "max": max(scales), "values": [round(s, 3) for s in scales]}
        d["scale_changes"] = sum(1 for a, b in zip(scales, scales[1:]) if abs(a - b) > 1e-6)
    return d


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--log", action="append", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    res = {"note": "fps/GPU values parsed verbatim from profile-live lines; no windows dropped. GPU ms are hardware timestamp averages over the 2 s windows.", "logs": {}}
    for item in a.log:
        label, p = item.split("=", 1)
        path = Path(p).resolve()
        parsed = parse(path)
        ws = parsed["windows"]
        phases: dict[str, list[dict]] = {}
        for w in ws:
            phases.setdefault(w["phase_at_line"], []).append(w)
        summary = {ph: agg(v) for ph, v in phases.items()}
        # steady windows exclude the first (launch/warm-up) window of the whole run
        steady = ws[1:]
        burning = [w for w in ws if w["phase_at_line"] == "Burning"]
        vol = [w for w in burning if w["fire_ms"] >= 4.0]
        out = {"path": str(path), "windows_all": len(ws), "by_phase": summary,
               "steady_all_except_first": agg(steady), "burning_phase": agg(burning),
               "burning_volumetric_fire_ge_4ms": agg(vol),
               "events": parsed["events"], "windows": ws}
        res["logs"][label] = out
        print(f"== {label}  windows={len(ws)}  scales={summary.get('Gathering', {}).get('scale', {}).get('values', [])[:3]}..")
        for ph, s in summary.items():
            if not s["count"]:
                continue
            print(f"  {ph:<14} n={s['count']:2d} fps mean={s['fps_mean']:.2f} min={s['fps_min']:.1f} below59={s['below_59']} "
                  f"gpu total mean={s['total_ms']['mean']:.2f} [{s['total_ms']['min']:.2f}..{s['total_ms']['max']:.2f}] "
                  f"env={s['env_ms']['mean']:.2f} logs={s['logs_ms']['mean']:.2f} fire={s['fire_ms']['mean']:.2f} "
                  f"comp={s['comp_ms']['mean']:.2f} hud={s['hudOverlay_ms']['mean']:.2f} scale={s.get('scale', {}).get('values', [])}")
        for e in parsed["events"]:
            print("  event:", e[:240])
    outp = Path(a.out)
    outp.parent.mkdir(parents=True, exist_ok=True)
    outp.write_text(json.dumps(res, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
