"""Compose a vertical stack of same-region crops for visual inspection.

Usage: python tools/inspect_crop.py OUT.png BOX x0,y0,x1,y1 IMG1 IMG2 ...
"""
import sys
from PIL import Image

out = sys.argv[1]
x0, y0, x1, y1 = [int(v) for v in sys.argv[2].split(",")]
ims = [Image.open(p).convert("RGB").crop((x0, y0, x1, y1)) for p in sys.argv[3:]]
w, h = ims[0].size
for im in ims:
    if im.size != (w, h):
        raise SystemExit(f"crop size mismatch: {im.size} != {(w, h)}")
gap = 4
canvas = Image.new("RGB", (w, h * len(ims) + gap * (len(ims) - 1)), (24, 24, 24))
for i, im in enumerate(ims):
    canvas.paste(im, (0, i * (h + gap)))
canvas.save(out)
print(out, canvas.size, "crops:", len(ims))
