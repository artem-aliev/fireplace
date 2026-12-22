"""Objective checks for the merged Stage VI-final executable.

Run with the numpy/Pillow Python:
    py -3.10 experiments/stage6-final/tools/stage6_final_metrics.py

Reads only reports/stage6-final captures and writes artifacts/metrics.json.
All arithmetic is on displayed sRGB 8-bit PNG values; Y' = Rec.709 luma (0..255).

Sections:
  * clipping    - full frame and projected firebox ROI: any channel >=254,
                  Y'>=240, all channels >=250 (plus max/p99.9/mean luma).
  * smoke       - final(default) - final(CF_SMOKE=0), isolating the plume.
  * light_ablation - final(default) - final(zero new-light flux => Stage V
                  particle-light fallback), isolating the Stage VI-light effect.
                  Per-ROI luminance/gradient/high-pass show whether it is local.
  * baseline_ab - Stage V default exe vs merged final under the same state args.
  * determinism - independent repeat captures.
"""
from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from fire_metrics import firebox_roi  # noqa: E402  (exact projected firebox ROI used by reports/stage6-fire)

ROOT = HERE.parent
WS = ROOT.parents[1]
REPORT = WS / "reports" / "stage6-final"
CAP = REPORT / "captures" / "final"
BASE = REPORT / "captures" / "baseline"
OUT = REPORT / "artifacts" / "metrics.json"

ROIS = {
    "full_frame": (0, 0, 1600, 900),
    "backwall_upper": (470, 300, 1170, 420),
    "backwall_lower": (470, 430, 1170, 560),
    "left_reveal": (240, 340, 450, 680),
    "vault": (500, 228, 1100, 296),
    "hearth_front": (260, 705, 1090, 830),
    "logs": (530, 600, 1090, 770),
    "mantel_soffit": (160, 186, 1400, 222),
    "facade_left_control": (60, 250, 190, 640),
    "facade_above_control": (300, 92, 700, 140),
}


def load(path: Path) -> np.ndarray:
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)


def lum(rgb: np.ndarray) -> np.ndarray:
    return 0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def clip_stats(a: np.ndarray) -> dict:
    h, w = a.shape[:2]
    y = lum(a)
    mn, mx = a.min(axis=2), a.max(axis=2)
    x0, y0, x1, y1 = firebox_roi(w, h)
    yr, mr, xr = y[y0:y1, x0:x1], mn[y0:y1, x0:x1], mx[y0:y1, x0:x1]
    full = {
        "any_channel_ge254_px": int((mx >= 254).sum()),
        "y_ge_240_px": int((y >= 240.0).sum()),
        "all_channels_ge250_px": int((mn >= 250).sum()),
        "rgb_max_255_px": int((mx >= 255).sum()),
        "y_ge_235_px": int((y >= 235.0).sum()),
        "max_y": round(float(y.max()), 3),
        "max_rgb": int(a.max()),
        "p99_y": round(float(np.percentile(y, 99)), 3),
        "p99_9_y": round(float(np.percentile(y, 99.9)), 3),
        "mean_y": round(float(y.mean()), 4),
    }
    roi = {
        "roi_xyxy": [x0, y0, x1, y1],
        "any254_px": int((xr >= 254).sum()),
        "y240_px": int((yr >= 240.0).sum()),
        "all250_px": int((mr >= 250).sum()),
        "max_y": round(float(yr.max()), 3),
        "max_rgb": int(a[y0:y1, x0:x1].max()),
        "mean_y": round(float(yr.mean()), 4),
    }
    return {"whole_frame": full, "firebox": roi,
            "pass": full["any_channel_ge254_px"] == 0 and full["y_ge_240_px"] == 0
                    and full["all_channels_ge250_px"] == 0 and roi["any254_px"] == 0
                    and roi["y240_px"] == 0 and roi["all250_px"] == 0}


def box_blur(a: np.ndarray, size: int) -> np.ndarray:
    r = size // 2
    out = a.astype(np.float64)
    for ax in (0, 1):
        p = np.pad(out, [(r, r) if i == ax else (0, 0) for i in range(2)], mode="edge")
        c = np.cumsum(p, axis=ax)
        c = np.concatenate([np.zeros_like(np.take(c, [0], axis=ax)), c], axis=ax)
        hi = np.take(c, range(size, c.shape[ax]), axis=ax)
        lo = np.take(c, range(0, c.shape[ax] - size), axis=ax)
        out = (hi - lo) / size
    return out.astype(np.float32)


