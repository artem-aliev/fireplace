"""Compose the Stage VI before/after throw strips from real --capture frames.

Run: py -3.12 experiments/stage6-throw/tools/make_throw_strip.py
Inputs:  reports/stage6-throw/captures/{before,after}/throw1-steps{000,003,006,012,120}.png
Outputs: reports/stage6-throw/strips/throw-strip-before-vs-after.png
         reports/stage6-throw/strips/ready-before-after.png
         reports/stage6-throw/strips/crops/{before,after}-tXX.png  (2x hearth crops)
All pixels come from the real renderer captures; only cropping / integer scaling /
labels are added.  No image synthesis.
"""
from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
WS = ROOT.parents[1]
CAP = WS / "reports" / "stage6-throw" / "captures"
OUT = WS / "reports" / "stage6-throw" / "strips"
CROPS = OUT / "crops"

BEFORE = {
    "000": "release (step 0)",
    "003": "+0.05 s (step 3)",
    "006": "+0.10 s (step 6)",
    "012": "+0.20 s (step 12)",
    "120": "landed (step 120)",
}
AFTER = dict(BEFORE)
BOX = (150, 350, 630, 660)   # hearth + falling log region inside the 1280x720 wide capture


def font(size: int, bold: bool = False):
    for name in (("segoeuib.ttf" if bold else "segoeui.ttf"), ("arialb.ttf" if bold else "arial.ttf")):
        try:
            return ImageFont.truetype(str(Path("C:/Windows/Fonts") / name), size)
        except OSError:
            pass
    return ImageFont.load_default()


def make_strip() -> None:
    tw, th = 576, 372
    gap, margin, title_h, row_head, cap_h, row_gap = 12, 26, 104, 44, 30, 16
    cols = 5
    rows = 2
    W = margin * 2 + cols * tw + (cols - 1) * gap
    row_h = row_head + th + cap_h + row_gap
    H = title_h + rows * row_h + 18
    sheet = Image.new("RGB", (W, H), (17, 14, 12))
    d = ImageDraw.Draw(sheet)
    d.text((margin, 16), "FIRELIGHT  /  STAGE VI THROW  —  BEFORE vs AFTER", font=font(34, True), fill=(246, 224, 190))
    d.text((margin, 61), "deterministic --capture --state flight frames, log id 11, throw 1 of the scripted match; "
                         "times are fixed 1/60 s Jolt steps after release; real 1280x720 crops (no retouching)",
           font=font(18), fill=(193, 170, 142))
    f_head, f_small, f_cap = font(24, True), font(18), font(17)
    rowsDef = [
        ("before", "BEFORE  ·  Stage V default", (240, 170, 140),
         "forced spin: w = (-2.593, +6.134, -0.701) rad/s  |w| = 6.70   ·   v = (+0.009, +0.254, -1.336) m/s   ·   aim (0.10, 0.16), yaw 176°, pitch -8°"),
        ("after", "AFTER  ·  Stage VI candidate (zero forced spin, gentle drop)", (255, 196, 122),
         "tiny deterministic dither: w = (+0.137, +0.081, -0.011) rad/s  |w| = 0.16   ·   v = (+0.386, +0.099, -0.066) m/s   ·   aim (0.10, 0.05), yaw 96°, pitch -8°"),
    ]
    for r, (sub, head, color, stats) in enumerate(rowsDef):
        y0 = title_h + r * row_h
        d.text((margin, y0 + 7), head, font=f_head, fill=color)
        d.text((margin + 730, y0 + 11), stats, font=f_small, fill=(205, 190, 172))
        for c, key in enumerate(("000", "003", "006", "012", "120")):
            x = margin + c * (tw + gap)
            y = y0 + row_head
            im = Image.open(CAP / sub / f"throw1-steps{key}.png").convert("RGB")
            crop = im.crop(BOX).resize((tw, th), Image.Resampling.LANCZOS)
            sheet.paste(crop, (x, y))
            d.rectangle([x - 1, y - 1, x + tw, y + th], outline=(92, 70, 52), width=1)
            d.text((x + 4, y + th + 6), BEFORE[key], font=f_cap, fill=(228, 214, 194))
    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / "throw-strip-before-vs-after.png"
    sheet.save(path, optimize=True)
    print("wrote", path, sheet.size, path.stat().st_size)

    CROPS.mkdir(parents=True, exist_ok=True)
    for sub in ("before", "after"):
        for key in ("000", "003", "006", "012", "120"):
            im = Image.open(CAP / sub / f"throw1-steps{key}.png").convert("RGB").crop(BOX)
            im = im.resize((im.width * 2, im.height * 2), Image.Resampling.LANCZOS)
            im.save(CROPS / f"{sub}-t{key}.png", optimize=True)


def make_ready() -> None:
    a = CAP / "before" / "ready.png"
    b = CAP / "after" / "ready.png"
    if not (a.exists() and b.exists()):
        print("ready captures missing; skip")
        return
    tw, th = 1240, 698
    gap, margin, title_h, head_h, cap_h = 20, 26, 100, 44, 54
    W = margin * 2 + 2 * tw + gap
    H = title_h + head_h + th + cap_h + 16
    sheet = Image.new("RGB", (W, H), (17, 14, 12))
    d = ImageDraw.Draw(sheet)
    d.text((margin, 16), "FIRELIGHT  /  STAGE VI THROW  —  READY TO IGNITE", font=font(34, True), fill=(246, 224, 190))
    d.text((margin, 61), "three scripted throws settled in the hearth, deterministic --capture --state ready, 1280x720, seed 7", font=font(18), fill=(193, 170, 142))
    for i, (sub, label, color, stats) in enumerate((
        ("before", "BEFORE · Stage V default", (240, 170, 140), "final |axis.z|: id10 0.44 · id11 0.08 · id12 0.43   (6.25 rad/s forced yaw spin)"),
        ("after", "AFTER · Stage VI candidate", (255, 196, 122), "final |axis.z|: id10 0.27 · id11 0.59 · id12 0.00   (|axis.y| 0.04 · 0.06 · 0.12; gentle zero-spin drop)"),
    )):
        x = margin + i * (tw + gap)
        d.text((x, title_h + 6), label, font=font(24, True), fill=color)
        d.text((x, title_h + 36), stats, font=font(18), fill=(205, 190, 172))
        im = Image.open(CAP / sub / "ready.png").convert("RGB").resize((tw, th), Image.Resampling.LANCZOS)
        sheet.paste(im, (x, title_h + head_h))
        d.rectangle([x - 1, title_h + head_h - 1, x + tw, title_h + head_h + th], outline=(92, 70, 52), width=1)
    path = OUT / "ready-before-after.png"
    sheet.save(path, optimize=True)
    print("wrote", path, sheet.size, path.stat().st_size)


if __name__ == "__main__":
    make_strip()
    make_ready()
