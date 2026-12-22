"""WARP-vs-hardware parity + clipping metrics for stage7-portable WARP captures.

Run with the bundled QA Python (needs numpy + Pillow):
    <bundled python> experiments/stage7-portable/tools/warp_parity.py --out reports/stage7-portable/artifacts/quality-warp-vs-hardware.json

For each pair: whole-frame metrics (PSNR, 8x8-luma SSIM8, max abs diff, changed
pixels), the same metrics for the rendered scene region below the top HUD band
(y >= 90 at 1600x900, which excludes the WARP notice badge), the bottom HUD
band (y >= 810), the badge region itself, and clipping counters for the whole
frame and the firebox ROI.  No images are modified.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WS = ROOT.parents[1]
sys.path.insert(0, str(HERE))
from perf_verify import clip, load_rgb, pair, ssim8, yprime  # noqa: E402

REPORT = WS / "reports" / "stage7-portable"
PAIRS = {
    "ready-warp-forced": ("hw-ready-1600x900.png", "warp-ready-1600x900.png"),
    "bt5.0-warp-forced": ("hw-bt5.0-1600x900.png", "warp-bt5.0-1600x900.png"),
    "ready-warp-auto-nogpu": ("hw-ready-1600x900.png", "warp-auto-nogpu-ready-1600x900.png"),
}


def region_metrics(a: np.ndarray, b: np.ndarray, y0: int, y1: int) -> dict:
    ra, rb = a[y0:y1], b[y0:y1]
    d = np.abs(ra.astype(np.int16) - rb.astype(np.int16))
    mse = float(np.mean((ra.astype(np.float64) - rb.astype(np.float64)) ** 2))
    psnr = None if mse == 0 else round(float(10.0 * np.log10(255.0 * 255.0 / mse)), 4)
    ch = d.max(axis=2)
    return {
        "y_range": [y0, y1], "pixels": int(ch.size),
        "psnr_db": psnr,
        "ssim8": None if ch.size == 0 else round(float(min(1.0, ssim8(ra, rb))), 8),
        "max_abs_diff": int(d.max()),
        "mean_abs_diff_all_channels": round(float(d.mean()), 6),
        "differing_pixels": int((ch > 0).sum()),
        "differing_pct": round(float((ch > 0).mean() * 100.0), 5),
        "gt1_pct": round(float((ch > 1).mean() * 100.0), 5),
        "gt2_pct": round(float((ch > 2).mean() * 100.0), 5),
        "gt8_pct": round(float((ch > 8).mean() * 100.0), 5),
    }


def luminance_stats(rgb: np.ndarray) -> dict:
    y = yprime(rgb)
    lit = rgb.max(axis=-1) > 8
    return {
        "min_rgb": int(rgb.min()), "max_rgb": int(rgb.max()),
        "mean_rgb": round(float(rgb.mean()), 4), "mean_Y": round(float(y.mean()), 4), "max_Y": round(float(y.max()), 4),
        "nonblack_pixels_gt8": int(lit.sum()), "nonblack_pct_gt8": round(float(lit.mean() * 100.0), 4),
        "lit_Y_mean_gt8": round(float(y[lit].mean()), 4) if lit.any() else 0.0,
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(REPORT / "artifacts" / "quality-warp-vs-hardware.json"))
    args = ap.parse_args()
    out = {}
    for label, (hw_name, warp_name) in PAIRS.items():
        hw_path, warp_path = REPORT / "captures" / hw_name, REPORT / "captures" / warp_name
        hw, wp = load_rgb(hw_path), load_rgb(warp_path)
        h, w = hw.shape[:2]
        full = pair(hw_path, warp_path)
        rec = {
            "hardware_png": hw_name, "warp_png": warp_name, "size": [w, h],
            "whole_frame": {k: full[k] for k in ("psnr_db", "ssim8", "mae_all_channels", "rmse", "max_abs_diff", "differing_pixels", "differing_pct", "changed_gt1_pct", "changed_gt2_pct", "changed_gt8_pct", "max_channel_diff_pixels_gt8")},
            "clipping_whole": {"hardware": full["whole"]["ref"], "warp": full["whole"]["candidate"]},
            "scene_below_top_hud": region_metrics(hw, wp, 90, h),
            "bottom_hud_band": region_metrics(hw, wp, 810, h),
            "warp_notice_region": region_metrics(hw, wp, 52, 88),
            "warp_luminance": luminance_stats(wp),
        }
        roi = full.get("firebox_roi_xyxy")
        if roi:
            rec["firebox_roi_xyxy"] = roi
            rec["clipping_firebox"] = {"hardware": full["firebox"]["ref"], "warp": full["firebox"]["candidate"]}
            rec["firebox_ssim8"] = full["firebox"]["ssim8"]
        out[label] = rec
        print(f"{label:24s} whole: PSNR={full['psnr_db']} dB SSIM8={full['ssim8']:.6f} maxdiff={full['max_abs_diff']} >2%={full['changed_gt2_pct']} >8%={full['changed_gt8_pct']}")
        sb = rec["scene_below_top_hud"]
        print(f"{'':24s} scene(y>=90): PSNR={sb['psnr_db']} dB SSIM8={sb['ssim8']:.6f} maxdiff={sb['max_abs_diff']} >1%={sb['gt1_pct']} >2%={sb['gt2_pct']} >8%={sb['gt8_pct']}")
        cw = rec["clipping_whole"]["warp"]
        cf = rec.get("clipping_firebox", {}).get("warp", {})
        print(f"{'':24s} WARP clip whole: Y>=240={cw['Y_ge240']} any>=254={cw['any_ge254']} all>=250={cw['all_ge250']} maxY={cw['maxY']} | firebox: Y>=240={cf.get('Y_ge240')} any>=254={cf.get('any_ge254')} all>=250={cf.get('all_ge250')}")
        print(f"{'':24s} WARP luminance: meanRGB={rec['warp_luminance']['mean_rgb']} nonblack>8={rec['warp_luminance']['nonblack_pct_gt8']}% maxRGB={rec['warp_luminance']['max_rgb']}")
    outp = Path(args.out)
    outp.parent.mkdir(parents=True, exist_ok=True)
    outp.write_text(json.dumps(out, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