def roi_metrics(rgb: np.ndarray, box: tuple[int, int, int, int]) -> dict:
    h, w = rgb.shape[:2]
    sx, sy = w / 1600.0, h / 900.0
    x0, y0, x1, y1 = [int(round(v * (sx if i % 2 == 0 else sy))) for i, v in enumerate(box)]
    sub = rgb[y0:y1, x0:x1]
    y = lum(sub)
    gy, gx = np.gradient(y)
    gm = np.sqrt(gx * gx + gy * gy)
    hp = y - box_blur(y, 9)
    return {
        "box_px": [x0, y0, x1, y1],
        "meanY": round(float(y.mean()), 3),
        "medianY": round(float(np.median(y)), 3),
        "p10Y": round(float(np.percentile(y, 10)), 3),
        "p90Y": round(float(np.percentile(y, 90)), 3),
        "p99Y": round(float(np.percentile(y, 99)), 3),
        "stdY": round(float(y.std()), 3),
        "meanR": round(float(sub[..., 0].mean()), 3),
        "meanG": round(float(sub[..., 1].mean()), 3),
        "meanB": round(float(sub[..., 2].mean()), 3),
        "warm_R_minus_B": round(float(sub[..., 0].mean() - sub[..., 2].mean()), 3),
        "grad_mean": round(float(gm.mean()), 4),
        "grad_p95": round(float(np.percentile(gm, 95)), 4),
        "highpass_rms": round(float(np.sqrt((hp * hp).mean())), 4),
        "highpass_p99": round(float(np.percentile(np.abs(hp), 99)), 4),
    }


def compare_light(old_path: Path, new_path: Path) -> dict:
    b, a = load(old_path), load(new_path)
    out = {"before_png": old_path.name, "after_png": new_path.name,
           "before": "same exe, FB_ROOT_FLUX=0 FB_TOP_FLUX=0 (Stage V particle-light fallback)",
           "after": "merged final defaults (new contact-rooted bounce lights)", "rois": {}}
    for name, box in ROIS.items():
        mb, ma = roi_metrics(b, box), roi_metrics(a, box)
        d = {k: round(ma[k] - mb[k], 3) for k in ma if isinstance(ma[k], (int, float))}
        rel = {k: round(100.0 * (ma[k] - mb[k]) / max(mb[k], 1e-6), 2)
               for k in ("meanY", "grad_mean", "grad_p95", "highpass_rms", "warm_R_minus_B")}
        out["rois"][name] = {"before": mb, "after": ma, "delta": d, "pct_change": rel}
    clip_b, clip_a = clip_stats(b), clip_stats(a)
    out["clip_before"] = clip_b
    out["clip_after"] = clip_a
    # Firebox interior as a single aggregate ROI (projected box from stage6-fire).
    h, w = b.shape[:2]
    x0, y0, x1, y1 = firebox_roi(w, h)
    yb, ya = lum(b)[y0:y1, x0:x1], lum(a)[y0:y1, x0:x1]
    out["firebox_interior_meanY"] = {
        "before": round(float(yb.mean()), 3), "after": round(float(ya.mean()), 3),
        "delta": round(float(ya.mean() - yb.mean()), 3),
        "pct": round(float(100.0 * (ya.mean() - yb.mean()) / max(float(yb.mean()), 1e-6)), 2),
    }
    full_b, full_a = out["rois"]["full_frame"]["before"], out["rois"]["full_frame"]["after"]
    ctrl = {k: out["rois"][k]["pct_change"]["meanY"] for k in ("facade_left_control", "facade_above_control")}
    out["localization_summary"] = {
        "full_frame_meanY_pct": out["rois"]["full_frame"]["pct_change"]["meanY"],
        "firebox_interior_meanY_pct": out["firebox_interior_meanY"]["pct"],
        "control_meanY_pct": ctrl,
        "max_abs_control_meanY_pct": max(abs(x) for x in ctrl.values()),
        "interior_vs_max_control_ratio": round(abs(out["firebox_interior_meanY"]["pct"]) / max(max(abs(x) for x in ctrl.values()), 1e-6), 2),
    }
    d = np.abs(a - b).max(axis=2)
    out["whole_image_change"] = {
        "pixels_changed_gt2": int((d > 2).sum()), "pixels_total": int(d.size),
        "pct_changed_gt2": round(100.0 * float((d > 2).mean()), 2),
        "max_abs_rgb_diff": round(float(np.abs(a - b).max()), 2),
        "mean_abs_rgb_diff_255": round(float(np.abs(a - b).mean()), 4),
    }
    return out


