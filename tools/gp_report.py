#!/usr/bin/env python3
"""stage7-final report: capture metrics, log-parsed per-log combustion state, sheets.

Usage (bundled python with Pillow + numpy):
  <python-with-pillow> experiments/stage7-final/tools/gp_report.py
  <python-with-pillow> experiments/stage7-final/tools/gp_report.py --captures-dir reports/stage7-final/captures-warp-800x450 \
      --logs-dir reports/stage7-final/logs/captures-warp-800x450 --out-dir reports/stage7-final/warp-800x450 --no-sheets
Reads reports/stage7-final/captures/*.png + logs/captures/*.log (+ determinism/)
and writes only under reports/stage7-final/.
"""
import argparse
import csv
import hashlib
import json
import os
import re
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

WS = Path(__file__).resolve().parents[3]
REP = WS / "reports" / "stage8-burnfix"
CAP = REP / "captures"
LOGS = REP / "logs" / "captures"

SCENE_ROI = (0, 72, 1600, 870)       # excludes HUD title strip and bottom hint bar
HEAP_ROI = (420, 560, 1180, 850)     # hearth pile region in the hero close-up

TIMELINE = [("burning-000", "0 s"), ("burning-060", "60 s"), ("burning-180", "180 s"),
            ("burning-360", "360 s"), ("burning-540", "540 s"), ("burned-600", "600 s (burned / consumed)")]
LATE = ["burned-600", "burned-780", "burned-960", "burned-1140"]


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def rgb(path):
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)


def luma(a):
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def image_metrics(path):
    a = rgb(path)
    y = luma(a)
    # ROIs are defined on the 1600x900 logical canvas; scale them for reduced
    # WARP captures (e.g. 800x450) so the same scene/heap regions are measured.
    H, W = a.shape[:2]
    sx, sy = W / 1600.0, H / 900.0
    x0, y0, x1, y1 = (int(round(v * sx)) if i % 2 == 0 else int(round(v * sy)) for i, v in enumerate(SCENE_ROI))
    s = a[y0:y1, x0:x1]
    ys = y[y0:y1, x0:x1]
    hx0, hy0, hx1, hy1 = (int(round(v * sx)) if i % 2 == 0 else int(round(v * sy)) for i, v in enumerate(HEAP_ROI))
    h = a[hy0:hy1, hx0:hx1]
    hy = y[hy0:hy1, hx0:hx1]
    cmax = s.max(axis=2)
    hmax = h.max(axis=2)
    hmin = h.min(axis=2)
    sat = (hmax - hmin) / np.maximum(hmax, 1.0)
    warm = (h[..., 0] > 78) & (h[..., 0] > h[..., 1] * 1.32) & (h[..., 1] > h[..., 2] * 1.12)
    pale = (hy > 135) & (sat < 0.26)
    dark = hy < 72
    bright_warm = (hy >= 150) & warm
    return {
        "width": int(a.shape[1]), "height": int(a.shape[0]),
        "scene_roi": {"y>=240_pixels": int((ys >= 240.0).sum()),
                      "any_channel>=254_pixels": int((cmax >= 254.0).sum()),
                      "max_luma": round(float(ys.max()), 2),
                      "max_channel": int(cmax.max())},
        "heap_roi": {"x0": hx0, "y0": hy0, "x1": hx1, "y1": hy1,
                     "mean_luma": round(float(hy.mean()), 2),
                     "p05_luma": round(float(np.percentile(hy, 5)), 2),
                     "p50_luma": round(float(np.percentile(hy, 50)), 2),
                     "p95_luma": round(float(np.percentile(hy, 95)), 2),
                     "dark_fraction_Y<72": round(float(dark.mean()), 4),
                     "warm_ember_fraction": round(float(warm.mean()), 4),
                     "bright_warm_fraction": round(float(bright_warm.mean()), 4),
                     "pale_ash_fraction": round(float(pale.mean()), 4)},
    }


RE_SUMMARY = re.compile(r"^capture\[(?P<label>[^\]]+)\]: burnClock=(?P<clock>[\d.]+) phase=(?P<phase>\w+) burning=(?P<burning>\d+) "
                        r"consumed=(?P<consumed>\d+) embers=(?P<embers>\d+) emberHeat=(?P<emberHeat>[\d.]+) fuelEnd=(?P<fuelEnd>[\d.]+) "
                        r"meanHeat=(?P<meanHeat>[\d.]+) meanBurn=(?P<meanBurn>[\d.]+) flames=(?P<flames>\d+) roots=(?P<roots>\d+)")
RE_THERMAL = re.compile(r"^\s*thermal id=(?P<id>\d+) heat=(?P<heat>[\d.]+) burn=(?P<burn>[\d.]+) weight=(?P<weight>[\d.]+) src=(?P<src>\d+) "
                        r"member=(?P<member>\d) consumed=(?P<consumed>\d) ember=(?P<ember>[\d.]+) clock=(?P<clock>[\d.]+) age=(?P<age>[\d.]+) "
                        r"born=(?P<born>[\d.]+) ashAge=(?P<ashAge>[\d.]+)")
