"""Historical r1 quality A/B for the integration-only default change CF_STEPS 56 -> 44.

Run: py -3.10 experiments/stage6-final/tools/stage6_final_steps_ab.py
Reference = archive-r1/reference-cf56 (r1-light merged build default 56).
Candidate = captures/r1-merged (r1-light merged build default 44).
This isolates the sampling change on the r1 light calibration; r2 only changes light
constants/masks/roughness, not the fire sampler. Kept as historical tuning evidence.
Writes archive-r1/steps-44-vs-56.json (the active r2 report does not claim new steps A/B).
"""
from __future__ import annotations

import json
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
WS = HERE.parents[2]
REPORT = WS / "reports" / "stage6-final"
REF = REPORT / "archive-r1" / "reference-cf56"
FINAL = REPORT / "captures" / "r1-merged"
OUT = REPORT / "archive-r1" / "steps-44-vs-56.json"


def load(p: Path) -> np.ndarray:
    return np.asarray(Image.open(p).convert("RGB"), dtype=np.float32)


def yprime(a: np.ndarray) -> np.ndarray:
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def box_mean(x: np.ndarray, k: int) -> np.ndarray:
    ii = np.pad(x, ((1, 0), (1, 0))).cumsum(0).cumsum(1)
    s = ii[k:, k:] - ii[:-k, k:] - ii[k:, :-k] + ii[:-k, :-k]
    return s / float(k * k)


def ssim8(a: np.ndarray, b: np.ndarray, k: int = 8) -> float:
    ya, yb = yprime(a), yprime(b)
    ma, mb = box_mean(ya, k), box_mean(yb, k)
    va = box_mean(ya * ya, k) - ma * ma
    vb = box_mean(yb * yb, k) - mb * mb
    cov = box_mean(ya * yb, k) - ma * mb
    c1, c2 = (0.01 * 255) ** 2, (0.03 * 255) ** 2
    return float((((2 * ma * mb + c1) * (2 * cov + c2)) / ((ma * ma + mb * mb + c1) * (va + vb + c2))).mean())


def main() -> int:
    out = {"note": "Same merged shaders/exe source except integration-only default CF_STEPS: reference 56, final 44. Lower mean abs diff = closer. Displayed sRGB 8-bit.",
           "reference_captures": "captures/reference-cf56", "candidate_captures": "captures/final", "pairs": {}}
    for t in ("2.5", "5.0", "7.0"):
        name = f"final-bt{t}-1600x900.png"
        a, b = load(REF / name), load(FINAL / name)
        d = np.abs(a - b)
        dc = d.max(axis=2)
        mse = float(np.mean((a - b) ** 2))
        yb = yprime(b)
        out["pairs"][f"bt{t}"] = {
            "reference_png": str((REF / name).relative_to(WS)).replace("\\", "/"),
            "candidate_png": str((FINAL / name).relative_to(WS)).replace("\\", "/"),
            "mean_abs_diff_255": round(float(d.mean()), 6),
            "max_abs_diff_255": round(float(d.max()), 3),
            "pixels_changed_gt2_pct": round(float((dc > 2).mean() * 100.0), 4),
            "rmse": round(float(np.sqrt(mse)), 6),
            "psnr_db": round(float(10.0 * np.log10(255.0 ** 2 / mse)), 4) if mse > 0 else None,
            "ssim8": round(ssim8(a, b), 8),
            "candidate_max_y": round(float(yb.max()), 3),
            "candidate_y_ge_240_px": int((yb >= 240).sum()),
        }
    OUT.write_text(json.dumps(out, indent=2), encoding="utf-8")
    print(f"wrote {OUT}")
    for k, r in out["pairs"].items():
        print(f"{k}: mean_abs_diff={r['mean_abs_diff_255']:.4f}/255 PSNR={r['psnr_db']:.2f} dB SSIM8={r['ssim8']:.7f} maxY={r['candidate_max_y']:.3f} Y>=240={r['candidate_y_ge_240_px']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
