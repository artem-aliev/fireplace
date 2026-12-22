"""Documentation contact sheet from the deterministic Stage IV-final captures.
Run with the bundled Python (Pillow):
  <deps>/python.exe experiments/stage4-final/tools/make_sheet.py
"""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
ART = ROOT.parents[1] / "reports" / "stage4-final" / "artifacts"
PANELS = [
    ("cap-empty-1600x900.png", "1  initial: 12 rack logs (butt ends to camera) + 3 hearth logs, Jolt settled"),
    ("cap-held-1600x900.png", "2  LMB on rack: log #11 picked, +7.32 deg jitter, mouse XZ aim, projected HUD tag"),
    ("cap-flight-1600x900.png", "3  LMB throw: released with velocity/tumble, mid-flight (5 fixed steps)"),
    ("cap-ready-1600x900.png", "4  three thrown rack logs settled in hearth -> ReadyToIgnite"),
    ("cap-burning-bt5.0-1600x900.png", "5  Space ignites -> Burning, real Jolt contacts heat the legacy fire, bt=5.0 s"),
    ("cap-burned-1600x900.png", "6  BurnedOut: ash/char logs, fire fades  (one starter log was pushed out, stays fresh)"),
]
TW, TH, PAD, CAP = 800, 450, 8, 30


def main() -> int:
    cols, rows = 3, 2
    W = cols * TW + (cols + 1) * PAD
    H = rows * (TH + CAP) + (rows + 1) * PAD
    sheet = Image.new("RGB", (W, H), (14, 12, 11))
    d = ImageDraw.Draw(sheet)
    try:
        font = ImageFont.truetype("segoeui.ttf", 15)
    except Exception:  # noqa: BLE001
        font = ImageFont.load_default()
    for i, (name, cap) in enumerate(PANELS):
        r, c = divmod(i, cols)
        x = PAD + c * (TW + PAD)
        y = PAD + r * (TH + CAP + PAD)
        im = Image.open(ART / name).convert("RGB").resize((TW, TH), Image.LANCZOS)
        sheet.paste(im, (x, y))
        d.text((x + 4, y + TH + 5), cap, fill=(232, 222, 204), font=font)
    out = ART / "stage4-contact-sheet.png"
    sheet.save(out)
    print("wrote", out, sheet.size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