RE_STATE = re.compile(r"^capture state: phase=(?P<phase>\w+).*?bt=(?P<bt>[\d.]+) heat=(?P<heat>[\d.]+) burn=(?P<burn>[\d.]+) flames=(?P<flames>\d+)")
RE_RAW = re.compile(r"raw D3D frame before HUD: fnv1a64=(?P<fnv>[0-9A-F]+)")
RE_ROOTS = re.compile(r"fireroots total=(\d+) patches=(\d+) candidates=(\d+)")


def parse_log(path):
    out = {"summaries": [], "thermal": [], "raw_fnv64": None, "roots": None}
    if not path.exists():
        return out
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = RE_SUMMARY.match(ln)
        if m:
            d = m.groupdict()
            out["summaries"].append({"label": d["label"], "burnClock": float(d["clock"]), "phase": d["phase"],
                                     "burning": int(d["burning"]), "consumed": int(d["consumed"]), "embers": int(d["embers"]),
                                     "emberHeat": float(d["emberHeat"]), "fuelEnd": float(d["fuelEnd"]),
                                     "meanHeat": float(d["meanHeat"]), "meanBurn": float(d["meanBurn"]),
                                     "flames": int(d["flames"]), "roots": int(d["roots"])})
            continue
        m = RE_THERMAL.match(ln)
        if m:
            d = m.groupdict()
            out["thermal"].append({"id": int(d["id"]), "heat": float(d["heat"]), "burn": float(d["burn"]), "weight": float(d["weight"]),
                                   "src": int(d["src"]), "member": int(d["member"]), "consumed": int(d["consumed"]),
                                   "ember": float(d["ember"]), "clock": float(d["clock"]), "age": float(d["age"]),
                                   "born": float(d["born"]), "ashAge": float(d["ashAge"])})
            continue
        m = RE_RAW.search(ln)
        if m:
            out["raw_fnv64"] = m.group("fnv"); continue
        m = RE_ROOTS.search(ln)
        if m:
            out["roots"] = int(m.group(1)); continue
        m = RE_STATE.match(ln)
        if m:
            out["state"] = m.groupdict()
    return out


def font(sz, bold=False):
    for name in (["arialbd.ttf", "segoeuib.ttf"] if bold else ["arial.ttf", "segoeui.ttf"]):
        p = os.path.join(r"C:\Windows\Fonts", name)
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, sz)
            except Exception:
                pass
    return ImageFont.load_default()


def sheet(items, out_path, cols, tile=(800, 450), title="", label_h=54):
    tw, th = tile
    rows = (len(items) + cols - 1) // cols
    top = 64 if title else 0
    W = cols * tw
    H = top + rows * (th + label_h)
    canvas = Image.new("RGB", (W, H), (16, 13, 11))
    d = ImageDraw.Draw(canvas)
    if title:
        d.text((18, 16), title, font=font(30, True), fill=(244, 225, 198))
    for i, (path, cap) in enumerate(items):
        r, c = divmod(i, cols)
        x, y = c * tw, top + r * (th + label_h)
        im = Image.open(path).convert("RGB").resize(tile, Image.LANCZOS)
        canvas.paste(im, (x, y))
        d.rectangle([x, y + th, x + tw - 1, y + th + label_h - 1], fill=(24, 19, 16))
        d.text((x + 12, y + th + 11), cap, font=font(24, False), fill=(243, 218, 184))
    canvas.save(out_path)


