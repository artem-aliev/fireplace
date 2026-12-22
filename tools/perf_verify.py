"""Quality / clipping verification for stage6-perf against the current default.

Reuses perf_metrics.compare (PSNR, 8x8-luma SSIM, per-channel diff, Y' stats) and
adds the Stage VI clipping counters (any channel >=254, Y' >=240, all channels
>=250) for the whole frame and the firebox ROI, plus >1/>2-level changed pixel
fractions.  Pillow + numpy only.

Usage:
  <bundled python> experiments/stage6-perf/tools/perf_verify.py --out reports/stage6-perf/artifacts/quality.json ^
      --pair "ready|reports/stage6-final/captures/final/final-ready-1600x900.png|reports/stage6-perf/captures/perf-1600/perf-ready-1600x900.png"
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
from perf_metrics import compare, load_rgb, ssim8, yprime  # noqa: E402

ROIS = {  # firebox ROI used by Stage VI QA; scaled 0.9 for 1440x810
    (1600, 900): (122, 90, 1184, 804),
    (1440, 810): (110, 81, 1066, 724),
}


def clip(rgb: np.ndarray) -> dict:
    y = yprime(rgb)
    mx = rgb.max(axis=-1)
    mn = rgb.min(axis=-1)
    return {
        "pixels": int(y.size),
        "any_ge254": int((rgb >= 254).any(axis=-1).sum()),
        "any_ge250": int((rgb >= 250).any(axis=-1).sum()),
        "all_ge250": int((mn >= 250).sum()),
        "all_ge254": int((mn >= 254).sum()),
        "Y_ge240": int((y >= 240).sum()),
        "Y_ge250": int((y >= 250).sum()),
        "maxY": round(float(y.max()), 4),
        "maxRGB": float(rgb.max()),
        "meanY": round(float(y.mean()), 4),
    }


def local_ssim(a: np.ndarray, b: np.ndarray, roi: tuple[int, int, int, int]) -> float:
    x0, y0, x1, y1 = roi
    return float(min(1.0, ssim8(a[y0:y1, x0:x1], b[y0:y1, x0:x1])))


def pair(ref_path: Path, cand_path: Path) -> dict:
    a, b = load_rgb(ref_path), load_rgb(cand_path)
    m = compare(a, b)
    d = np.abs(a - b)
    h, w = a.shape[:2]
    out = {
        "ref": str(ref_path), "candidate": str(cand_path), "size": [w, h],
        "psnr_db": None if m.get("psnr_db") is None else round(m["psnr_db"], 4),
        # SSIM is bounded by 1 mathematically; float32 variance cancellation can
        # yield 1+1e-6 for a pair with a handful of one-level pixel changes.
        "ssim8": round(min(1.0, m["ssim8"]), 8),
        "mae_all_channels": round(m["mean_abs_diff_all_channels"], 6),
        "rmse": round(m["rmse"], 6),
        "max_abs_diff": float(m["max_abs_diff"]),
        "differing_pixels": int(m["differing_pixels"]),
        "differing_pct": float(m["differing_pct"]),
        "changed_gt1_pct": round(float((d.max(axis=2) > 1).mean() * 100), 5),
        "changed_gt2_pct": round(float((d.max(axis=2) > 2).mean() * 100), 5),
        "changed_gt8_pct": round(float((d.max(axis=2) > 8).mean() * 100), 5),
        "max_channel_diff_pixels_gt8": int((d.max(axis=2) > 8).sum()),
        "whole": {"ref": clip(a), "candidate": clip(b)},
    }
    roi = ROIS.get((w, h))
    if roi:
        x0, y0, x1, y1 = roi
        out["firebox_roi_xyxy"] = list(roi)
        out["firebox"] = {"ref": clip(a[y0:y1, x0:x1]), "candidate": clip(b[y0:y1, x0:x1]),
                          "ssim8": round(local_ssim(a, b, roi), 8)}
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--pair", action="append", required=True, help="label|ref_path|cand_path")
    args = ap.parse_args()
    res = {}
    for item in args.pair:
        label, ref, cand = item.split("|", 2)
        rp, cp = Path(ref), Path(cand)
        if not rp.is_absolute():
            rp = WS / rp
        if not cp.is_absolute():
            cp = WS / cp
        m = pair(rp, cp)
        res[label] = m
        cw, cb = m["whole"]["candidate"], m["whole"]["ref"]
        print(f"{label:34s} PSNR={m['psnr_db']} dB SSIM8={m['ssim8']:.7f} maxdiff={m['max_abs_diff']:.0f} "
              f"diffpx={m['differing_pct']:.4f}% >2={m['changed_gt2_pct']:.4f}% >8={m['changed_gt8_pct']:.4f}% "
              f"| ref Y>=240={cb['Y_ge240']} any254={cb['any_ge254']} maxY={cb['maxY']} "
              f"| cand Y>=240={cw['Y_ge240']} any254={cw['any_ge254']} maxY={cw['maxY']} "
              f"| firebox cand Y>=240={m['firebox']['candidate']['Y_ge240']} any254={m['firebox']['candidate']['any_ge254']}")
    outp = Path(args.out)
    outp.parent.mkdir(parents=True, exist_ok=True)
    outp.write_text(json.dumps(res, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
