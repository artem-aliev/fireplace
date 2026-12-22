"""stage7-final WARP-vs-hardware parity + clipping metrics for the WARP 800x450 gameplay timeline.

Hardware reference frames are the accepted 1600x900 captures (GPIO-identical to stage7-gameplay);
they are Lanczos-downscaled to 800x450 for comparison with the forced-WARP 800x450 captures of the same
state.  WARP is a different rasterizer, so the comparison is structural (PSNR / 8x8-luma SSIM8), not
bit-exact; the forced-WARP HUD notice (top-left, below the caption) exists only in WARP frames, so the
"scene" region excludes the top HUD band (y >= 44 of 450).

Run with the bundled QA Python (numpy + Pillow):
  <bundled python> experiments/stage7-final/tools/warp_parity_final.py
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WS = ROOT.parents[1]
REPORT = WS / "reports" / "stage7-final"
sys.path.insert(0, str(HERE))
from perf_metrics import compare, load_rgb, ssim8, yprime  # noqa: E402

PAIRS = [("ready", "captures-earlyprobe/ready-probe.png"), ("burning-060", "captures/burning-060.png"),
         ("burning-360", "captures/burning-360.png"), ("burning-540", "captures/burning-540.png"),
         ("burned-600", "captures/burned-600.png"), ("refuel-620", "captures/refuel-620.png"),
         ("rekindle-630", "captures/rekindle-630.png")]
SCENE_Y0_450 = 44


def clip(rgb: np.ndarray) -> dict:
    y = yprime(rgb)
    mx = rgb.max(axis=-1)
    return {"pixels": int(y.size), "Y_ge240": int((y >= 240).sum()), "any_ge254": int((rgb >= 254).any(axis=-1).sum()),
            "any_ge250": int((rgb >= 250).any(axis=-1).sum()), "all_ge250": int((rgb.min(axis=-1) >= 250).sum()),
            "maxY": round(float(y.max()), 4), "maxRGB": float(mx.max()), "meanY": round(float(y.mean()), 4)}


def lum(rgb: np.ndarray) -> dict:
    y = yprime(rgb)
    lit = rgb.max(axis=-1) > 8
    return {"mean_rgb": round(float(rgb.mean()), 3), "mean_Y": round(float(y.mean()), 3), "max_rgb": int(rgb.max()),
            "nonblack_pct_gt8": round(float(lit.mean() * 100.0), 3)}


def main() -> int:
    out = {}
    for name, hw_rel in PAIRS:
        hw_path = REPORT / hw_rel
        wp_path = REPORT / "captures-warp-800x450" / f"{name}.png"
        if not hw_path.is_file() or not wp_path.is_file():
            print("skip (missing)", name)
            continue
        hw_full = Image.open(hw_path).convert("RGB")
        hw = np.asarray(hw_full.resize((800, 450), Image.LANCZOS), dtype=np.float32)
        wp = load_rgb(wp_path)
        m = compare(hw, wp)
        hw8 = np.asarray(hw + 0.5, dtype=np.uint8)
        # scene region (below the top HUD band / WARP notice)
        a, b = hw[SCENE_Y0_450:], wp[SCENE_Y0_450:]
        mse = float(np.mean((a.astype(np.float64) - b.astype(np.float64)) ** 2))
        scene = {"y_range": [SCENE_Y0_450, 450], "psnr_db": None if mse == 0 else round(float(10.0 * np.log10(255.0 * 255.0 / mse)), 4),
                 "ssim8": round(float(min(1.0, ssim8(a, b))), 7), "max_abs_diff": int(np.abs(a - b).max())}
        out[name] = {"size": [800, 450], "hardware_png": str(hw_path), "warp_png": str(wp_path),
                     "hardware_reference": "1600x900 accepted capture downscaled Lanczos to 800x450",
                     "whole_frame": {k: m[k] for k in ("psnr_db", "ssim8", "mean_abs_diff_all_channels", "rmse", "max_abs_diff", "differing_pixels", "differing_pct") if k in m},
                     "scene_below_top_hud": scene,
                     "clipping": {"hardware_1600": clip(load_rgb(hw_path)), "hardware_800": clip(hw8), "warp_800": clip(wp)},
                     "luminance": {"hardware_800": lum(hw8), "warp_800": lum(wp)}}
        wc = out[name]["clipping"]["warp_800"]
        print(f"{name:14s} whole PSNR={m['psnr_db']} SSIM8={m['ssim8']:.6f} | scene PSNR={scene['psnr_db']} SSIM8={scene['ssim8']:.6f} | WARP nonblack={out[name]['luminance']['warp_800']['nonblack_pct_gt8']}% Y>=240={wc['Y_ge240']} any>=254={wc['any_ge254']} maxRGB={wc['maxRGB']}")
    outp = REPORT / "artifacts" / "quality-warp-vs-hardware.json"
    outp.write_text(json.dumps(out, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
