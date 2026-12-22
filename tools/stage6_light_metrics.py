"""Stage VI-light metrics (display-referred sRGB 8-bit PNGs; numpy + Pillow).

Measures, for the frozen Stage V frames ("before") and the stage6-light frames ("after"):
  * per-ROI mean/median/p10/p90/p99 luminance Y' = 0.2126 R + 0.7152 G + 0.0722 B;
  * warm chroma (mean R - mean B) in the same ROI;
  * local gradients: mean |grad Y'| (central differences), p95 |grad Y'| and the RMS of a
    9x9 high-pass (local contrast / glints);
  * full-frame clipping counts (Y' >= 235 / >= 240) and maxima;
  * GGX / sheen attribution via the no-spec ablation capture (after default vs after with
    FB_SPEC=0.0001, FB_SHEEN=0.0001 and same flux);
  * temporal flicker: ROI mean Y' over the 8 deterministic burn-time frames 4.80..5.15 s.

Usage:
  py -3.10 experiments/stage6-light/tools/stage6_light_metrics.py \
      --art reports/stage6-light/artifacts --out reports/stage6-light/artifacts/metrics.json
"""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image

try:
    from scipy.ndimage import uniform_filter
except Exception:  # pragma: no cover
    uniform_filter = None

# ROI boxes in 1600x900 logical pixels; scaled to the actual frame size.
ROIS = {
    "full_frame": (0, 0, 1600, 900),
    "backwall_upper": (470, 300, 1170, 420),
    "backwall_lower": (470, 430, 1170, 560),
    "left_reveal": (240, 340, 450, 680),
    "vault": (500, 228, 1100, 296),
    "hearth_front": (260, 705, 1090, 830),
    "logs": (530, 600, 1090, 770),
    "mantel_soffit": (160, 186, 1400, 222),
    "facade_left_control": (60, 250, 190, 640),
    "facade_above_control": (300, 92, 700, 140),
}


def load(path: Path) -> np.ndarray:
    return np.asarray(Image.open(path).convert("RGB")).astype(np.float32)


def lum(rgb: np.ndarray) -> np.ndarray:
    return 0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]


def box_blur(a: np.ndarray, size: int) -> np.ndarray:
    if uniform_filter is not None:
        return uniform_filter(a, size=size, mode="nearest")
    # separable box blur fallback (cumsum)
    r = size // 2
    out = a.astype(np.float64)
    for ax in (0, 1):
        p = np.pad(out, [(r, r) if i == ax else (0, 0) for i in range(2)], mode="edge")
        c = np.cumsum(p, axis=ax)
        c = np.concatenate([np.zeros_like(np.take(c, [0], axis=ax)), c], axis=ax)
        hi = np.take(c, range(size, c.shape[ax]), axis=ax)
        lo = np.take(c, range(0, c.shape[ax] - size), axis=ax)
        out = (hi - lo) / size
    return out.astype(np.float32)


def roi_metrics(rgb: np.ndarray, box: tuple[int, int, int, int]) -> dict:
    h, w = rgb.shape[:2]
    sx, sy = w / 1600.0, h / 900.0
    x0, y0, x1, y1 = [int(round(v * (sx if i % 2 == 0 else sy))) for i, v in enumerate(box)]
    sub = rgb[y0:y1, x0:x1]
    y = lum(sub)
    gy, gx = np.gradient(y)
    gm = np.sqrt(gx * gx + gy * gy)
    hp = y - box_blur(y, 9)
    return {
        "box_px": [x0, y0, x1, y1],
        "meanY": round(float(y.mean()), 3),
        "medianY": round(float(np.median(y)), 3),
        "p10Y": round(float(np.percentile(y, 10)), 3),
        "p90Y": round(float(np.percentile(y, 90)), 3),
        "p99Y": round(float(np.percentile(y, 99)), 3),
        "stdY": round(float(y.std()), 3),
        "meanR": round(float(sub[..., 0].mean()), 3),
        "meanG": round(float(sub[..., 1].mean()), 3),
        "meanB": round(float(sub[..., 2].mean()), 3),
        "warm_R_minus_B": round(float(sub[..., 0].mean() - sub[..., 2].mean()), 3),
        "grad_mean": round(float(gm.mean()), 4),
        "grad_p95": round(float(np.percentile(gm, 95)), 4),
        "highpass_rms": round(float(np.sqrt((hp * hp).mean())), 4),
        "highpass_p99": round(float(np.percentile(np.abs(hp), 99)), 4),
    }


