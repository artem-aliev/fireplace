"""Measure contact-root grounding from real HDR fire dumps (Stage V, splitwood).

Inputs produced by the candidate exe with CF_STEPS=96/56, CF_TRACE=1,
FLAME_DEBUG_DUMP=<dir>, at --state burning --burn-time 5.0 1600x900:
  reports/stage5-final/steps-sweep/burning-bt5.0-cf{96,56}.log
  reports/stage5-final/steps-sweep/dump-burning-bt5.0-cf{96,56}/fire_1.bin

For every MAIN root (an actual Jolt contact point, not a satellite) this finds
the nearest emitting HDR fire pixel in the projected 1600x900 image, within 90 px.
It reports median / mean / max distance and fractions within 4/8/12 px.
Run: py -3.10 experiments/stage5-final/tools/contact_grounding.py
"""
from __future__ import annotations

import json
import math
import re
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
WS = ROOT.parents[1]
REPORT = WS / "reports" / "stage5-final"
SWEEP = REPORT / "steps-sweep"
OUT = REPORT / "artifacts" / "contact-grounding.json"
sys.path.insert(0, str(ROOT / "tools"))
from proj import Cam  # noqa: E402

HERO_CAM = dict(az=2.0, el=15.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=1.24, offx=174.8489, offy=-23.4069)
ROOT_RE = re.compile(
    r"fireroot\[(\d+)\] kind=(\d+) main=(\d+) a=(\d+) b=(\d+) "
    r"pos=\(([-\d.]+),([-\d.]+),([-\d.]+)\) W=([\d.]+) H=([\d.]+) hot=([\d.]+) I=([\d.]+) seed=([\d.]+)"
)
SUMMARY_RE = re.compile(r"fireroots total=(\d+) patches=(\d+) candidates=(\d+)")


def parse_roots(log_path: Path):
    txt = log_path.read_text(encoding="utf-8", errors="replace")
    roots = []
    for m in ROOT_RE.finditer(txt):
        g = m.groups()
        roots.append({"index": int(g[0]), "kind": int(g[1]), "main": int(g[2]) == 1, "a": int(g[3]), "b": int(g[4]),
                      "x": float(g[5]), "y": float(g[6]), "z": float(g[7]), "W": float(g[8]), "H": float(g[9]),
                      "hot": float(g[10]), "I": float(g[11]), "seed": float(g[12])})
    s = SUMMARY_RE.search(txt)
    return roots, ({"total": int(s.group(1)), "patches": int(s.group(2)), "candidates": int(s.group(3))} if s else {})


def load_dump(path: Path):
    raw = np.fromfile(path, dtype=np.uint8)
    w, h = [int(v) for v in np.frombuffer(raw[:8], dtype="<i4")]
    arr = np.frombuffer(raw[8:], dtype="<f2", count=w * h * 4).reshape(h, w, 4).astype(np.float32)
    return w, h, arr


def nearest(cam: Cam, roots, em: np.ndarray, thr: float, search: int = 90):
    ys, xs = np.nonzero(em > thr)
    out = []
    for r in roots:
        if not r["main"]:
            continue
        u, v = cam.project(r["x"], r["y"], r["z"])
        sel = (xs >= u - search) & (xs <= u + search) & (ys >= v - search) & (ys <= v + search)
        if not sel.any():
            out.append({"index": r["index"], "kind": r["kind"], "u": round(u, 2), "v": round(v, 2), "dist_px": None})
            continue
        dx = xs[sel].astype(np.float32) - u
        dy = ys[sel].astype(np.float32) - v
        out.append({"index": r["index"], "kind": r["kind"], "u": round(u, 2), "v": round(v, 2),
                    "dist_px": round(float(np.sqrt(dx * dx + dy * dy).min()), 3)})
    return out


def summarize(items):
    d = np.array([it["dist_px"] if it["dist_px"] is not None else np.inf for it in items], dtype=np.float64)
    fin = d[np.isfinite(d)]
    return {"n_main_roots": int(len(d)), "n_with_emission_within_90px": int(np.isfinite(d).sum()),
            "median_px": round(float(np.median(fin)), 3) if len(fin) else None,
            "mean_px": round(float(fin.mean()), 3) if len(fin) else None,
            "p75_px": round(float(np.percentile(fin, 75)), 3) if len(fin) else None,
            "max_px": round(float(fin.max()), 3) if len(fin) else None,
            "frac_le_4px": round(float((d <= 4.0).mean()), 4),
            "frac_le_8px": round(float((d <= 8.0).mean()), 4),
            "frac_le_12px": round(float((d <= 12.0).mean()), 4)}


def main() -> int:
    cam = Cam(**HERO_CAM)
    out = {"camera_hero": HERO_CAM, "burn_time": 5.0, "steps": {}}
    for steps in (96, 56):
        stem = f"burning-bt5.0-cf{steps}"
        lp, dp = SWEEP / (stem + ".log"), SWEEP / ("dump-" + stem) / "fire_1.bin"
        if not lp.exists() or not dp.exists():
            print("missing", lp, dp)
            continue
        roots, summary = parse_roots(lp)
        w, h, arr = load_dump(dp)
        em = arr[..., :3].max(axis=-1)
        entry = {"summary": summary, "packed_roots": len(roots), "hdr_size": [w, h],
                 "fire_hdr_nonzero_px": int((em > 0).sum()), "fire_hdr_max": round(float(em.max()), 4),
                 "thresholds": {}}
        for thr in (0.01, 0.02, 0.05):
            items = nearest(cam, roots, em, thr)
            visible = [it for it in items if it["dist_px"] is not None and it["dist_px"] <= 8.0]
            entry["thresholds"][str(thr)] = {"all_main": summarize(items), "visible_patch_count": len(visible),
                                             "visible_within_8px": summarize(visible), "per_root": items}
        out["steps"][str(steps)] = entry
        t = entry["thresholds"]["0.02"]["all_main"]
        v = entry["thresholds"]["0.02"]["visible_within_8px"]
        print(f"CF_STEPS={steps}: roots packed={len(roots)} main={t['n_main_roots']} | HDR max={entry['fire_hdr_max']} | thr .02 nearest emitting fire px all: median={t['median_px']} mean={t['mean_px']} <=4px={t['frac_le_4px']*100:.1f}% | visible={v['n_main_roots']}/{t['n_main_roots']}: median={v['median_px']} <=4px={v['frac_le_4px']*100:.1f}%")
    OUT.write_text(json.dumps(out, indent=2), encoding="utf-8")
    print("wrote", OUT)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
