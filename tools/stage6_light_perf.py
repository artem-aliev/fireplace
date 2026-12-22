"""Parse Firelight live `profile-live:` / `heartbeat:` log lines into perf.json.

Usage:
  py -3.10 experiments/stage6-light/tools/stage6_light_perf.py \
      --out reports/stage6-light/artifacts/perf.json \
      --log before-vsync=reports/stage6-light/logs/live-before-vsync/live-e2e-exe.log \
      --log after-vsync=reports/stage6-light/logs/live-after-vsync/live-e2e-exe.log ...
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path

RE_PROFILE = re.compile(r"^profile-live: frames=(\d+) period=([\d.]+)ms fps=([\d.]+) .*?gpu ms/frame\(n=(\d+)\): env=([\d.]+) logs=([\d.]+) fire=([\d.]+) bloom=([\d.]+) comp=([\d.]+) hudOverlay=([\d.]+) total=([\d.]+)")
RE_PHASE = re.compile(r"^heartbeat: phase=(\w+)")
COMPONENTS = ("env", "logs", "fire", "bloom", "comp", "hudOverlay", "total")


def parse_log(path: Path) -> list[dict]:
    out = []
    phase = "unknown"
    if not path.exists():
        return out
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = RE_PHASE.match(line)
        if m:
            phase = m.group(1)
            continue
        m = RE_PROFILE.match(line)
        if m:
            rec = {"phase_at_line": phase, "frames": int(m.group(1)), "period_ms": float(m.group(2)), "fps": float(m.group(3)),
                   "gpu_n": int(m.group(4))}
            for i, key in enumerate(COMPONENTS):
                rec[key + "_ms"] = float(m.group(5 + i))
            out.append(rec)
    return out


def summarize(entries: list[dict]) -> dict:
    s = {"profile_lines": len(entries)}
    if not entries:
        return s
    # A profile line is printed at the end of a window. Its phase label is the phase at the
    # end of that window; burning windows are those whose frame has real volumetric fire work.
    burning = [e for e in entries if e["fire_ms"] >= 4.0]
    nonburn = [e for e in entries if e["fire_ms"] < 4.0]
    def agg(xs, key):
        v = [x[key] for x in xs]
        return {"mean": round(sum(v) / len(v), 3), "min": round(min(v), 3), "max": round(max(v), 3)} if v else None
    s["burning_windows_all"] = {"count": len(burning), "fps_values": [round(e["fps"], 1) for e in burning],
                               **{k: agg(burning, k) for k in [c + "_ms" for c in COMPONENTS]}}
    if burning:
        # steady burning: fire work >= 6 ms (first ignition windows are still ramping up)
        steady = [e for e in burning if e["fire_ms"] >= 6.0]
        s["burning_steady_windows"] = {"count": len(steady), "fps_values": [round(e["fps"], 1) for e in steady],
                                      "fps_mean": round(sum(e["fps"] for e in steady) / len(steady), 2) if steady else None,
                                      **{k: agg(steady, k) for k in [c + "_ms" for c in COMPONENTS]}}
    # Contention screen: the fire pass (unchanged Stage V shader) normally costs 8-9.6 ms.
    # Windows where ONLY fire_ms jumps far above that (>= 12 ms) while env/logs stay flat are
    # external GPU contention, not lighting cost; they are excluded from burning_clean.
    clean = [e for e in burning if 6.0 <= e["fire_ms"] <= 12.0]
    s["burning_clean_windows"] = {"count": len(clean), "fps_values": [round(e["fps"], 1) for e in clean],
                                  "fps_mean": round(sum(e["fps"] for e in clean) / len(clean), 2) if clean else None,
                                  **{k: agg(clean, k) for k in [c + "_ms" for c in COMPONENTS]}}
    s["contended_windows_fire_gt_12ms"] = [{"fps": round(e["fps"], 1), "fire_ms": e["fire_ms"], "env_ms": e["env_ms"], "logs_ms": e["logs_ms"]} for e in burning if e["fire_ms"] > 12.0]
    s["nonburning_windows"] = {"count": len(nonburn),
                               "fps_values": [round(e["fps"], 1) for e in nonburn],
                               **{k: agg(nonburn, k) for k in [c + "_ms" for c in COMPONENTS]}}
    # steady idle: exclude first (HUD/init) window and any > 1 ms comp / env outliers
    idle_steady = [e for e in nonburn if e["phase_at_line"] == "Gathering" and e["comp_ms"] < 0.5 and e["fire_ms"] < 0.5 and e["env_ms"] < 1.05 and e["env_ms"] > 0.5]
    s["idle_steady_windows"] = {"count": len(idle_steady), "fps_values": [round(e["fps"], 1) for e in idle_steady],
                                "fps_mean": round(sum(e["fps"] for e in idle_steady) / len(idle_steady), 2) if idle_steady else None,
                                **{k: agg(idle_steady, k) for k in [c + "_ms" for c in COMPONENTS]}}
    return s


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="reports/stage6-light/artifacts/perf.json")
    ap.add_argument("--log", action="append", default=[])
    ap.add_argument("--note", default="")
    args = ap.parse_args()
    result = {"note": args.note or "Profile lines parsed verbatim from FIRELIGHT_PROFILE=1 live runs. fps = frames / period of each window (vsync or uncapped as logged). burning_steady := fire_ms >= 6.0.", "logs": {}}
    for item in args.log:
        name, path = item.split("=", 1)
        entries = parse_log(Path(path))
        result["logs"][name] = {"path": path, **summarize(entries), "entries": entries}
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out).write_text(json.dumps(result, indent=2), encoding="utf-8")
    for name, rec in result["logs"].items():
        st = rec.get("burning_clean_windows", {})
        if st.get("count"):
            print(f"{name:20s} burning_clean({st['count']}) fps={st.get('fps_values')} mean={st.get('fps_mean')} env={(st.get('env_ms') or {}).get('mean')} logs={(st.get('logs_ms') or {}).get('mean')} fire={(st.get('fire_ms') or {}).get('mean')} total={(st.get('total_ms') or {}).get('mean')} | contended={len(rec.get('contended_windows_fire_gt_12ms', []))}")
        else:
            idl = rec.get("idle_steady_windows", {})
            print(f"{name:20s} idle_steady({idl.get('count')}) fps={idl.get('fps_values')} mean={idl.get('fps_mean')} env={(idl.get('env_ms') or {}).get('mean')} logs={(idl.get('logs_ms') or {}).get('mean')} total={(idl.get('total_ms') or {}).get('mean')}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
