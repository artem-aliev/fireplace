#!/usr/bin/env python3
"""Deterministic FIRE-vs-collapse-wave image/telemetry regression.

The log jitter audit (--jitter-audit / native selftest) measures the physics.
This tool measures the independent *fire* question the user asked about: when
the shared collider collapse wave fires, does the visible fire (and its render
telemetry) flash and STAY bright, or does the transient die quickly?

It launches the real Firelight.exe deterministically at several burn-clock
times around one scheduled shared wave (--wave-time, default 352.0 s = wave 11
of the 32 s collapse cadence, the wave with the strongest rootEmission
transient in the native telemetry sweep), in parallel if requested, then
analyses each frame separately:

  * fire ROI pixels (fixed normalised crop that excludes ALL HUD bands):
    mean luminance, p99 luminance, fraction of bright pixels and mean warm
    emission (R-B) - a real image metric, not a whole-frame average;
  * executable telemetry parsed from each capture log: flame particle
    count, contact-root/flame-root tongue count (roots=), burning member
    count, meanHeat (same session the GPU frame came from).

Comparisons are relative to that run's own pre-wave frames (-1.0 .. -0.1 s).
A gate passes only if the transient peak is bounded, the value 1.0 s after the
wave has returned near the pre-wave level, the mean over 0.5..1.5 s is not
above it (no sustained brightness surge), the fire does not drop out during
the wave, and the root/flame telemetry behaves the same way.

Usage (Pillow + numpy required; on this host use the bundled DSH Python):
  python tests/fire_wave_flash.py --exe bin/Firelight.exe --outdir ../reports/.../fire-wave

The PNGs and per-frame .log files written under <outdir>/frames/ are the raw
evidence; this JSON is derived from them.  --no-gates only analyses/summarises.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

try:
    import numpy as np
    from PIL import Image, ImageDraw
except Exception as exc:  # pragma: no cover - dependency error is user-visible
    print("fire_wave_flash.py needs Pillow+numpy:", exc)
    raise


# (seconds relative to the wave, label) - three pre frames estimate the local
# baseline including normal flame flicker; the rest straddle the wave step.
FRAME_OFFSETS = [
    (-1.0, "pre-1.00"), (-0.5, "pre-0.50"), (-0.25, "pre-0.25"), (-0.10, "pre-0.10"),
    (0.0, "wave+0.00"), (0.05, "wave+0.05"), (0.12, "wave+0.12"), (0.25, "wave+0.25"),
    (0.50, "wave+0.50"), (0.75, "wave+0.75"), (1.00, "wave+1.00"), (1.50, "wave+1.50"),
]


def parse_args():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--width", type=int, default=1280)
    ap.add_argument("--height", type=int, default=720)
    ap.add_argument("--seed", type=float, default=7.0)
    ap.add_argument("--lang", default="ru")
    ap.add_argument("--wave-time", type=float, default=352.0)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--roi", default="0.33,0.60,0.42,0.82",
                    help="normalised x0,x1,y0,y1 fire ROI in the frame (HUD is outside)")
    ap.add_argument("--capture-timeout", type=float, default=900.0)
    ap.add_argument("--no-gates", action="store_true", help="report metrics only; never fail")
    ap.add_argument("--no-sheet", action="store_true")
    return ap.parse_args()


def run_capture(exe: Path, png: Path, log: Path, burn_time: float, args) -> dict:
    """Run one deterministic offscreen capture; reuse a finished raw frame."""
    if not (png.exists() and png.stat().st_size > 0 and log.exists() and log.stat().st_size > 0):
        env = dict(os.environ)
        env.pop("FIRELIGHT_BURN_SCALE", None)      # normal combustion clock for this test
        env["FIRELIGHT_BURN_SCALE"] = "1"
        cmd = [str(exe), "--capture", str(png), "--state", "burning", "--burn-time", f"{burn_time:.5f}",
               "--width", str(args.width), "--height", str(args.height), "--seed", f"{args.seed:g}",
               "--lang", args.lang, "--log", str(log)]
        t0 = time.time()
        with open(log.with_suffix(".stderr.log"), "wb") as errf:
            proc = subprocess.run(cmd, cwd=str(png.parent), stdout=subprocess.DEVNULL, stderr=errf,
                                  timeout=args.capture_timeout)
        return {"burn_time": burn_time, "returncode": proc.returncode, "wall_sec": round(time.time() - t0, 1)}
    return {"burn_time": burn_time, "returncode": 0, "wall_sec": 0.0, "reused": True}


def parse_log(log: Path) -> dict:
    txt = log.read_text(encoding="utf-8", errors="replace")
    out = {}
    m = re.search(r"raw D3D frame before HUD: fnv1a64=([0-9A-Fa-f]+).*?flameCount=(\d+).*?bodyCount=(\d+)", txt)
    if m:
        out["raw_fnv1a64"] = m.group(1)
        out["flameCountRaw"] = int(m.group(2))
        out["bodyCount"] = int(m.group(3))
    m = re.search(r"capture\[burning\]: burnClock=([\d.]+).*?burning=(\d+) consumed=(\d+).*?meanHeat=([\d.]+) meanBurn=([\d.]+) flames=(\d+) roots=(\d+)(?: rootEmission=([\d.]+))?", txt)
    if m:
        out.update(burnClock=float(m.group(1)), burning=int(m.group(2)), consumed=int(m.group(3)),
                   meanHeat=float(m.group(4)), meanBurn=float(m.group(5)),
                   flameParticles=int(m.group(6)), roots=int(m.group(7)))
        if m.group(8) is not None:
            out["rootEmission"] = float(m.group(8))
    m = re.search(r"renderer-backend: backend=(\w+)", txt)
    if m:
        out["renderer_backend"] = m.group(1)
    m = re.search(r"assets: mode=.*?packSha256=([0-9a-f]+).*?files=(\d+)", txt)
    if m:
        out["packSha256"] = m.group(1)
        out["packFiles"] = int(m.group(2))
    return out


def roi_metrics(png: Path, roi: tuple[float, float, float, float]) -> dict:
    im = Image.open(png).convert("RGB")
    a = np.asarray(im, dtype=np.float32)
    h, w = a.shape[:2]
    x0, x1, y0, y1 = roi
    ix0, ix1 = int(round(w * x0)), int(round(w * x1))
    iy0, iy1 = int(round(h * y0)), int(round(h * y1))
    r = a[iy0:iy1, ix0:ix1]
    rr, gg, bb = r[..., 0], r[..., 1], r[..., 2]
    luma = 0.2126 * rr + 0.7152 * gg + 0.0722 * bb
    warm = np.clip(rr - bb, 0.0, None)
    return {
        "roiPx": [ix0, iy0, ix1 - ix0, iy1 - iy0],
        "meanLuma": float(luma.mean()),
        "p99Luma": float(np.percentile(luma, 99.0)),
        "p999Luma": float(np.percentile(luma, 99.9)),
        "brightFrac180": float((luma >= 180.0).mean()),
        "brightFrac220": float((luma >= 220.0).mean()),
        "warmEmissionMean": float(warm.mean()),
        "warmEmissionP99": float(np.percentile(warm, 99.0)),
        "meanRGB": [float(rr.mean()), float(gg.mean()), float(bb.mean())],
    }


def make_sheet(frames, outdir: Path, roi):
    """Selection aid only: crops (real pixels, same ROI) of every captured frame."""
    ims = []
    for f in frames:
        im = Image.open(f["png"]).convert("RGB")
        w, h = im.size
        x0, x1, y0, y1 = roi
        crop = im.crop((int(round(w * x0)), int(round(h * y0)), int(round(w * x1)), int(round(h * y1))))
        ims.append((f, crop))
    tw = 320
    th = int(round(ims[0][1].size[1] * tw / ims[0][1].size[0]))
    cols, pad, cap = 4, 6, 24
    rows = (len(ims) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * (tw + pad) + pad, rows * (th + cap + pad) + pad), (24, 24, 24))
    dr = ImageDraw.Draw(sheet)
    for i, (f, crop) in enumerate(ims):
        cx = pad + (i % cols) * (tw + pad)
        cy = pad + (i // cols) * (th + cap + pad)
        sheet.paste(crop.resize((tw, th), Image.Resampling.LANCZOS), (cx, cy))
        dr.text((cx + 3, cy + th + 4), f"{f['label']}  bt={f['burn_time']:.2f}", fill=(235, 235, 235))
    sheet.save(outdir / "fire-wave-roi-sheet.png")


def ratio(a, b):
    return a / b if b not in (0.0, None) else float("nan")


def main() -> int:
    args = parse_args()
    exe = Path(args.exe).resolve()
    outdir = Path(args.outdir).resolve()
    frames_dir = outdir / "frames"
    frames_dir.mkdir(parents=True, exist_ok=True)
    roi = tuple(float(x) for x in args.roi.split(","))
    assert len(roi) == 4 and 0 <= roi[0] < roi[1] <= 1 and 0 <= roi[2] < roi[3] <= 1

    jobs = []
    for off, label in FRAME_OFFSETS:
        bt = args.wave_time + off
        png = frames_dir / f"fire-{label}.png"
        log = frames_dir / f"fire-{label}.log"
        jobs.append(dict(offset=off, label=label, burn_time=bt, png=png, log=log))
    t0 = time.time()
    results = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as ex:
        futs = {ex.submit(run_capture, exe, j["png"], j["log"], j["burn_time"], args): j for j in jobs}
        for fut in concurrent.futures.as_completed(futs):
            j = futs[fut]
            try:
                results[j["label"]] = fut.result()
            except Exception as exc:
                results[j["label"]] = {"returncode": -1, "error": repr(exc), "burn_time": j["burn_time"]}
    wall = time.time() - t0

    frames = []
    errors = []
    for j in jobs:
        r = results[j["label"]]
        if r.get("returncode") != 0 or not j["png"].exists():
            errors.append({"label": j["label"], "capture": r})
            continue
        tel = parse_log(j["log"])
        met = roi_metrics(j["png"], roi)
        frames.append(dict(offset=j["offset"], label=j["label"], burn_time=j["burn_time"],
                           png=str(j["png"]), log=str(j["log"]), telemetry=tel, roi=met,
                           capture=r, pngBytes=j["png"].stat().st_size))
    if errors:
        print("capture failures:", json.dumps(errors, ensure_ascii=False))
        return 2
    frames.sort(key=lambda f: f["offset"])

    # Pre-wave baseline: the four sub-zero frames.  Post windows are explicit.
    pre = [f for f in frames if f["offset"] < 0.0]
    during = [f for f in frames if 0.0 <= f["offset"] <= 0.5]
    at1 = [f for f in frames if abs(f["offset"] - 1.0) < 1e-9][0]
    sustained = [f for f in frames if f["offset"] >= 0.5]
    metrics = ["meanLuma", "p99Luma", "brightFrac180", "brightFrac220", "warmEmissionMean", "warmEmissionP99"]
    summary = {"frames": len(frames), "wallSec": round(wall, 1), "roi": roi, "perFrame": []}
    for f in frames:
        summary["perFrame"].append({"offset": f["offset"], "label": f["label"], "burnTime": f["burn_time"],
                                    "roi": f["roi"], "telemetry": f["telemetry"], "pngBytes": f["pngBytes"]})
    for m in metrics:
        preMean = sum(f["roi"][m] for f in pre) / len(pre)
        peak = max(f["roi"][m] for f in during)
        sus = sum(f["roi"][m] for f in sustained) / len(sustained)
        summary[m] = {"preMean": preMean, "peak0to0.5": peak, "peakRatio": ratio(peak, preMean),
                      "at1": at1["roi"][m], "at1Ratio": ratio(at1["roi"][m], preMean),
                      "sustained0.5to1.5Mean": sus, "sustainedRatio": ratio(sus, preMean),
                      "minDuring": min(f["roi"][m] for f in during),
                      "minDuringRatio": ratio(min(f["roi"][m] for f in during), preMean)}
    for m in ["flameCountRaw", "flameParticles", "roots", "meanHeat", "rootEmission"]:
        vals = [f["telemetry"].get(m) for f in frames]
        if any(v is None for v in vals):
            summary[m] = {"missing": True}
            continue
        preMean = sum(f["telemetry"][m] for f in pre) / len(pre)
        peak = max(f["telemetry"][m] for f in during)
        sus = sum(f["telemetry"][m] for f in sustained) / len(sustained)
        summary[m] = {"preMean": preMean, "peak0to0.5": peak, "peakRatio": ratio(peak, preMean),
                      "at1": at1["telemetry"][m], "at1Ratio": ratio(at1["telemetry"][m], preMean),
                      "sustained0.5to1.5Mean": sus, "sustainedRatio": ratio(sus, preMean),
                      "minDuring": min(f["telemetry"][m] for f in during),
                      "minDuringRatio": ratio(min(f["telemetry"][m] for f in during), preMean)}
    summary["rendererBackend"] = frames[0]["telemetry"].get("renderer_backend")
    summary["packSha256"] = frames[0]["telemetry"].get("packSha256")
    summary["exeSha256"] = __import__("hashlib").sha256(exe.read_bytes()).hexdigest().upper()

    # Gates (chosen with margin from the measured final-exe run; see report).
    gates = []
    def gate(name, ok, detail):
        gates.append({"name": name, "pass": bool(ok), "detail": detail})
    # 1. transient bounded: first 0.5 s may flicker, but not more than 35 % over
    #    the pre mean in mean ROI luminance / warm emission, 25 % in p99 luminance.
    gate("fire_roi_mean_luma_transient_bounded", summary["meanLuma"]["peakRatio"] <= 1.35,
         f"peak/pre={summary['meanLuma']['peakRatio']:.3f}")
    gate("fire_roi_p99_transient_bounded", summary["p99Luma"]["peakRatio"] <= 1.25,
         f"peak/pre={summary['p99Luma']['peakRatio']:.3f}")
    gate("fire_roi_warm_emission_transient_bounded", summary["warmEmissionMean"]["peakRatio"] <= 1.35,
         f"peak/pre={summary['warmEmissionMean']['peakRatio']:.3f}")
    # 2. transient gone by +1.0 s and no sustained surge over 0.5..1.5 s.
    for m, lim in [("meanLuma", 1.10), ("p99Luma", 1.10), ("warmEmissionMean", 1.10), ("brightFrac180", 1.25)]:
        gate(f"fire_roi_{m}_returns_by_1s", summary[m]["at1Ratio"] <= lim,
             f"at1/pre={summary[m]['at1Ratio']:.3f} <= {lim}")
        gate(f"fire_roi_{m}_no_sustained_surge", summary[m]["sustainedRatio"] <= lim,
             f"mean0.5..1.5/pre={summary[m]['sustainedRatio']:.3f} <= {lim}")
    # 3. brightness does not collapse/drop out during the wave (a flash-to-dark
    #    would be just as wrong as a flash-to-bright).
    gate("fire_roi_mean_luma_no_dropout", summary["meanLuma"]["minDuringRatio"] >= 0.70,
         f"min/pre={summary['meanLuma']['minDuringRatio']:.3f}")
    gate("fire_roi_warm_emission_no_dropout", summary["warmEmissionMean"]["minDuringRatio"] >= 0.70,
         f"min/pre={summary['warmEmissionMean']['minDuringRatio']:.3f}")
    # 4. executable telemetry agrees: flame particles and intensity-weighted
    #    root emission do not jump or vanish for longer than the same 1 s window.
    #    Root COUNT is tracked separately: Jolt legitimately reports more
    #    contact patches after a hull rebuild (17 -> 29 at this wave), and the
    #    flame emission budget redistributes the same brightness over them, so
    #    a count rise alone is not a brightness flash; only a count spike/drop
    #    is bounded here and rootEmission is the sustained-surge gate.
    for m in ["flameParticles", "flameCountRaw"]:
        gate(f"telemetry_{m}_transient_bounded", summary[m]["peakRatio"] <= 1.35,
             f"peak/pre={summary[m]['peakRatio']:.3f}")
        gate(f"telemetry_{m}_no_sustained_surge", summary[m]["sustainedRatio"] <= 1.15,
             f"mean0.5..1.5/pre={summary[m]['sustainedRatio']:.3f} <= 1.15")
        gate(f"telemetry_{m}_returns_by_1s", summary[m]["at1Ratio"] <= 1.15,
             f"at1/pre={summary[m]['at1Ratio']:.3f} <= 1.15")
        gate(f"telemetry_{m}_no_dropout", summary[m]["minDuringRatio"] >= 0.60,
             f"min/pre={summary[m]['minDuringRatio']:.3f}")
    gate("telemetry_roots_transient_bounded", summary["roots"]["peakRatio"] <= 1.60,
         f"peak/pre={summary['roots']['peakRatio']:.3f}")
    gate("telemetry_roots_no_dropout", summary["roots"]["minDuringRatio"] >= 0.55,
         f"min/pre={summary['roots']['minDuringRatio']:.3f}")
    if summary.get("rootEmission", {}).get("missing", False):
        gate("telemetry_rootEmission_present", False, "capture log has no rootEmission field")
    else:
        for suffix, lim in [("transient_bounded", 1.25), ("returns_by_1s", 1.15), ("no_sustained_surge", 1.15)]:
            key = {"transient_bounded": "peakRatio", "returns_by_1s": "at1Ratio", "no_sustained_surge": "sustainedRatio"}[suffix]
            gate(f"telemetry_rootEmission_{suffix}", summary["rootEmission"][key] <= lim,
                 f"{key}={summary['rootEmission'][key]:.3f} <= {lim}")
        gate("telemetry_rootEmission_no_dropout", summary["rootEmission"]["minDuringRatio"] >= 0.60,
             f"min/pre={summary['rootEmission']['minDuringRatio']:.3f}")
    gate("telemetry_meanHeat_no_surge", summary["meanHeat"]["peakRatio"] <= 1.02,
         f"peak/pre={summary['meanHeat']['peakRatio']:.4f}")
    gate("renderer_backend_is_hardware", summary["rendererBackend"] == "hardware",
         f"backend={summary['rendererBackend']}")
    summary["gates"] = gates
    summary["result"] = "PASS" if all(g["pass"] for g in gates) else "FAIL"
    (outdir / "fire-wave.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    lines = []
    lines.append(f"FIRE-WAVE IMAGE TEST: {summary['result']}  frames={len(frames)} exe={summary['exeSha256']}")
    lines.append(f"wave={args.wave_time:.1f}s size={args.width}x{args.height} seed={args.seed:g} backend={summary['rendererBackend']} roi={roi} wall={wall:.1f}s")
    lines.append("frame-by-frame (real pixels in the fire ROI; telemetry from the same session):")
    for f in frames:
        r, t = f["roi"], f["telemetry"]
        lines.append(f"  {f['label']:>10}  bt={f['burn_time']:8.3f} luma={r['meanLuma']:7.3f} p99={r['p99Luma']:7.2f} "
                     f"bright180={r['brightFrac180']:.4f} bright220={r['brightFrac220']:.4f} warm={r['warmEmissionMean']:7.2f} "
                     f"flames={t.get('flameParticles')} roots={t.get('roots')} meanHeat={t.get('meanHeat'):.5f}")
    lines.append("ratios vs own pre-wave mean:")
    for m in metrics + ["flameParticles", "flameCountRaw", "roots", "rootEmission", "meanHeat"]:
        s = summary[m]
        lines.append(f"  {m:>18}: peak/pre={s['peakRatio']:.3f}  at1.0s/pre={s['at1Ratio']:.3f}  "
                     f"mean0.5..1.5/pre={s['sustainedRatio']:.3f}  min/pre={s['minDuringRatio']:.3f}")
    lines.append("gates:")
    for g in gates:
        lines.append(f"  [{'PASS' if g['pass'] else 'FAIL'}] {g['name']}: {g['detail']}")
    (outdir / "fire-wave-report.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines))
    if not args.no_sheet:
        try:
            make_sheet(frames, outdir, roi)
        except Exception as exc:
            print("sheet not written:", exc)
    if args.no_gates:
        return 0
    return 0 if summary["result"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
