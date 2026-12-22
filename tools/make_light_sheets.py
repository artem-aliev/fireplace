"""Report figures for stage6-light (Pillow + numpy; report artifacts only, never game frames).

Creates in reports/stage6-light/artifacts:
  compare-bt5-1600x900.png   baseline (Stage V) | stage6-light side by side, labelled
  after-crops-2x.png         firebox wall + log close-ups of the final frame
  diff-bt5-heatmap.png       signed luminance difference (after - before) 1600x900
  flicker-curve.png          ROI mean Y' over the 8 deterministic burn-time frames

Usage: py -3.10 experiments/stage6-light/tools/make_light_sheets.py --art reports/stage6-light/artifacts
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont


def font(size: int):
    for name in ("arial.ttf", "segoeui.ttf", "DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except Exception:
            pass
    return ImageFont.load_default()


def label(draw: ImageDraw.ImageDraw, xy, text, size=24, fill=(236, 232, 224)):
    draw.text(xy, text, font=font(size), fill=fill)


def lum(a: np.ndarray) -> np.ndarray:
    return 0.2126 * a[..., 0] + 0.7152 * a[..., 1] + 0.0722 * a[..., 2]


def side_by_side(art: Path) -> None:
    b = Image.open(art / "before" / "bt5.png").convert("RGB")
    a = Image.open(art / "after" / "bt5.png").convert("RGB")
    w, h = b.size
    # crop the central firebox band so the comparison is legible at 2000 px wide
    box = (140, 150, 1460, 860)
    bc, ac = b.crop(box), a.crop(box)
    cw, ch = bc.size
    scale = 0.80
    nw, nh = int(cw * scale), int(ch * scale)
    bc, ac = bc.resize((nw, nh), Image.LANCZOS), ac.resize((nw, nh), Image.LANCZOS)
    sheet = Image.new("RGB", (nw * 2 + 36, nh + 92), (18, 16, 15))
    sheet.paste(bc, (12, 66))
    sheet.paste(ac, (nw + 24, 66))
    d = ImageDraw.Draw(sheet)
    label(d, (16, 18), "Stage V baseline - burning bt 5.0 s - 1600x900 (crop x140..1460 y150..860)", 23, (208, 198, 186))
    label(d, (nw + 28, 18), "stage6-light - contact-rooted bounces + GGX/sheen - same frame", 23, (255, 214, 160))
    sheet.save(art / "compare-bt5-1600x900.png")


def crops(art: Path) -> None:
    a = Image.open(art / "after" / "bt5.png").convert("RGB")
    b = Image.open(art / "before" / "bt5.png").convert("RGB")
    # (box, zoom) pairs: wall upper, logs
    specs = [((420, 250, 1210, 600), 1.55), ((480, 560, 1120, 790), 2.0)]
    tiles = []
    for img, name in ((b, "Stage V baseline"), (a, "stage6-light")):
        for box, zoom in specs:
            c = img.crop(box)
            c = c.resize((int(c.width * zoom), int(c.height * zoom)), Image.LANCZOS)
            tiles.append((c, name, box))
    pad, top = 12, 52
    cols = 2
    colw = [max(tiles[0][0].width, tiles[2][0].width), max(tiles[1][0].width, tiles[3][0].width)]
    rowh = [max(tiles[0][0].height, tiles[1][0].height), max(tiles[2][0].height, tiles[3][0].height)]
    W = pad + colw[0] + pad + colw[1] + pad
    H = top + rowh[0] + top + rowh[1] + pad
    sheet = Image.new("RGB", (W, H), (18, 16, 15))
    d = ImageDraw.Draw(sheet)
    y = 0
    for r in range(2):
        x = pad
        for c in range(cols):
            img, name, box = tiles[r * 2 + c]
            sheet.paste(img, (x, y + top))
            label(d, (x + 4, y + 10), f"{name} - {'wall' if c == 0 else 'logs/char'} crop {box}", 22,
                  (208, 198, 186) if r == 0 else (255, 214, 160))
            x += img.width + pad
        y += rowh[r] + top
    sheet.save(art / "after-crops-2x.png")


def heatmap(art: Path) -> None:
    b = np.asarray(Image.open(art / "before" / "bt5.png").convert("RGB")).astype(np.float32)
    a = np.asarray(Image.open(art / "after" / "bt5.png").convert("RGB")).astype(np.float32)
    dy = lum(a) - lum(b)
    # signed map: blue = darker, dark = unchanged, warm yellow/white = brighter
    v = np.clip(dy / 90.0, -1.0, 1.0)
    pos = np.clip(v, 0.0, 1.0)
    neg = np.clip(-v, 0.0, 1.0)
    rgb = np.zeros(dy.shape + (3,), dtype=np.float32)
    rgb[..., 0] = 14 + 241 * np.sqrt(pos) + 20 * np.sqrt(neg)
    rgb[..., 1] = 14 + 210 * pos ** 1.4 + 90 * np.sqrt(neg)
    rgb[..., 2] = 14 + 110 * pos ** 2.0 + 220 * np.sqrt(neg)
    Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8), "RGB").save(art / "diff-bt5-heatmap.png")
    # summary side-car
    m = {"formula": "after Y' - before Y' on sRGB 8-bit values (0..255); heatmap scale +-90", "mean_deltaY": round(float(dy.mean()), 3),
         "pixels_abs_gt_5": int((np.abs(dy) > 5).sum()), "pixels_abs_lt_2": int((np.abs(dy) < 2).sum()),
         "max_positive_deltaY": round(float(dy.max()), 2), "min_deltaY": round(float(dy.min()), 2),
         "control_facade_left_mean_deltaY": round(float(dy[250:640, 60:190].mean()), 3),
         "control_facade_above_mean_deltaY": round(float(dy[92:140, 300:700].mean()), 3)}
    (art / "diff-bt5-summary.json").write_text(json.dumps(m, indent=2), encoding="utf-8")


def flicker_curve(art: Path) -> None:
    p = art / "metrics.json"
    if not p.exists():
        return
    data = json.loads(p.read_text(encoding="utf-8")).get("flicker", {}).get("rois", {})
    if not data:
        return
    W, H = 1400, 840
    img = Image.new("RGB", (W, H), (20, 18, 17))
    d = ImageDraw.Draw(img)
    label(d, (26, 16), "Burning 4.80..5.15 s (0.05 s steps): ROI mean Y' per deterministic frame", 26, (238, 230, 215))
    names = ["backwall_upper", "backwall_lower", "left_reveal", "vault", "hearth_front", "logs"]
    colors = [(255, 196, 110), (255, 130, 80), (255, 240, 180), (170, 200, 255), (255, 140, 190), (140, 230, 150)]
    x0, y0, pw, ph = 84, 92, 1240, 560
    allv = []
    for n in names:
        for tag in ("before", "after"):
            rec = data.get(n, {}).get(tag)
            if rec:
                allv += rec["meanY_by_frame"]
    lo, hi = 0.0, max(allv) * 1.06
    d.rectangle([x0, y0, x0 + pw, y0 + ph], outline=(90, 84, 78))
    for i in range(9):
        x = x0 + pw * i / 8.0
        d.line([x, y0, x, y0 + ph], fill=(45, 42, 40))
        if i < 8:
            label(d, (x + 2, y0 + ph + 6), f"{4.80 + 0.05 * i:.2f}s", 16, (170, 164, 156))
    for k in range(5):
        val = lo + (hi - lo) * k / 4.0
        yy = y0 + ph - ph * (val - lo) / (hi - lo)
        d.line([x0, yy, x0 + pw, yy], fill=(45, 42, 40))
        label(d, (16, yy - 10), f"{val:6.1f}", 16, (170, 164, 156))
    for ci, n in enumerate(names):
        for ti, tag in enumerate(("before", "after")):
            rec = data.get(n, {}).get(tag)
            if not rec:
                continue
            vals = rec["meanY_by_frame"]
            pts = []
            for i, val in enumerate(vals[:8]):
                x = x0 + pw * i / 7.0
                yy = y0 + ph - ph * (val - lo) / (hi - lo)
                pts.append((x, yy))
            col = colors[ci]
            if tag == "before":
                col = (col[0] // 2 + 20, col[1] // 2 + 20, col[2] // 2 + 20)
            d.line(pts, fill=col, width=3 if tag == "after" else 2)
            for (px, py) in pts:
                d.ellipse([px - 3, py - 3, px + 3, py + 3], fill=col)
        label(d, (30 + (ci % 2) * 690, y0 + ph + 62 + (ci // 2) * 30),
              f"{n}:  std {data[n]['before']['std']:.2f} -> {data[n]['after']['std']:.2f}   (dim = Stage V, bright = stage6-light)",
              18, colors[ci])
    label(d, (30, y0 + ph + 34), "ROI mean Y' over the 8 deterministic burn-time frames (temporal std in grey/green = wall/vault/hearth response):", 17, (170, 164, 156))
    img.save(art / "flicker-curve.png")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--art", default="reports/stage6-light/artifacts")
    a = ap.parse_args()
    art = Path(a.art)
    side_by_side(art)
    crops(art)
    heatmap(art)
    flicker_curve(art)
    print("sheets written to", art)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
