"""Image metrics for Firelight Stage IV-perf before/after comparisons (Pillow + numpy only).

Usage:
  python tools/perf_metrics.py pair A.png B.png [--json out.json] [--sheet sheet.png --label-a ... --label-b ...]
  python tools/perf_metrics.py dir A_dir B_dir [--glob '*.png'] [--json out.json]

Metrics per pair: differing pixels, max/mean abs diff, RMSE, PSNR, mean SSIM (8x8 luminance),
Y' clipping counts (>=240, >=250), max Y', p99/p99.9 luminance, and a fire-region luminance
breakdown.  All values are computed on the sRGB-encoded 8-bit PNG values (as displayed).
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw


def load_rgb(path: Path) -> np.ndarray:
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)


def yprime(a: np.ndarray) -> np.ndarray:
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def box_mean(x: np.ndarray, k: int) -> np.ndarray:
    """Mean over k x k windows, 'valid' positions (integral image)."""
    ii = np.pad(x, ((1, 0), (1, 0))).cumsum(0).cumsum(1)
    s = ii[k:, k:] - ii[:-k, k:] - ii[k:, :-k] + ii[:-k, :-k]
    return s / (k * k)


def ssim8(a: np.ndarray, b: np.ndarray, k: int = 8) -> float:
    ya, yb = yprime(a), yprime(b)
    mu_a, mu_b = box_mean(ya, k), box_mean(yb, k)
    va = box_mean(ya * ya, k) - mu_a * mu_a
    vb = box_mean(yb * yb, k) - mu_b * mu_b
    cov = box_mean(ya * yb, k) - mu_a * mu_b
    c1, c2 = (0.01 * 255) ** 2, (0.03 * 255) ** 2
    s = ((2 * mu_a * mu_b + c1) * (2 * cov + c2)) / ((mu_a ** 2 + mu_b ** 2 + c1) * (va + vb + c2))
    return float(s.mean())


def compare(a: np.ndarray, b: np.ndarray) -> dict:
    if a.shape != b.shape:
        return {"error": f"shape mismatch {a.shape} vs {b.shape}"}
    d = np.abs(a - b)
    dc = d.max(axis=2)
    mse = float(np.mean((a - b) ** 2))
    ya, yb = yprime(a), yprime(b)
    out = {
        "shape_hw": [int(a.shape[0]), int(a.shape[1])],
        "pixels": int(a.shape[0] * a.shape[1]),
        "differing_pixels": int((dc > 0).sum()),
        "differing_pct": round(float((dc > 0).mean() * 100), 5),
        "max_abs_diff": float(d.max()),
        "mean_abs_diff_all_channels": float(d.mean()),
        "rmse": float(np.sqrt(mse)),
        "psnr_db": (float(10 * np.log10(255 ** 2 / mse)) if mse > 0 else None),
        "ssim8": ssim8(a, b),
        "equal_pixels_pct": round(float((dc == 0).mean() * 100), 5),
    }
    for tag, y in (("a", ya), ("b", yb)):
        out[f"Y_{tag}"] = {
            "ge240": int((y >= 240).sum()), "ge250": int((y >= 250).sum()), "max": float(y.max()),
            "p99": float(np.percentile(y, 99)), "p99.9": float(np.percentile(y, 99.9)),
            "mean": float(y.mean()),
        }
    out["Y_diff_ge240_changed_pixels"] = int(((ya >= 240) != (yb >= 240)).sum())
    out["Y_abs_diff_max"] = float(np.abs(ya - yb).max())
    out["Y_abs_diff_mean"] = float(np.abs(ya - yb).mean())
    return out


def diff_sheet(a_path: Path, b_path: Path, out_path: Path, label_a: str, label_b: str, crop: tuple[int, int, int, int] | None = None, gain: float = 6.0) -> None:
    ia, ib = Image.open(a_path).convert("RGB"), Image.open(b_path).convert("RGB")
    if ia.size != ib.size:
        ia, ib = ia.resize(ib.size, Image.LANCZOS)
    a, b = np.asarray(ia, dtype=np.float32), np.asarray(ib, dtype=np.float32)
    d = np.clip(np.abs(a - b) * gain, 0, 255).astype(np.uint8)
    heat = Image.fromarray(d, "RGB")
    if crop:
        x0, y0, x1, y1 = crop
        ia, ib, heat = ia.crop(crop), ib.crop(crop), heat.crop(crop)
    w, h = ib.size
    sheet = Image.new("RGB", (w * 3 + 24, h + 34), (18, 18, 20))
    dr = ImageDraw.Draw(sheet)
    sheet.paste(ia, (0, 30)); sheet.paste(ib, (w + 12, 30)); sheet.paste(heat, (2 * w + 24, 30))
    dr.text((6, 8), label_a, fill=(235, 235, 235)); dr.text((w + 18, 8), label_b, fill=(235, 235, 235))
    dr.text((2 * w + 30, 8), f"abs diff x{gain:g} (clipped)", fill=(235, 235, 235))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out_path)


def main() -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pair"); p.add_argument("a"); p.add_argument("b"); p.add_argument("--json"); p.add_argument("--sheet"); p.add_argument("--label-a", default="A"); p.add_argument("--label-b", default="B"); p.add_argument("--crop", nargs=4, type=int); p.add_argument("--gain", type=float, default=6.0)
    d = sub.add_parser("dir"); d.add_argument("a_dir"); d.add_argument("b_dir"); d.add_argument("--glob", default="*.png"); d.add_argument("--json")
    args = ap.parse_args()
    if args.cmd == "pair":
        a, b = load_rgb(Path(args.a)), load_rgb(Path(args.b))
        m = compare(a, b)
        print(json.dumps(m, indent=2))
        if args.json:
            Path(args.json).parent.mkdir(parents=True, exist_ok=True)
            Path(args.json).write_text(json.dumps(m, indent=2), encoding="utf-8")
        if args.sheet:
            diff_sheet(Path(args.a), Path(args.b), Path(args.sheet), args.label_a, args.label_b, tuple(args.crop) if args.crop else None, args.gain)
    else:
        ad, bd = Path(args.a_dir), Path(args.b_dir)
        res = {}
        for pa in sorted(ad.glob(args.glob)):
            pb = bd / pa.name
            if not pb.exists():
                continue
            m = compare(load_rgb(pa), load_rgb(pb))
            res[pa.name] = m
            print(f"{pa.name:40s} diffpx={m.get('differing_pixels')} max={m.get('max_abs_diff')} mae={m.get('mean_abs_diff_all_channels')} ssim={m.get('ssim8')}")
        if args.json:
            Path(args.json).parent.mkdir(parents=True, exist_ok=True)
            Path(args.json).write_text(json.dumps(res, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