def compare(before_path: Path, after_path: Path) -> dict:
    b, a = load(before_path), load(after_path)
    out = {"before_png": before_path.name, "after_png": after_path.name, "size": [int(b.shape[1]), int(b.shape[0])],
           "rois": {}}
    for name, box in ROIS.items():
        mb, ma = roi_metrics(b, box), roi_metrics(a, box)
        d = {k: round(ma[k] - mb[k], 3) for k in ma if isinstance(ma[k], (int, float))}
        rel = {k: round(100.0 * (ma[k] - mb[k]) / max(mb[k], 1e-6), 2)
               for k in ("meanY", "grad_mean", "grad_p95", "highpass_rms", "warm_R_minus_B")}
        out["rois"][name] = {"before": mb, "after": ma, "delta": d, "pct_change": rel}
    yb, ya = lum(b), lum(a)
    out["full_frame_clipping"] = {
        "before_Y_ge_240": int((yb >= 240).sum()), "after_Y_ge_240": int((ya >= 240).sum()),
        "before_Y_ge_235": int((yb >= 235).sum()), "after_Y_ge_235": int((ya >= 235).sum()),
        "before_maxY": round(float(yb.max()), 3), "after_maxY": round(float(ya.max()), 3),
        "before_meanY": round(float(yb.mean()), 3), "after_meanY": round(float(ya.mean()), 3),
    }
    d = np.abs(a - b).max(axis=2)
    y0 = int(round(140 * b.shape[0] / 900))
    out["whole_image"] = {
        "mean_abs_diff_255": round(float(np.abs(a - b).mean()), 3),
        "max_abs_diff_255": round(float(np.abs(a - b).max()), 2),
        "pixels_changed_gt2": int((d > 2).sum()), "pixels_total": int(d.size),
        "pixels_changed_gt2_pct": round(100.0 * float((d > 2).mean()), 2),
        "meanY_change_below_HUD_band": round(float((ya[y0:] - yb[y0:]).mean()), 3),
        "clipped_pixels_before_in_firebox": int(((yb >= 240) & (np.indices(yb.shape)[1] > 200) & (np.indices(yb.shape)[1] < 1400) & (np.indices(yb.shape)[0] > 200) & (np.indices(yb.shape)[0] < 840)).sum()),
        "clipped_pixels_after_in_firebox": int(((ya >= 240) & (np.indices(ya.shape)[1] > 200) & (np.indices(ya.shape)[1] < 1400) & (np.indices(ya.shape)[0] > 200) & (np.indices(ya.shape)[0] < 840)).sum()),
    }
    return out


def ablation(default_png: Path, nospec_png: Path, speconly_png: Path | None) -> dict:
    d, n = load(default_png), load(nospec_png)
    out = {"default_png": default_png.name, "nospec_png": nospec_png.name, "rois": {}}
    for name, box in ROIS.items():
        md, mn = roi_metrics(d, box), roi_metrics(n, box)
        out["rois"][name] = {
            "default_meanY": md["meanY"], "nospec_meanY": mn["meanY"], "delta_meanY": round(md["meanY"] - mn["meanY"], 3),
            "default_highpass_rms": md["highpass_rms"], "nospec_highpass_rms": mn["highpass_rms"],
            "delta_highpass_rms": round(md["highpass_rms"] - mn["highpass_rms"], 4),
            "default_grad_p95": md["grad_p95"], "nospec_grad_p95": mn["grad_p95"],
            "delta_grad_p95": round(md["grad_p95"] - mn["grad_p95"], 4),
        }
    if speconly_png is not None and speconly_png.exists():
        s = load(speconly_png)
        ys = lum(s)
        out["spec_only_full"] = {"meanY": round(float(ys.mean()), 3), "Y_ge_240": int((ys >= 240).sum()),
                                 "maxY": round(float(ys.max()), 3)}
    return out


def flicker(flick_before: Path, flick_after: Path) -> dict:
    times = [round(4.80 + 0.05 * i, 2) for i in range(8)]
    out = {"burn_times_s": times, "rois": {}}
    names = ["backwall_upper", "backwall_lower", "left_reveal", "vault", "hearth_front", "logs", "facade_left_control"]
    for roi in names:
        rec = {}
        for tag, folder in (("before", flick_before), ("after", flick_after)):
            vals = []
            for i in range(8):
                p = folder / f"flick{i:02d}.png"
                if not p.exists():
                    break
                vals.append(roi_metrics(load(p), ROIS[roi])["meanY"])
            v = np.array(vals, dtype=np.float64)
            rec[tag] = {"meanY_by_frame": [round(float(x), 2) for x in v],
                        "mean": round(float(v.mean()), 3), "std": round(float(v.std()), 3),
                        "rel_std_pct": round(float(100.0 * v.std() / max(v.mean(), 1e-6)), 2),
                        "range_pp": round(float(v.max() - v.min()), 3)} if len(v) else None
        out["rois"][roi] = rec
    # also whole-frame mean Y flicker
    rec = {}
    for tag, folder in (("before", flick_before), ("after", flick_after)):
        vals = [float(lum(load(folder / f"flick{i:02d}.png")).mean()) for i in range(8) if (folder / f"flick{i:02d}.png").exists()]
        v = np.array(vals, dtype=np.float64)
        rec[tag] = {"meanY_by_frame": [round(float(x), 2) for x in v], "std": round(float(v.std()), 3),
                    "rel_std_pct": round(float(100.0 * v.std() / max(v.mean(), 1e-6)), 2)} if len(v) else None
    out["rois"]["full_frame"] = rec
    return out