def main():
    global CAP, LOGS, REP
    ap = argparse.ArgumentParser()
    ap.add_argument("--captures-dir", default=str(CAP))
    ap.add_argument("--logs-dir", default=str(LOGS))
    ap.add_argument("--out-dir", default=str(REP))
    ap.add_argument("--no-sheets", action="store_true")
    args = ap.parse_args()
    CAP = Path(args.captures_dir).resolve()
    LOGS = Path(args.logs_dir).resolve()
    REP = Path(args.out_dir).resolve()
    REP.mkdir(parents=True, exist_ok=True)
    (REP / "crops").mkdir(exist_ok=True)
    manifest = json.loads((CAP / "capture-manifest.json").read_text())
    names = [r["name"] for r in manifest["records"]]
    frames, rows, perlog = {}, [], []
    for name in names:
        p = CAP / f"{name}.png"
        if not p.exists():
            raise SystemExit(f"missing capture {p}")
        m = image_metrics(p)
        lg = parse_log(LOGS / f"{name}.log")
        fin = lg["summaries"][-1] if lg["summaries"] else {}
        frames[name] = {"png": str(p), "sha256": sha(p), "bytes": p.stat().st_size, **m, "log": lg}
        rows.append({"name": name, **{k: m["scene_roi"][k] for k in m["scene_roi"]},
                     **{k: m["heap_roi"][k] for k in ("mean_luma", "p05_luma", "p50_luma", "p95_luma", "warm_ember_fraction",
                                                      "bright_warm_fraction", "pale_ash_fraction")},
                     "burnClock": fin.get("burnClock"), "phase": fin.get("phase"), "burning": fin.get("burning"),
                     "consumed": fin.get("consumed"), "emberHeat": fin.get("emberHeat"), "flames": fin.get("flames"),
                     "roots": fin.get("roots"), "raw_fnv64": lg.get("raw_fnv64")})
        for th in lg["thermal"]:
            perlog.append({"frame": name, "burnClock": fin.get("burnClock"), **th})

    det = {}
    ddir = REP / "determinism"
    if ddir.exists():
        for rep in sorted(ddir.glob("*.png")):
            nm = rep.stem.replace("-repeat", "")
            base = CAP / f"{nm}.png"
            if base.exists():
                a = np.asarray(Image.open(rep).convert("RGB"), dtype=np.int16)
                b = np.asarray(Image.open(base).convert("RGB"), dtype=np.int16)
                d = np.abs(a - b)
                det[nm] = {"repeat_sha256": sha(rep), "capture_sha256": sha(base),
                           "byte_identical": rep.read_bytes() == base.read_bytes(),
                           "pixels_differing": int((d.max(axis=2) > 0).sum()), "max_abs_diff": int(d.max())}

    with open(REP / "metrics.json", "w", encoding="utf-8") as f:
        json.dump({"manifest": manifest, "frames": frames, "determinism": det,
                   "roi_definitions": {"scene_roi_excludes_HUD": SCENE_ROI, "heap_roi": HEAP_ROI}}, f, indent=2)
    with open(REP / "metrics.csv", "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader(); w.writerows(rows)
    with open(REP / "per-log-state.csv", "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=list(perlog[0].keys()))
        w.writeheader(); w.writerows(perlog)

    have = lambda n: (not args.no_sheets) and (CAP / f"{n}.png").exists()
    tl = [(CAP / f"{n}.png", f"{cap}   ·   {frames[n]['log']['summaries'][-1]['burnClock']:.2f} s clock · {frames[n]['log']['summaries'][-1]['phase']}"
           if frames[n]['log']['summaries'] else f"{cap}   ·   {n}")
          for n, cap in TIMELINE if have(n)]
    if len(tl) == 6:
        sheet(tl, REP / "sheet_timeline_3x2.png", 3, tile=(800, 450),
              title="Firelight stage7-final · original batch · core per-log burn clock · 1600×900 (shown 800×450)")
        sheet(tl, REP / "sheet_timeline_strip.png", 6, tile=(640, 360), label_h=42,
              title="Firelight stage7-final · 0 → 60 → 180 → 360 → 540 → 600 s (burn from the per-log burnClock, not burnTime/600)")
    trans = [("burning-540", "540 s · burning · last flames, heap settling"),
             ("burned-600", "600 s · BurnedOut · original six consumed (burn=1, fire=0)"),
             ("refuel-620", "620 s · refueled at 540 s · old six coals + fresh log (burn≈0.17) + flames"),
             ("rekindle-630", "630 s · rekindled on hot embers · new log burn≈0.064 + old coals")]
    tr = [(CAP / f"{n}.png", cap) for n, cap in trans if have(n)]
    if len(tr) == 4:
        sheet(tr, REP / "sheet_refuel_rekindle_2x2.png", 2, tile=(800, 450),
              title="Firelight stage7-final · asymmetric per-log consumption · HUD counts from stage7-core")
    late = [(n, c) for n, c in zip(LATE, ["after burnout (emberHeat≈1.0)", "+180 s cooling (emberHeat≈0.37)",
                                         "+360 s cooling (emberHeat≈0.14)", "+540 s cooling (emberHeat≈0.05)"]) if have(n)]
    if len(late) >= 2:
        caps = []
        for n, c in late:
            fin = frames[n]["log"]["summaries"][-1]
            caps.append((CAP / f"{n}.png", f"{c}   ·   emberHeat={fin['emberHeat']:.3f}"))
        sheet(caps, REP / "sheet_late_coals_heat.png", 2, tile=(800, 450),
              title="Firelight stage7-final · ember glow driven by residual emberHeat (bodyFuel.w), not by burn=1")

    for name in names:
        if have(name):
            im = Image.open(CAP / f"{name}.png").convert("RGB")
            im.crop(HEAP_ROI).save(REP / "crops" / f"heap_{name}.png")

    print(json.dumps({"frames": len(frames), "determinism": det}, ensure_ascii=False, default=str))


if __name__ == "__main__":
    main()
