"""Stage V measurement tools: clipping / luma stats and paired image differences.

Runs under Python 3.10 with numpy + Pillow (same environment as the splitwood tools):
    py -3.10 experiments/stage5-final/tools/stage5_metrics.py

Reads only Stage V report artifacts, writes JSON under reports/stage5-final/artifacts/.
All arithmetic is on displayed sRGB 8-bit values.  Y' = Rec.709 luma of those values.
"""
from __future__ import annotations

import json
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
WS = ROOT.parents[1]
REPORT = WS / "reports" / "stage5-final"
FINAL = REPORT / "artifacts" / "final"
SWEEP = REPORT / "steps-sweep"
OUT = REPORT / "artifacts" / "metrics.json"


def load(path: Path) -> np.ndarray:
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)


def yprime(a: np.ndarray) -> np.ndarray:
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def box_mean(x: np.ndarray, k: int) -> np.ndarray:
    ii = np.pad(x, ((1, 0), (1, 0))).cumsum(0).cumsum(1)
    s = ii[k:, k:] - ii[:-k, k:] - ii[k:, :-k] + ii[:-k, :-k]
    return s / float(k * k)


def ssim8(a: np.ndarray, b: np.ndarray, k: int = 8) -> float:
    ya, yb = yprime(a), yprime(b)
    mu_a, mu_b = box_mean(ya, k), box_mean(yb, k)
    va = box_mean(ya * ya, k) - mu_a * mu_a
    vb = box_mean(yb * yb, k) - mu_b * mu_b
    cov = box_mean(ya * yb, k) - mu_a * mu_b
    c1, c2 = (0.01 * 255) ** 2, (0.03 * 255) ** 2
    s = ((2 * mu_a * mu_b + c1) * (2 * cov + c2)) / ((mu_a ** 2 + mu_b ** 2 + c1) * (va + vb + c2))
    return float(s.mean())


def stats(a: np.ndarray) -> dict:
    y = yprime(a)
    mn = a.min(axis=2)
    mx = a.max(axis=2)
    return {
        "width": int(a.shape[1]), "height": int(a.shape[0]),
        "mean_rgb": [round(float(a[..., c].mean()), 4) for c in range(3)],
        "mean_y": round(float(y.mean()), 5),
        "p99_y": round(float(np.percentile(y, 99)), 4),
        "p99_9_y": round(float(np.percentile(y, 99.9)), 4),
        "max_y": round(float(y.max()), 5),
        "y_ge_240_px": int((y >= 240.0).sum()),
        "y_ge_250_px": int((y >= 250.0).sum()),
        "min_rgb_ge_250_px": int((mn >= 250.0).sum()),
        "rgb_max_255_px": int((mx >= 255.0).sum()),
    }


def compare(pa: Path, pb: Path) -> dict:
    a, b = load(pa), load(pb)
    if a.shape != b.shape:
        return {"error": f"shape mismatch {a.shape} vs {b.shape}"}
    d = np.abs(a - b)
    dc = d.max(axis=2)
    mse = float(np.mean((a - b) ** 2))
    return {
        "a": pa.name, "b": pb.name,
        "pixels": int(a.shape[0] * a.shape[1]),
        "differing_pixels": int((dc > 0).sum()),
        "differing_pct": round(float((dc > 0).mean() * 100), 5),
        "max_abs_diff_255": round(float(d.max()), 4),
        "mean_abs_diff_all_channels_255": round(float(d.mean()), 6),
        "rmse": round(float(np.sqrt(mse)), 6),
        "psnr_db": (round(float(10.0 * np.log10(255.0 ** 2 / mse)), 4) if mse > 0 else None),
        "ssim8": round(ssim8(a, b), 8),
        "stats_a": stats(a), "stats_b": stats(b),
    }


def main() -> int:
    res = {"description": "Stage V clipping/luma stats and contact-fire step sweep; displayed sRGB 8-bit values.", "final": {}, "steps_sweep": []}
    if FINAL.exists():
        for p in sorted(FINAL.glob("*.png")):
            res["final"][p.name] = stats(load(p))
    if SWEEP.exists():
        for bt, ref_name, candidates in (
            ("bt2.5", "burning-bt2.5-cf96.png", ["burning-bt2.5-cf64.png", "burning-bt2.5-cf56.png"]),
            ("bt5.0", "burning-bt5.0-cf96.png", ["burning-bt5.0-cf64.png", "burning-bt5.0-cf56.png"]),
        ):
            ref = SWEEP / ref_name
            if not ref.exists():
                continue
            for cand in candidates:
                p = SWEEP / cand
                if p.exists():
                    r = compare(p, ref)
                    r["burn_time"] = bt
                    r["reference_steps"] = 96
                    r["candidate_steps"] = int(cand.split("cf")[-1].split(".")[0])
                    res["steps_sweep"].append(r)
    OUT.write_text(json.dumps(res, indent=2), encoding="utf-8")
    print(f"wrote {OUT} ({OUT.stat().st_size} bytes)")
    for name, s in res["final"].items():
        print(f"{name:38s} maxY={s['max_y']:.3f} Y>=240={s['y_ge_240_px']} Y>=250={s['y_ge_250_px']} minRGB>=250={s['min_rgb_ge_250_px']} meanY={s['mean_y']:.3f}")
    for r in res["steps_sweep"]:
        print(f"{r['candidate_steps']} vs 96 @{r['burn_time']}: maxdiff={r['max_abs_diff_255']:.1f} meanabs={r['mean_abs_diff_all_channels_255']:.4f} PSNR={r['psnr_db']} SSIM8={r['ssim8']} diffpx={r['differing_pct']:.2f}% Y_a={r['stats_a']['y_ge_240_px']} Y_b={r['stats_b']['y_ge_240_px']} maxY_b={r['stats_b']['max_y']:.3f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
