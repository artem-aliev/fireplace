"""Before/after contact sheets for the Stage IV polish pass.

BEFORE = reports/stage4-final/artifacts (accepted candidate exe 2806c82e..., untouched)
AFTER  = reports/stage4-polish/artifacts (polished exe, deterministic captures)
Run with the bundled Python (Pillow):
  <deps>/python.exe experiments/stage4-final/tools/make_polish_sheets.py
"""
from __future__ import annotations

from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
WS = ROOT.parents[1]
BEFORE = WS / "reports" / "stage4-final" / "artifacts"
AFTER = WS / "reports" / "stage4-polish" / "artifacts"

PANELS = [
    ("cap-empty-1600x900.png", "initial (Gathering) - wide framing"),
    ("cap-held-1600x900.png", "held log #11 - warm rim, projected HUD tag"),
    ("cap-flight-1600x900.png", "flight after 5 fixed steps"),
    ("cap-ready-1600x900.png", "ReadyToIgnite - 3 thrown logs settled sideways"),
    ("cap-burning-bt2.5-1600x900.png", "Burning bt=2.5 s - fire hero close-up"),
    ("cap-burning-bt5.0-1600x900.png", "Burning bt=5.0 s - fire hero close-up"),
    ("cap-burned-1600x900.png", "BurnedOut - char/ash, hero close-up"),
]


def font(sz: int):
    for name in ("segoeui.ttf", "arial.ttf"):
        try:
            return ImageFont.truetype(name, sz)
        except Exception:  # noqa: BLE001
            pass
    return ImageFont.load_default()


def main() -> int:
    W, H = 720, 405
    PAD, HEAD, CAP = 10, 46, 26
    cols, rows = 2, len(PANELS)
    SW = cols * W + (cols + 1) * PAD
    SH = HEAD + rows * (H + CAP + PAD) + PAD
    sheet = Image.new("RGB", (SW, SH), (13, 11, 10))
    d = ImageDraw.Draw(sheet)
    fh, fc = font(22), font(15)
    d.text((PAD + 4, 10), "BEFORE  -  accepted Stage IV 2806c82e  (wide zoom 0.68, bright rack, end-on logs)", fill=(238, 222, 198), font=fh)
    d.text((PAD + W + 2 * PAD + 4, 10), "AFTER  -  stage4-polish EA68F7E9  (wide 0.86 / fire hero 1.24, dark rack, sideways logs)", fill=(238, 226, 196), font=fh)
    for i, (name, cap) in enumerate(PANELS):
        y = HEAD + PAD + i * (H + CAP + PAD)
        for c, (src, tag) in enumerate(((BEFORE, "BEFORE"), (AFTER, "AFTER"))):
            x = PAD + c * (W + PAD)
            im = Image.open(src / name).convert("RGB").resize((W, H), Image.LANCZOS)
            sheet.paste(im, (x, y))
            d.rectangle([x, y, x + W - 1, y + H - 1], outline=(52, 44, 36))
            d.text((x + 4, y + H + 4), f"{tag}  {cap}", fill=(226, 216, 198), font=fc)
    out1 = AFTER / "before-after-contact-sheet.png"
    sheet.save(out1)
    print("wrote", out1, sheet.size)

    # key-frames hero sheet: 2 states x 2 columns, larger for review
    key = [("cap-ready-1600x900.png", "ReadyToIgnite"), ("cap-burning-bt5.0-1600x900.png", "Burning bt=5.0 s")]
    KW, KH = 900, 506
    SW2 = 2 * KW + 3 * PAD
    SH2 = HEAD + len(key) * (KH + CAP + PAD) + PAD
    s2 = Image.new("RGB", (SW2, SH2), (13, 11, 10))
    d2 = ImageDraw.Draw(s2)
    d2.text((PAD + 4, 10), "BEFORE  -  Stage IV 2806c82e", fill=(238, 222, 198), font=fh)
    d2.text((PAD + KW + 2 * PAD + 4, 10), "AFTER  -  stage4-polish EA68F7E9", fill=(238, 226, 196), font=fh)
    for i, (name, cap) in enumerate(key):
        y = HEAD + PAD + i * (KH + CAP + PAD)
        for c, (src, tag) in enumerate(((BEFORE, "BEFORE"), (AFTER, "AFTER"))):
            x = PAD + c * (KW + PAD)
            im = Image.open(src / name).convert("RGB").resize((KW, KH), Image.LANCZOS)
            s2.paste(im, (x, y))
            d2.rectangle([x, y, x + KW - 1, y + KH - 1], outline=(52, 44, 36))
            d2.text((x + 4, y + KH + 4), f"{tag}  {cap}", fill=(226, 216, 198), font=fc)
    out2 = AFTER / "before-after-key-frames.png"
    s2.save(out2)
    print("wrote", out2, s2.size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
