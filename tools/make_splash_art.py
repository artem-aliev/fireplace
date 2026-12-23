"""Create the embedded splash backdrop from a real Firelight capture.

Source (developer run):
    reports/v0.1/captures/burning-060.png
    SHA-256 9e3d3dfb4f2c24a95172de9d93acc1730fba8c648942bc7138153326f9106a51

This is a real offscreen capture of the v0.1 app (not stock art or an
AI-generated image).  The script crops out the in-game HUD (a 16:9 centre crop
x=110..1490, y=72..848), scales the remaining pixels to the 1600x900 splash
design canvas and re-encodes them as a small baseline JPEG.  Dimming gradients,
copy, tips and the live progress bar are drawn at runtime by
src/splash_screen.cpp.

Usage:
    python tools/make_splash_art.py [--source PATH]
"""
from __future__ import annotations

import argparse
import hashlib
from pathlib import Path

from PIL import Image

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
SOURCE = WORKSPACE / "reports" / "v0.1" / "captures" / "burning-060.png"
EXPECTED_SHA256 = "9e3d3dfb4f2c24a95172de9d93acc1730fba8c648942bc7138153326f9106a51"
DEST = ROOT / "assets" / "splash" / "splash_bg.jpg"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", default=str(SOURCE))
    ap.add_argument("--dest", default=str(DEST))
    ap.add_argument("--allow-other-source", action="store_true",
                    help="permit a source whose SHA-256 differs from the recorded capture")
    args = ap.parse_args()
    source = Path(args.source)
    digest = hashlib.sha256(source.read_bytes()).hexdigest()
    if digest != EXPECTED_SHA256 and not args.allow_other_source:
        raise SystemExit(f"unexpected source SHA-256 {digest}; pass --allow-other-source explicitly")
    dest = Path(args.dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    with Image.open(source) as im:
        rgb = im.convert("RGB")
        # Remove the in-game top status plate, rack plate and bottom hint strip.
        # 1380x776 is still 16:9, so the crop does not distort the fireplace.
        rgb = rgb.crop((110, 72, 1490, 848))
        if rgb.size != (1600, 900):
            rgb = rgb.resize((1600, 900), Image.Resampling.LANCZOS)
        rgb.save(dest, "JPEG", quality=88, optimize=True, progressive=False, subsampling=1)
    out_sha = hashlib.sha256(dest.read_bytes()).hexdigest()
    print(f"source: {source} sha256={digest}")
    print(f"splash backdrop: {dest} bytes={dest.stat().st_size} size=1600x900 sha256={out_sha}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
