"""Compose the Stage V final contact sheet from real deterministic captures.

Run: py -3.10 experiments/stage5-final/tools/make_contact_sheet.py
Writes reports/stage5-final/stage5-contact-sheet.png and a rack close-up.
No image synthesis: all tiles are the renderer's own final PNGs, downscaled only.
"""
from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
WS = ROOT.parents[1]
REP = WS / "reports" / "stage5-final"
FINAL = REP / "artifacts" / "final"
OUT = REP / "stage5-contact-sheet.png"

TILES = [
    ("cap-empty-1600x900.png", "EMPTY / FRESH WORLD", "12 real split logs on the 3-tier rack + 3 starter splits in the hearth; all 15 asleep"),
    ("cap-held-1600x900.png", "HELD  id=11  (quarter oak)", "out of Jolt solver; mouse hold-plane, arrow yaw/pitch, zero held contacts"),
    ("cap-flight-1600x900.png", "THROWING  id=11", "real Jolt flight after release; wedge silhouette leaves the rack"),
    ("cap-ready-1600x900.png", "READY TO IGNITE", "three thrown split logs settled in the hearth; six logs now in the firebox"),
    ("cap-burning-bt2.5-1600x900.png", "BURNING  bt 2.5 s", "contact-rooted fire (56 ray steps) + split PBR; early char at heat contacts"),
    ("cap-burning-bt5.0-1600x900.png", "BURNING  bt 5.0 s", "char/ash advancing on cleaved faces and endgrain; real contact-root flame feet"),
    ("cap-burning-bt5.0-1920x1080.png", "BURNING  bt 5.0 s  @ 1920x1080", "final target resolution; deterministic offscreen frame from the same exe"),
    ("cap-burned-1600x900.png", "BURNED OUT", "charred split silhouettes + ash; late round-cylinder radial shrink is disabled"),
    ("cap-ready-1920x1080.png", "READY @ 1920x1080", "six split logs in the firebox; rack left with the 9 unused splits"),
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
    title_h, cap_h, row_gap = 104, 72, 24
    row_h = th + cap_h + row_gap
    rows = (len(TILES) + cols - 1) // cols
    W = margin * 2 + cols * tw + (cols - 1) * gap
    H = title_h + rows * row_h + 46
    sheet = Image.new("RGB", (W, H), (18, 14, 12))
    d = ImageDraw.Draw(sheet)
    d.text((margin, 24), "FIRELIGHT  /  STAGE V CANDIDATE", font=font(38, True), fill=(246, 224, 190))
    d.text((margin, 70), "integrated splitwood geometry + Jolt convex hulls + contact-rooted fire + Stage IV-perf presentation  |  1600x900 unless noted", font=font(20), fill=(193, 170, 142))
    f_title, f_cap = font(23, True), font(17)
    for i, (fn, title, caption) in enumerate(TILES):
        r, c = divmod(i, cols)
        x = margin + c * (tw + gap)
        y = title_h + r * row_h
        im = Image.open(FINAL / fn).convert("RGB")
        assert im.size[0] * 9 == im.size[1] * 16, (fn, im.size)
        im = im.resize((tw, th), Image.Resampling.LANCZOS)
        sheet.paste(im, (x, y))
        d.rectangle([x - 1, y - 1, x + tw, y + th], outline=(84, 64, 49), width=1)
        d.text((x + 4, y + th + 9), title, font=f_title, fill=(255, 195, 120))
        d.text((x + 4, y + th + 38), caption, font=f_cap, fill=(205, 190, 172))
    d.text((margin, H - 34), "All tiles are actual deterministic frames from experiments/stage5-final/bin/FirelightStage5Candidate.exe. No independent Visual-QA verdict is claimed.", font=font(17), fill=(150, 132, 113))
    sheet.save(OUT, optimize=True)
    print("wrote", OUT, sheet.size, OUT.stat().st_size)

    # Close-up of the full fresh rack (from the real empty capture): shows the
    # wedge endgrain, bark arcs and cleaved faces; 2x Lanczos upscale for viewing.
    im = Image.open(FINAL / "cap-empty-1600x900.png").convert("RGB")
    crop = im.crop((940, 382, 1488, 652))  # rack only, 548x270
    close = crop.resize((1644, 810), Image.Resampling.LANCZOS)
    cd = ImageDraw.Draw(close)
    cd.rectangle([0, 0, 1644, 45], fill=(18, 14, 12))
    cd.text((14, 8), "Stage V full splitwood rack: 12 bodies, all four real split variants visible, with wedge endgrain, bark arcs and cleaved faces", font=font(22, True), fill=(246, 224, 190))
    close_path = REP / "stage5-rack-closeup.png"
    close.save(close_path, optimize=True)
    print("wrote", close_path, close.size, close_path.stat().st_size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
