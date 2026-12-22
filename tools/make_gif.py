#!/usr/bin/env python3
"""Encode real Firelight frames (PNG/JPG) into an animated GIF for docs or a PR.

This tool only resizes and encodes existing frames. Every frame must come from
the real application: F12 screenshots or deterministic --capture output from the
build under review. Do not pass mockups, AI-generated images, or frames from a
different build. Add a short before/after/metrics note in the pull request.

Examples:
  py -3.12 tools/make_gif.py docs/my-fix.gif qa-output/live-01.png qa-output/live-02.png \
      --width 960 --fps 1
  py -3.12 tools/make_gif.py before.gif before-a.png before-b.png --width 800 --fps 0.5

Requires Pillow:  py -3.12 -m pip install Pillow
"""
from __future__ import annotations

import argparse
from pathlib import Path

from PIL import Image


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("output", type=Path, help="output .gif path")
    ap.add_argument("frames", nargs="+", type=Path, help="input PNG/JPG frames in display order")
    ap.add_argument("--width", type=int, default=960, help="resize width in pixels, preserving aspect (default 960)")
    ap.add_argument("--fps", type=float, default=1.0, help="frames per second for every frame (default 1.0)")
    ap.add_argument("--last-duration-ms", type=int, default=0, help="optional longer hold on the final frame; 0 = same as others")
    ap.add_argument("--colors", type=int, default=256, help="palette size, 2..256 (default 256)")
    ap.add_argument("--no-dither", action="store_true", help="disable Floyd-Steinberg dithering for a smaller file")
    args = ap.parse_args()

    if args.fps <= 0:
        raise SystemExit("--fps must be > 0")
    if not 2 <= args.colors <= 256:
        raise SystemExit("--colors must be in 2..256")
    duration = max(20, round(1000.0 / args.fps))
    for p in args.frames:
        if not p.is_file():
            raise SystemExit(f"frame not found: {p}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    dither = Image.Dither.NONE if args.no_dither else Image.Dither.FLOYDSTEINBERG

    frames: list[Image.Image] = []
    for i, path in enumerate(args.frames):
        with Image.open(path) as src:
            im = src.convert("RGB")
        if im.width != args.width:
            height = max(1, round(im.height * args.width / im.width))
            im = im.resize((args.width, height), Image.Resampling.LANCZOS)
        pal = im.quantize(colors=args.colors, method=Image.Quantize.MEDIANCUT, dither=dither)
        frames.append(pal)
        print(f"frame {i + 1}/{len(args.frames)}: {path.name} -> {im.width}x{im.height}")

    durations = [duration] * len(frames)
    if args.last_duration_ms > 0:
        durations[-1] = args.last_duration_ms
    frames[0].save(
        args.output,
        format="GIF",
        save_all=True,
        append_images=frames[1:],
        duration=durations,
        loop=0,
        optimize=True,
        disposal=2,
    )
    print(f"wrote {args.output} ({args.output.stat().st_size} bytes, {len(frames)} frames)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