def smoke_metrics(delta: np.ndarray) -> dict:
    """delta = final(default) - final(CF_SMOKE=0), both with identical fire and lights."""
    dy = lum(delta)
    out = {
        "frame_pixels": int(dy.size),
        "affected_abs_dy_ge2_px": int((np.abs(dy) >= 2.0).sum()),
        "pos_dy_ge2_px": int((dy >= 2.0).sum()),
        "pos_dy_ge5_px": int((dy >= 5.0).sum()),
        "pos_dy_ge10_px": int((dy >= 10.0).sum()),
        "neg_dy_le_minus2_px": int((dy <= -2.0).sum()),
        "max_pos_dy": round(float(dy.max()), 3),
        "min_neg_dy": round(float(dy.min()), 3),
        "mean_dy_full_frame": round(float(dy.mean()), 4),
    }
    for t in (2.0, 5.0):
        m = dy >= t
        ys, xs = np.nonzero(m)
        if len(xs):
            out[f"bbox_dy_ge{int(t)}_xyxy"] = [int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1]
    m = dy >= 2.0
    if m.any():
        out["mean_dy_pos"] = round(float(dy[m].mean()), 3)
        out["p95_dy_pos"] = round(float(np.percentile(dy[m], 95)), 3)
        out["mean_drgb_pos"] = [round(float(delta[..., c][m].mean()), 3) for c in range(3)]
        out["sum_dy_pos"] = round(float(dy[m].sum()), 1)
        out["pos_ge2_pct_of_frame"] = round(100.0 * float(m.mean()), 3)
        out["mean_dy_pos_pct_of_255"] = round(100.0 * out["mean_dy_pos"] / 255.0, 3)
    return out


def baseline_ab(base_path: Path, final_path: Path) -> dict:
    b, a = load(base_path), load(final_path)
    out = {"base_png": base_path.name, "final_png": final_path.name,
           "size": [int(a.shape[1]), int(a.shape[0])], "base_stats": clip_stats(b), "final_stats": clip_stats(a)}
    d = np.abs(a - b)
    dc = d.max(axis=2)
    mse = float(np.mean((a - b) ** 2))
    out["diff"] = {
        "differing_pixels_any_channel": int((dc > 0).sum()),
        "differing_pct": round(float((dc > 0).mean() * 100.0), 3),
        "pixels_changed_gt2": int((dc > 2).sum()), "pct_changed_gt2": round(float((dc > 2).mean() * 100.0), 3),
        "max_abs_diff_255": round(float(d.max()), 3),
        "mean_abs_diff_all_channels_255": round(float(d.mean()), 6),
        "rmse": round(float(np.sqrt(mse)), 6),
        "psnr_db": round(float(10.0 * np.log10(255.0 ** 2 / mse)), 4) if mse > 0 else None,
    }
    return out


