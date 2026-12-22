"""Compose the Stage VI-final contact sheet from actual deterministic captures.

Run: py -3.10 experiments/stage6-final/tools/make_final_sheet.py
No pixels are synthesized: every tile is a downscaled renderer frame. Labels are
developer sanity captions, not an independent Visual-QA verdict.
"""
from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WS = ROOT.parents[1]
REPORT = WS / "reports" / "stage6-final"
CAP = REPORT / "captures" / "final"
OUT = REPORT / "stage6-final-contact-sheet.png"

TILES = [
    ("final-ready-1600x900.png", "READY TO IGNITE  /  1600x900",
     "three gentle flat throws settled sideways; zero forced spin; six-log pile ready"),
    ("final-bt2.5-1600x900.png", "BURNING  bt 2.5 s  /  1600x900",
     "smaller soft-skirted tongues + faint smoke; r2 calibrated bounce: warm pools with dark matte soot restored"),
    ("final-bt5.0-1600x900.png", "BURNING  bt 5.0 s  /  1600x900",
     "12 r2-calibrated bounce lights (9 roots + 3 tops): lower flux, rougher softer sheen, local warm pools, zero clipping"),
    ("final-bt7.0-1600x900.png", "BURNING  bt 7.0 s  /  1600x900",
     "late burn: contact-rooted fire, subtle plume and r2 local warm bounce / restrained sheen inside the firebox"),
    ("final-burned-1600x900.png", "BURNED OUT  /  1600x900",
     "charred split pile and ash; no burning root -> accepted Stage V ember-light fallback retained"),
    ("final-bt5.0-1920x1080.png", "BURNING  bt 5.0 s  /  1920x1080",
     "final target resolution, r2 light + FIRESTORM branding, same deterministic burning state"),
]


def font(size: int, bold: bool = False):
    for name in (("segoeuib.ttf" if bold else "segoeui.ttf"), ("arialb.ttf" if bold else "arial.ttf")):
        try:
            return ImageFont.truetype(str(Path("C:/Windows/Fonts") / name), size)
        except OSError:
            pass
    return ImageFont.load_default()


def main() -> int:
    cols, tw, th, gap, margin = 3, 780, 439, 22, 34
    title_h, cap_h, row_gap = 112, 84, 24
    row_h = th + cap_h + row_gap
    rows = (len(TILES) + cols - 1) // cols
    w = margin * 2 + cols * tw + (cols - 1) * gap
    h = title_h + rows * row_h + 48
    sheet = Image.new("RGB", (w, h), (18, 14, 12))
    d = ImageDraw.Draw(sheet)
    d.text((margin, 22), "FIRELIGHT  /  STAGE VI FINAL — MERGED CANDIDATE", font=font(38, True), fill=(246, 224, 190))
    d.text((margin, 73), "gentle flat throw + expanded soft-bound fire/subtle smoke + r2 tuned contact-rooted bounce / GGX  |  actual deterministic frames  |  1600x900 unless noted",
           font=font(19), fill=(193, 170, 142))
    f_title, f_cap = font(23, True), font(16)
    for i, (fn, title, caption) in enumerate(TILES):
        r, c = divmod(i, cols)
        x = margin + c * (tw + gap)
        y = title_h + r * row_h
        im = Image.open(CAP / fn).convert("RGB")
        assert im.size[0] * 9 == im.size[1] * 16, (fn, im.size)
        im = im.resize((tw, th), Image.Resampling.LANCZOS)
        sheet.paste(im, (x, y))
        d.rectangle([x - 1, y - 1, x + tw, y + th], outline=(84, 64, 49), width=1)
        d.text((x + 4, y + th + 9), title, font=f_title, fill=(255, 195, 120))
        d.text((x + 4, y + th + 39), caption, font=f_cap, fill=(205, 190, 172))
    d.text((margin, h - 34),
           "All tiles are downscaled actual offscreen frames from experiments/stage6-final/bin/FirelightStage6Final.exe. Developer integration sheet; no independent Visual-QA verdict or score is claimed.",
           font=font(16), fill=(150, 132, 113))
    sheet.save(OUT, optimize=True)
    print("wrote", OUT, sheet.size, OUT.stat().st_size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