def hash_table(folder: Path) -> dict:
    import hashlib
    return {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(folder.glob("*.png"))}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--art", default="reports/stage6-light/artifacts")
    ap.add_argument("--out", default="reports/stage6-light/artifacts/metrics.json")
    args = ap.parse_args()
    art = Path(args.art)
    out: dict = {"note": "Display-referred sRGB 8-bit PNGs, 1600x900 logical ROIs (scaled for 1920x1080). Y' = 0.2126R+0.7152G+0.0722B on 0..255.", "pairs": {}}
    for key, bp, apth in (
        ("bt5_1600x900", "before/bt5.png", "after/bt5.png"),
        ("bt25_1600x900", "before/bt25.png", "after/bt25.png"),
        ("bt5_1920x1080", "before/bt5-1080.png", "after/bt5-1080.png"),
    ):
        if (art / bp).exists() and (art / apth).exists():
            out["pairs"][key] = compare(art / bp, art / apth)
    ns = art / "ablation-nospec.png"
    if (art / "after" / "bt5.png").exists() and ns.exists():
        out["ggx_sheen_ablation"] = ablation(art / "after" / "bt5.png", ns, art / "ablation-speconly.png")
    if (art / "flick-before").exists() and (art / "flick-after").exists():
        out["flicker"] = flicker(art / "flick-before", art / "flick-after")
    out["sha256"] = {}
    for sub in ("before", "after", "flick-before", "flick-after"):
        d = art / sub
        if d.exists():
            out["sha256"][sub] = hash_table(d)
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out).write_text(json.dumps(out, indent=2), encoding="utf-8")
    # console summary
    for key, p in out["pairs"].items():
        print(f"== {key}  full meanY {p['rois']['full_frame']['before']['meanY']} -> {p['rois']['full_frame']['after']['meanY']}  clip {p['full_frame_clipping']['before_Y_ge_240']} -> {p['full_frame_clipping']['after_Y_ge_240']}  maxY {p['full_frame_clipping']['before_maxY']} -> {p['full_frame_clipping']['after_maxY']}")
        if key == "bt5_1600x900":
            print(f"{'roi':22s} {'meanY b':>8s} {'meanY a':>8s} {'d%':>7s} {'grad b':>7s} {'grad a':>7s} {'grad%':>7s} {'hpRMS b':>8s} {'hpRMS a':>8s} {'R-B b':>7s} {'R-B a':>7s}")
            for name, rec in p["rois"].items():
                b, a, pc = rec["before"], rec["after"], rec["pct_change"]
                print(f"{name:22s} {b['meanY']:8.2f} {a['meanY']:8.2f} {pc['meanY']:+7.2f} {b['grad_mean']:7.3f} {a['grad_mean']:7.3f} {pc['grad_mean']:+7.2f} {b['highpass_rms']:8.3f} {a['highpass_rms']:8.3f} {b['warm_R_minus_B']:7.2f} {a['warm_R_minus_B']:7.2f}")
    if "ggx_sheen_ablation" in out:
        print("== GGX/sheen ablation (default - no-spec) ==")
        for name, rec in out["ggx_sheen_ablation"]["rois"].items():
            print(f"{name:22s} dMeanY {rec['delta_meanY']:+8.3f}  dHighpassRMS {rec['delta_highpass_rms']:+8.4f}  dGradP95 {rec['delta_grad_p95']:+8.4f}")
    if "flicker" in out:
        print("== flicker (8 burn-time frames 4.80..5.15 s): meanY std / rel% ==")
        for name, rec in out["flicker"]["rois"].items():
            b, a = rec.get("before"), rec.get("after")
            if b and a:
                print(f"{name:22s} before std {b['std']:7.3f} ({b['rel_std_pct']:5.2f}%)  after std {a['std']:7.3f} ({a['rel_std_pct']:5.2f}%)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