def main() -> int:
    res: dict = {"note": "Displayed sRGB 8-bit PNGs, Y'=Rec.709 luma 0..255. Final = experiments/stage6-final/bin/FirelightStage6Final.exe.",
                 "clipping": {}, "smoke": {}, "light_ablation": {}, "baseline_ab": {}, "determinism": {}, "sha256": {}}
    core = {
        "ready-1600x900": "final-ready-1600x900.png",
        "bt2.5-1600x900": "final-bt2.5-1600x900.png",
        "bt5.0-1600x900": "final-bt5.0-1600x900.png",
        "bt7.0-1600x900": "final-bt7.0-1600x900.png",
        "burned-1600x900": "final-burned-1600x900.png",
        "ready-1920x1080": "final-ready-1920x1080.png",
        "bt5.0-1920x1080": "final-bt5.0-1920x1080.png",
    }
    for key, name in core.items():
        p = CAP / name
        if not p.exists():
            raise SystemExit(f"missing final capture: {p}")
        res["clipping"][key] = clip_stats(load(p))

    for bt in ("2.5", "5.0", "7.0"):
        final_p, nosmoke_p = CAP / f"final-bt{bt}-1600x900.png", CAP / f"nosmoke-bt{bt}-1600x900.png"
        old_p = CAP / f"oldlights-bt{bt}-1600x900.png"
        if not nosmoke_p.exists() or not old_p.exists():
            raise SystemExit(f"missing isolation capture for bt{bt}")
        sm = smoke_metrics(load(final_p) - load(nosmoke_p))
        sm.update({"before_png": nosmoke_p.name, "after_png": final_p.name,
                   "definition": "final(default) - final(CF_SMOKE=0); same fire and lights"})
        res["smoke"][f"bt{bt}-1600x900"] = sm
        res["light_ablation"][f"bt{bt}-1600x900"] = compare_light(old_p, final_p)

    for key, bt in (("ready-1600x900", None), ("bt2.5-1600x900", "2.5"), ("bt5.0-1600x900", "5.0"),
                    ("bt7.0-1600x900", "7.0"), ("burned-1600x900", None)):
        base_p, final_p = BASE / f"base-{key}.png", CAP / f"final-{key}.png"
        if base_p.exists() and final_p.exists():
            res["baseline_ab"][key] = baseline_ab(base_p, final_p)

    for key, a, b in (("ready-1600x900", "final-ready-1600x900.png", "repeat-ready-1600x900.png"),
                      ("bt5.0-1600x900", "final-bt5.0-1600x900.png", "repeat-bt5.0-1600x900.png")):
        pa, pb = CAP / a, CAP / b
        if pa.exists() and pb.exists():
            ha, hb = sha256(pa), sha256(pb)
            res["determinism"][key] = {"a": a, "b": b, "sha256_a": ha, "sha256_b": hb, "equal": ha == hb}

    for folder in (CAP, BASE):
        if folder.exists():
            for p in sorted(folder.glob("*.png")):
                res["sha256"][f"{folder.name}/{p.name}"] = sha256(p)

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(json.dumps(res, indent=2), encoding="utf-8")

    print("== CLIPPING (counts must all be zero) ==")
    for k, c in res["clipping"].items():
        f, r = c["whole_frame"], c["firebox"]
        print(f"{k:18s} PASS={c['pass']}  whole any254={f['any_channel_ge254_px']} Y240={f['y_ge_240_px']} all250={f['all_channels_ge250_px']} maxY={f['max_y']:.3f} maxRGB={f['max_rgb']} | firebox any254={r['any254_px']} Y240={r['y240_px']} all250={r['all250_px']} maxY={r['max_y']:.3f} maxRGB={r['max_rgb']} roi={r['roi_xyxy']}")
    print("\n== SMOKE (final default - final no-smoke) ==")
    for k, s in res["smoke"].items():
        print(f"{k:18s} affected>=2={s['affected_abs_dy_ge2_px']} (+>=2 {s['pos_dy_ge2_px']}, >=5 {s['pos_dy_ge5_px']}, >=10 {s['pos_dy_ge10_px']}, neg<=-2 {s['neg_dy_le_minus2_px']}) mean+={s.get('mean_dy_pos')} p95+={s.get('p95_dy_pos')} max+={s['max_pos_dy']} min={s['min_neg_dy']} bbox>=2={s.get('bbox_dy_ge2_xyxy')} meanFull={s['mean_dy_full_frame']}")
    print("\n== LIGHT ABLATION (default vs zero-new-light Stage V fallback; same fire/smoke) ==")
    for k, l in res["light_ablation"].items():
        print(f"{k}: full meanY {l['rois']['full_frame']['before']['meanY']} -> {l['rois']['full_frame']['after']['meanY']} ({l['rois']['full_frame']['pct_change']['meanY']:+.2f}%) firebox {l['firebox_interior_meanY']} maxClipY={l['clip_after']['whole_frame']['max_y']} clipPass={l['clip_after']['pass']}")
        if k.startswith("bt5"):
            for name, rec in l["rois"].items():
                b, a, pc = rec["before"], rec["after"], rec["pct_change"]
                print(f"  {name:22s} meanY {b['meanY']:7.2f}->{a['meanY']:7.2f} ({pc['meanY']:+6.2f}%) grad {b['grad_mean']:7.3f}->{a['grad_mean']:7.3f} ({pc['grad_mean']:+6.2f}%) hpRMS {b['highpass_rms']:6.3f}->{a['highpass_rms']:6.3f} ({pc['highpass_rms']:+6.2f}%)")
    print("\n== BASELINE A/B (Stage V default exe -> merged final) ==")
    for k, ab in res["baseline_ab"].items():
        bs, fs, d = ab["base_stats"], ab["final_stats"], ab["diff"]
        print(f"{k:18s} meanY {bs['whole_frame']['mean_y']:.3f}->{fs['whole_frame']['mean_y']:.3f} maxY {bs['whole_frame']['max_y']:.3f}->{fs['whole_frame']['max_y']:.3f} diffpx={d['differing_pct']:.2f}% changed>2={d['pct_changed_gt2']:.2f}% PSNR={d['psnr_db']}")
    print("\n== DETERMINISM ==")
    for k, rec in res["determinism"].items():
        print(f"{k}: equal={rec['equal']} {rec['sha256_a']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
