"""Compare a native Firelight capture with a scaled-internal (upscaled) capture.

Usage:
  <python with Pillow+numpy> tools/upscale_metrics.py --native a.png --scaled b.png [--out m.json]

Metrics (full-frame RGB, no crops):
  psnr_db, mae            - pixel fidelity of the upscaled output vs native
  ssim                    - structural similarity (gaussian window, sigma 1.5)
  grad_native/upscaled    - mean gradient magnitude of luma (sharpness proxy)
  grad_ratio              - upscaled / native gradient energy
  lap_native/upscaled     - mean |Laplacian| of luma (high-frequency energy proxy)
  lap_ratio               - upscaled / native high-frequency energy
  clip_*                  - highlight clipping counts (Y' >= 240/250/254, all-255)
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image


def load(path: Path) -> np.ndarray:
    im = Image.open(path).convert("RGB")
    return np.asarray(im, dtype=np.float32) / 255.0


def luma(rgb: np.ndarray) -> np.ndarray:
    return rgb[..., 0] * 0.2126 + rgb[..., 1] * 0.7152 + rgb[..., 2] * 0.0722


def gaussian_kernel(sigma: float = 1.5, radius: int = 5) -> np.ndarray:
    x = np.arange(-radius, radius + 1, dtype=np.float32)
    k = np.exp(-(x * x) / (2.0 * sigma * sigma))
    return k / k.sum()


def blur(img: np.ndarray, sigma: float = 1.5) -> np.ndarray:
    from PIL import ImageFilter
    # separable via PIL GaussianBlur on float arrays is awkward; use FFT-free direct convolution
    k = gaussian_kernel(sigma)
    r = len(k) // 2
    pad = np.pad(img, ((r, r), (0, 0)), mode="edge")
    tmp = sum(k[i] * pad[i:i + img.shape[0], :] for i in range(len(k)))
    pad2 = np.pad(tmp, ((0, 0), (r, r)), mode="edge")
    out = sum(k[i] * pad2[:, i:i + img.shape[1]] for i in range(len(k)))
    return out


def ssim(a: np.ndarray, b: np.ndarray) -> float:
    c1, c2 = 0.01 ** 2, 0.03 ** 2
    mu_a, mu_b = blur(a), blur(b)
    sa, sb, sab = blur(a * a) - mu_a * mu_a, blur(b * b) - mu_b * mu_b, blur(a * b) - mu_a * mu_b
    m = ((2 * mu_a * mu_b + c1) * (2 * sab + c2)) / ((mu_a ** 2 + mu_b ** 2 + c1) * (sa + sb + c2))
    return float(m.mean())


def grad_mag(y: np.ndarray) -> np.ndarray:
    gx = np.zeros_like(y)
    gy = np.zeros_like(y)
    gx[:, 1:-1] = (y[:, 2:] - y[:, :-2]) * 0.5
    gy[1:-1, :] = (y[2:, :] - y[:-2, :]) * 0.5
    return np.sqrt(gx * gx + gy * gy)


def laplacian(y: np.ndarray) -> np.ndarray:
    l = np.zeros_like(y)
    l[1:-1, 1:-1] = (4 * y[1:-1, 1:-1] - y[:-2, 1:-1] - y[2:, 1:-1] - y[1:-1, :-2] - y[1:-1, 2:])
    return l


def clip_stats(rgb8: np.ndarray) -> dict:
    """Highlight-clipping statistics on REC.709 luma Y' (0..255 scale)."""
    y8 = rgb8[..., 0] * 0.2126 + rgb8[..., 1] * 0.7152 + rgb8[..., 2] * 0.0722
    all255 = int(np.all(rgb8 >= 255, axis=-1).sum())
    return {
        "width": int(y8.shape[1]), "height": int(y8.shape[0]),
        "luma_ge_240_px": int((y8 >= 240).sum()),
        "luma_ge_250_px": int((y8 >= 250).sum()),
        "all255_px": all255,
        "max_luma": float(y8.max()),
        "mean_luma": float(y8.mean()),
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", required=True)
    ap.add_argument("--scaled", required=True)
    ap.add_argument("--out")
    a = ap.parse_args()
    na, sa = load(Path(a.native)), load(Path(a.scaled))
    if na.shape != sa.shape:
        raise SystemExit(f"size mismatch: {na.shape} vs {sa.shape}")
    d = na - sa
    mse = float((d * d).mean())
    yn, ys = luma(na), luma(sa)
    gn, gs = grad_mag(yn), grad_mag(ys)
    ln, ls = laplacian(yn), laplacian(ys)
    res = {
        "native": str(a.native), "scaled": str(a.scaled),
        "size": [int(na.shape[1]), int(na.shape[0])],
        "psnr_db": float(10.0 * np.log10(1.0 / max(mse, 1e-12))),
        "mae": float(np.abs(d).mean()),
        "ssim": ssim(yn, ys),
        "grad_native": float(gn.mean()), "grad_upscaled": float(gs.mean()),
        "grad_ratio": float(gs.mean() / max(gn.mean(), 1e-12)),
        "lap_native": float(np.abs(ln).mean()), "lap_upscaled": float(np.abs(ls).mean()),
        "lap_ratio": float(np.abs(ls).mean() / max(np.abs(ln).mean(), 1e-12)),
        "sharp_clip_native": clip_stats(np.clip(na * 255.0, 0, 255)),
        "sharp_clip_scaled": clip_stats(np.clip(sa * 255.0, 0, 255)),
    }
    txt = json.dumps(res, indent=2)
    print(txt)
    if a.out:
        Path(a.out).write_text(txt, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
