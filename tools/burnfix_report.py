#!/usr/bin/env python3
"""stage8-burnfix report: parse deterministic capture logs + images.

Reads reports/stage8-burnfix/captures/<name>.png and
reports/stage8-burnfix/logs/captures/<name>.log and writes (only under the
stage8-burnfix reports tree) summary.json, timeline sheets and a text table.

Usage (needs Pillow + numpy; use the bundled runtime python):
  <bundled-python> experiments/stage8-burnfix/tools/burnfix_report.py [--prefix burning-sweep]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import re
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

WS = Path(__file__).resolve().parents[3]
REP = WS / "reports" / "stage8-burnfix"

BURN_TIMELINE = [
    ("burning-000", "0 s  burn 0.00"),
    ("burning-070", "70 s"),
    ("burning-143", "143 s  oldest burn ~0.30"),
    ("burning-220", "220 s"),
    ("burning-304", "304 s  oldest burn ~0.60"),
    ("burning-365", "365 s"),
    ("burning-426", "426 s  oldest burn ~0.80"),
    ("burning-480", "480 s"),
    ("burning-540", "540 s  oldest burn ~0.95"),
    ("burned-600", "~600 s  oldest burn 1.00 (lumps)"),
    ("refuel-620", "620 s  refuel@540"),
    ("rekindle-630", "630 s  rekindle"),
]
MULTI_TIMELINE = [
    ("multi-143", "143 s  +1 refuel (7 live logs)"),
    ("multi-304", "304 s  +2 refuels (8 live logs)"),
    ("multi-426", "426 s  +4 refuels (10 live logs)"),
    ("multi-540", "540 s  +5 refuels (11 live logs)"),
    ("multi-600", "600 s  +5 refuels (11 live logs, just before the original batch consumes)"),
]
HEAP_ROI_1600 = (330, 520, 1270, 880)     # logical 1600x900 pixels around the hearth bed


def sha(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_log(path: Path) -> dict:
    out = {"deform": {}, "thermal": {}, "support": {}, "roots": None, "flames": None,
           "state": None, "rawHash": None, "refuel": [], "origBurn": {}, "png": None}
    if not path.exists():
        return out
    txt = path.read_text(errors="replace")
    for ln in txt.splitlines():
        m = re.match(r"\s*deform id=(\d+) appliedBurn=([\d.]+) axial=([\d.]+) radial=([\d.]+) mass=([\d.]+) volume=([\d.]+) boundsOk=(\d+) min=\(([^)]+)\) max=\(([^)]+)\)", ln)
        if m:
            i = int(m.group(1))
            out["deform"][i] = {
                "appliedBurn": float(m.group(2)), "axial": float(m.group(3)), "radial": float(m.group(4)),
                "mass": float(m.group(5)), "volume": float(m.group(6)), "boundsOk": m.group(7) == "1",
                "min": [float(v) for v in m.group(8).split(",")], "max": [float(v) for v in m.group(9).split(",")],
            }
            continue
        m = re.match(r"\s*thermal id=(\d+) heat=([\d.]+) burn=([\d.]+) weight=([\d.]+) src=(\d+) member=(\d) consumed=(\d) ember=([\d.]+) clock=([\d.]+) age=([\d.]+) born=([-\d.]+)", ln)
        if m:
            i = int(m.group(1))
            out["thermal"][i] = {"heat": float(m.group(2)), "burn": float(m.group(3)), "weight": float(m.group(4)),
                                 "src": int(m.group(5)), "member": m.group(6) == "1", "consumed": m.group(7) == "1",
                                 "ember": float(m.group(8)), "clock": float(m.group(9)), "born": float(m.group(11))}
            continue
        m = re.match(r"\s*support id=(\d+) patches=(\d+)(.*)", ln)
        if m:
            i = int(m.group(1))
            items = []
            for q in re.finditer(r"\[other=(\d+) w=([\d.]+) p=\(([^)]+)\)\]", m.group(3)):
                items.append({"other": int(q.group(1)), "w": float(q.group(2)), "p": [float(v) for v in q.group(3).split(",")]})
            out["support"][i] = items
            continue
        m = re.search(r"fireroots total=(\d+)", ln)
        if m:
            out["roots"] = int(m.group(1))
        m = re.search(r"raw D3D frame before HUD: fnv1a64=([0-9A-F]+)", ln)
        if m:
            out["rawHash"] = m.group(1)
        m = re.search(r"capture state: phase=(\w+).*bt=([\d.]+).*flames=(\d+)", ln)
        if m:
            out["state"] = {"phase": m.group(1), "bt": float(m.group(2)), "flames": int(m.group(3))}
        if ln.startswith("capture[refuelmulti"):
            out["refuel"].append(ln.strip())
    return out


def img_metrics(path: Path) -> dict:
    im = Image.open(path).convert("RGB")
    a = np.asarray(im, dtype=np.float32)
    H, W = a.shape[:2]
    sx, sy = W / 1600.0, H / 900.0
    x0, y0, x1, y1 = (int(HEAP_ROI_1600[0] * sx), int(HEAP_ROI_1600[1] * sy), int(HEAP_ROI_1600[2] * sx), int(HEAP_ROI_1600[3] * sy))
    roi = a[y0:y1, x0:x1]
    luma = roi @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
    fire = (roi[..., 0] > 200) & (roi[..., 0] > roi[..., 1] * 1.12) & (roi[..., 1] > 80)
    return {"width": W, "height": H, "heap_roi": [x0, y0, x1, y1],
            "heap_luma_mean": round(float(luma.mean()), 3),
            "fire_pixels_in_heap_roi": int(fire.sum()),
            "heap_std": round(float(luma.std()), 3)}


def crop(im: Image.Image, roi=HEAP_ROI_1600) -> Image.Image:
    W, H = im.size
    sx, sy = W / 1600.0, H / 900.0
    return im.crop((int(roi[0] * sx), int(roi[1] * sy), int(roi[2] * sx), int(roi[3] * sy)))


def make_sheet(entries: list[tuple[str, str]], capdir: Path, out: Path, cols: int, cell_w: int, title: str, roi=None):
    font = ImageFont.load_default()
    cells = []
    for name, label in entries:
        png = capdir / (name + ".png")
        if not png.exists():
            continue
        im = Image.open(png).convert("RGB")
        if roi is not None:
            im = crop(im, roi)
        w, h = im.size
        im = im.resize((cell_w, int(round(cell_w * h / w))), Image.LANCZOS)
        cells.append((im, label))
    if not cells:
        return False
    cell_h = max(im.size[1] for im, _ in cells)
    label_h = 22
    rows = math.ceil(len(cells) / cols)
    pad = 8
    W = cols * cell_w + (cols + 1) * pad
    H = 30 + rows * (cell_h + label_h + pad) + pad
    sheet = Image.new("RGB", (W, H), (18, 16, 14))
    d = ImageDraw.Draw(sheet)
    d.text((pad, 8), title, fill=(235, 225, 205), font=font)
    for k, (im, label) in enumerate(cells):
        r, c = divmod(k, cols)
        x = pad + c * (cell_w + pad)
        y = 30 + r * (cell_h + label_h + pad)
        sheet.paste(im, (x, y))
        d.text((x + 2, y + cell_h + 4), label, fill=(225, 215, 195), font=font)
    sheet.save(out)
    return True


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--captures-dir", default=str(REP / "captures"))
    ap.add_argument("--logs-dir", default=str(REP / "logs" / "captures"))
    ap.add_argument("--out-dir", default=str(REP / "captures"))
    ap.add_argument("--prefix", default="burnfix")
    args = ap.parse_args()
    cap, logs, outd = Path(args.captures_dir), Path(args.logs_dir), Path(args.out_dir)
    outd.mkdir(parents=True, exist_ok=True)
    names = [n for n, _ in BURN_TIMELINE] + [n for n, _ in MULTI_TIMELINE]
    names += [p.stem for p in sorted(cap.glob("*.png"))]
    seen = set()
    summary = {"captures": {}, "prefix": args.prefix}
    for name in names:
        if name in seen:
            continue
        seen.add(name)
        png = cap / (name + ".png")
        if not png.exists():
            continue
        lg = logs / (name + ".log")
        rec = parse_log(lg)
        rec["png"] = str(png)
        rec["png_sha256"] = sha(png)
        rec["png_bytes"] = png.stat().st_size
        rec["image"] = img_metrics(png)
        d = rec["deform"]
        if d:
            oldest = [d[i] for i in d if d[i]["appliedBurn"] > 0.0]
            rec["deformSummary"] = {
                "count": len(d),
                "appliedBurnMin": min(x["appliedBurn"] for x in d.values()),
                "appliedBurnMax": max(x["appliedBurn"] for x in d.values()),
                "radialMin": min(x["radial"] for x in d.values()),
                "radialMax": max(x["radial"] for x in d.values()),
                "axialMin": min(x["axial"] for x in d.values()),
                "axialMax": max(x["axial"] for x in d.values()),
                "massKgSum": round(sum(x["mass"] for x in d.values()), 5),
                "volumeM3Sum": round(sum(x["volume"] for x in d.values()), 7),
                "boundsOkAll": all(x["boundsOk"] for x in d.values()),
            }
        summary["captures"][name] = rec

    # ---- timeline sheet (full frames, 4 columns) ----
    burn_entries = [(n, l) for n, l in BURN_TIMELINE if (cap / (n + ".png")).exists()]
    if burn_entries:
        make_sheet(burn_entries, cap, outd / f"{args.prefix}-timeline-sheet.png", 3, 520,
                   "Firelight VIII REKINDLE - deterministic hardware timeline, collider-synchronized shrink (1600x900, shown 520 px)")
        make_sheet(burn_entries, cap, outd / f"{args.prefix}-heap-crops.png", 3, 520,
                   "Hearth ROI 330..1270 x 520..880: geometry change of the SAME logs over the burn (downscaled)", HEAP_ROI_1600)
    multi_entries = [(n, l) for n, l in MULTI_TIMELINE if (cap / (n + ".png")).exists()]
    if multi_entries:
        make_sheet(multi_entries, cap, outd / f"{args.prefix}-multi-refuel-sheet.png", 2, 640,
                   "Multiple refuels during one burn: 1 spare at 120/220/320/420/520 s; 6 original + up to 5 refueled logs")
        make_sheet(multi_entries, cap, outd / f"{args.prefix}-multi-refuel-heap-crops.png", 2, 640,
                   "Multiple refuels - hearth ROI crops", HEAP_ROI_1600)

    # ---- image difference chain over the burn timeline (geometry verification) ----
    diffs = {}
    prev = None
    for n, _ in burn_entries:
        a = np.asarray(Image.open(cap / (n + ".png")).convert("RGB"), dtype=np.float32)
        x0, y0, x1, y1 = HEAP_ROI_1600
        a = a[y0:y1, x0:x1]
        if prev is not None:
            d = np.abs(a - prev).mean(axis=2)
            diffs[n] = {"mean_abs_diff_heap_roi": round(float(d.mean()), 3),
                        "frac_pixels_changed_gt16": round(float((d > 16).mean()), 4)}
        prev = a
    summary["timelineImageDiffs"] = diffs

    (outd / f"{args.prefix}-summary.json").write_text(json.dumps(summary, indent=1) + "\n", encoding="utf-8")

    # ---- text table ----
    lines = []
    lines.append(f"{'capture':<14} {'phase':<10} {'bt':>8} {'deformed':>8} {'oldBurn[min,max]':>22} {'ax[min,max]':>17} {'rad[min,max]':>17} {'roots':>5} {'flames':>6} {'png_sha256':<16}")
    for n, _ in BURN_TIMELINE + MULTI_TIMELINE:
        r = summary["captures"].get(n)
        if not r:
            continue
        ds = r.get("deformSummary")
        st = r.get("state") or {}
        if ds:
            lo = min(v["appliedBurn"] for v in r["deform"].values())
            hi = max(v["appliedBurn"] for v in r["deform"].values())
            lines.append(f"{n:<14} {st.get('phase',''):<10} {st.get('bt',0):>8.2f} {ds['count']:>8} {lo:>10.3f},{hi:>8.3f} {ds['axialMin']:>8.3f},{ds['axialMax']:>7.3f} {ds['radialMin']:>8.3f},{ds['radialMax']:>7.3f} {str(r.get('roots')):>5} {str(st.get('flames','')):>6} {r['png_sha256'][:16]:<16}")
        else:
            lines.append(f"{n:<14} {st.get('phase',''):<10} {st.get('bt',0):>8.2f} {'-':>8}")
    (outd / f"{args.prefix}-table.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines))
    print("wrote", outd / f"{args.prefix}-summary.json")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
