"""Stage VI-fire measurements: fire area / brightness / silhouette edges / smoke pixels / clipping.

Reads displayed sRGB 8-bit PNGs (RGBA captured frames with HUD).  The *fire-only*
contribution is isolated by paired deterministic captures from the same exe:
    fire_only   = capture(CF_SMOKE=0)  - capture(CF_GAIN=0, CF_SMOKE=0)
    smoke_only  = capture(default)     - capture(CF_SMOKE=0)
CF_GAIN=0 zeroes the contact-fire emission (its extinction only acts on its own zero
emission), so the CF_GAIN=0 frame is the identical scene without volumetric fire/bloom.

Metrics (all on 8-bit sRGB values, Y' = Rec.709 luma of those values):
  * clipping: any channel >=254, Y'>=240, all channels >=250 (whole frame and firebox ROI)
  * fire area: pixels with fire-only luma contribution >= thresholds (4/6/12), bbox
  * brightness: final-frame Y' inside the fire mask, contribution mean/p99/max
  * silhouette edges: per-row left/right boundary of the fire-only mask; longest run of
    rows where the boundary stays at the same pixel (= straight vertical cut), and the
    luma step across the boundary (a hard cut has a large step; a soft skirt is gradual)
  * smoke: signed luma difference default - no-smoke; pixels >=2, >=5, >=10 levels,
    their mean/p95/max contribution and mean RGB delta; bbox.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from proj import Cam  # noqa: E402

WS = HERE.parents[2]


def load(path: Path) -> np.ndarray:
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)


def luma(a: np.ndarray) -> np.ndarray:
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def cam() -> Cam:
    return Cam(az=2.0, el=15.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=1.24, offx=174.8489, offy=-23.4069)


def firebox_roi(w: int, h: int) -> tuple[int, int, int, int]:
    c = cam()
    pts = [c.project(x, y, z) for x in (-0.465, 0.465) for y in (0.02, 0.66) for z in (-0.45, 0.14)]
    fx0, fx1 = min(p[0] for p in pts), max(p[0] for p in pts)
    fy0, fy1 = min(p[1] for p in pts), min(max(p[1] for p in pts), 850.0)
    sx, sy = w / 1600.0, h / 900.0
    return int(max(0, fx0 * sx)), int(max(0, fy0 * sy)), int(min(w, fx1 * sx)), int(min(h, fy1 * sy))


def clip_stats(a: np.ndarray, roi=None) -> dict:
    y = luma(a)
    mn, mx = a.min(axis=2), a.max(axis=2)
    out = {
        "any_channel_ge254_px": int((mx >= 254).sum()),
        "y_ge_240_px": int((y >= 240.0).sum()),
        "all_channels_ge250_px": int((mn >= 250).sum()),
        "rgb_max_255_px": int((mx >= 255).sum()),
        "max_y": round(float(y.max()), 3),
        "p99_y": round(float(np.percentile(y, 99)), 3),
        "p99_9_y": round(float(np.percentile(y, 99.9)), 3),
        "mean_y": round(float(y.mean()), 4),
    }
    if roi is not None:
        x0, y0, x1, y1 = roi
        out["firebox_roi"] = [x0, y0, x1, y1]
        out["firebox_any254_px"] = int((mx[y0:y1, x0:x1] >= 254).sum())
        out["firebox_y240_px"] = int((y[y0:y1, x0:x1] >= 240.0).sum())
        out["firebox_all250_px"] = int((mn[y0:y1, x0:x1] >= 250).sum())
    return out


def bbox(mask: np.ndarray):
    ys, xs = np.nonzero(mask)
    if len(xs) == 0:
        return None
    return [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())]


def straight_edges(dy: np.ndarray, thr: float = 10.0, tol: int = 1, run_min: int = 10) -> dict:
    """Left/right silhouette x per row of (dy >= thr); straight vertical runs + luma steps."""
    m = dy >= thr
    rows = np.nonzero(m.any(axis=1))[0]
    if len(rows) == 0:
        return {"rows_with_fire": 0}
    y0, y1 = int(rows.min()), int(rows.max())
    left = np.full(y1 - y0 + 1, np.nan)
    right = np.full(y1 - y0 + 1, np.nan)
    jump_l, jump_r = [], []
    for y in range(y0, y1 + 1):
        xs = np.nonzero(m[y])[0]
        if len(xs) == 0:
            continue
        xl, xr = int(xs[0]), int(xs[-1])
        left[y - y0] = xl
        right[y - y0] = xr
        # luma step across the boundary: inside pixel minus the adjacent outside pixel
        if xl > 0:
            jump_l.append(float(dy[y, xl] - dy[y, xl - 1]))
        if xr < dy.shape[1] - 1:
            jump_r.append(float(dy[y, xr] - dy[y, xr + 1]))

    def runs(vals):
        best = 0
        best_span = None
        run = 0
        start = 0
        for i, v in enumerate(vals):
            if np.isnan(v):
                run = 0
                continue
            if run > 0 and abs(v - vals[start]) <= tol:
                run += 1
            else:
                run = 1
                start = i
            if run > best:
                best = run
                best_span = [y0 + start, y0 + i]
        return best, best_span

    lb, lspan = runs(left)
    rb, rspan = runs(right)
    jl, jr = np.array(jump_l), np.array(jump_r)
    jumps = np.concatenate([jl, jr]) if (len(jl) + len(jr)) else np.array([0.0])
    return {
        "rows_with_fire": int(len(rows)),
        "left_boundary_rows": int(len(jl)), "right_boundary_rows": int(len(jr)),
        "longest_straight_left_rows": int(lb), "longest_straight_left_span_y": lspan,
        "longest_straight_right_rows": int(rb), "longest_straight_right_span_y": rspan,
        "boundary_luma_step_median": round(float(np.median(jumps)), 2),
        "boundary_luma_step_p90": round(float(np.percentile(jumps, 90)), 2),
        "boundary_luma_step_max": round(float(jumps.max()), 2),
        "boundary_steps_ge25": int((jumps >= 25.0).sum()),
        "boundary_rows_total": int(len(jumps)),
    }


def fire_metrics(fire_only: np.ndarray, final: np.ndarray, roi) -> dict:
    dy = np.clip(luma(fire_only), 0.0, None)
    y = luma(final)
    out = {}
    for thr in (2.0, 4.0, 6.0, 12.0):
        m = dy >= thr
        out[f"area_dy_ge{int(thr)}_px"] = int(m.sum())
    m = dy >= 6.0
    out["area_dy_ge6_pct_of_frame"] = round(float(m.mean() * 100.0), 4)
    out["area_dy_ge6_pct_of_firebox_roi"] = round(float(m[roi[1]:roi[3], roi[0]:roi[2]].mean() * 100.0), 3)
    out["bbox_dy_ge6"] = bbox(m)
    out["bbox_dy_ge12"] = bbox(dy >= 12.0)
    xs = np.nonzero(m)[1]
    ys = np.nonzero(m)[0]
    if len(xs):
        out["width_dy_ge6_px"] = int(xs.max() - xs.min() + 1)
        out["height_dy_ge6_px"] = int(ys.max() - ys.min() + 1)
        out["centroid_xy"] = [round(float(xs.mean()), 1), round(float(ys.mean()), 1)]
    out["contribution_sum_dy"] = round(float(dy.sum()), 1)
    out["contribution_mean_dy_in_mask"] = round(float(dy[m].mean()), 3) if m.any() else 0.0
    out["contribution_p99_dy_in_mask"] = round(float(np.percentile(dy[m], 99)), 3) if m.any() else 0.0
    out["contribution_max_dy"] = round(float(dy.max()), 3)
    out["final_mean_y_in_mask"] = round(float(y[m].mean()), 3) if m.any() else 0.0
    out["final_p95_y_in_mask"] = round(float(np.percentile(y[m], 95)), 3) if m.any() else 0.0
    out["final_p99_9_y_in_mask"] = round(float(np.percentile(y[m], 99.9)), 3) if m.any() else 0.0
    out["final_max_y_in_mask"] = round(float(y[m].max()), 3) if m.any() else 0.0
    out["final_px_y_ge180_in_mask"] = int((y[m] >= 180.0).sum()) if m.any() else 0
    out["final_px_y_ge210_in_mask"] = int((y[m] >= 210.0).sum()) if m.any() else 0
    out["edges"] = straight_edges(dy, thr=10.0)
    out["gradient_edges"] = gradient_runs(dy)
    return out


def gradient_runs(dy: np.ndarray, thresholds=(8, 15, 25, 40)) -> dict:
    """Longest vertical run (consecutive rows at one fixed column) of a strong horizontal
    luma step |d(dy)/dx| >= thr.  Catches straight flank discontinuities that sit inside
    the bloom halo (the outer dy>=10 silhouette alone would miss those).  Note: real
    log-occlusion edges (depth clamp at a log silhouette) also score here in both builds."""
    gx = np.abs(np.diff(dy, axis=1))
    out = {}
    for thr in thresholds:
        m = gx >= thr
        best = (0, 0, 0, 0)
        for x in range(m.shape[1]):
            col = m[:, x]
            if not col.any():
                continue
            # longest consecutive True run in this column
            padded = np.concatenate(([False], col, [False]))
            d = np.diff(padded.astype(np.int8))
            starts = np.nonzero(d == 1)[0]
            ends = np.nonzero(d == -1)[0]
            lens = ends - starts
            k = int(np.argmax(lens))
            if int(lens[k]) > best[0]:
                best = (int(lens[k]), int(x), int(starts[k]), int(ends[k] - 1))
        out[f"max_rows_abs_dx_ge{thr}"] = best[0]
        out[f"max_rows_abs_dx_ge{thr}_at_x_y0_y1"] = list(best[1:])
    return out


def smoke_metrics(smoke_delta: np.ndarray) -> dict:
    """smoke_delta = default_rgb - nosmoke_rgb (float, signed per channel)."""
    dy = luma(smoke_delta)
    pos = dy > 0
    out = {
        "affected_abs_dy_ge2_px": int((np.abs(dy) >= 2.0).sum()),
        "pos_dy_ge2_px": int((dy >= 2.0).sum()),
        "pos_dy_ge5_px": int((dy >= 5.0).sum()),
        "pos_dy_ge10_px": int((dy >= 10.0).sum()),
        "neg_dy_le_minus2_px": int((dy <= -2.0).sum()),
        "max_pos_dy": round(float(dy.max()), 3),
        "min_neg_dy": round(float(dy.min()), 3),
    }
    for t in (2.0, 5.0):
        m = dy >= t
        if m.any():
            out[f"bbox_dy_ge{int(t)}"] = bbox(m)
    m = dy >= 2.0
    if m.any():
        out["mean_dy_pos"] = round(float(dy[m].mean()), 3)
        out["p95_dy_pos"] = round(float(np.percentile(dy[m], 95)), 3)
        out["mean_drgb_pos"] = [round(float(smoke_delta[..., c][m].mean()), 3) for c in range(3)]
        out["sum_dy_pos"] = round(float(dy[m].sum()), 1)
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--base-dir", required=True)
    ap.add_argument("--base-prefix", default="base")
    ap.add_argument("--after-dir", required=True)
    ap.add_argument("--after-prefix", default="after")
    ap.add_argument("--out", required=True)
    ap.add_argument("--burns", default="bt2.5,bt5.0,bt7.0")
    ap.add_argument("--res", default="1600x900,1920x1080")
    args = ap.parse_args()
    bd, ad = Path(args.base_dir).resolve(), Path(args.after_dir).resolve()
    res = {"description": "stage6-fire metrics (sRGB 8-bit, Rec.709 luma)", "frames": {}}
    for burn in args.burns.split(","):
        for r in args.res.split(","):
            w, h = [int(v) for v in r.split("x")]
            roi = firebox_roi(w, h)
            key = f"{burn}@{r}"
            e = {}
            paths = {
                "base_default": bd / f"{args.base_prefix}-{burn}-{r}.png",
                "base_nofire": bd / f"{args.base_prefix}-nofire-{burn}-{r}.png",
                "after_default": ad / f"{args.after_prefix}-{burn}-{r}.png",
                "after_nosmoke": ad / f"{args.after_prefix}-nosmoke-{burn}-{r}.png",
                "after_nofire": ad / f"{args.after_prefix}-nofire-{burn}-{r}.png",
            }
            imgs = {k: (load(p) if p.exists() else None) for k, p in paths.items()}
            if imgs["after_default"] is not None:
                e["after_clip"] = clip_stats(imgs["after_default"], roi)
            if imgs["base_default"] is not None:
                e["base_clip"] = clip_stats(imgs["base_default"], roi)
            if imgs["base_default"] is not None and imgs["base_nofire"] is not None:
                e["base_fire"] = fire_metrics(imgs["base_default"] - imgs["base_nofire"], imgs["base_default"], roi)
            if imgs["after_nosmoke"] is not None and imgs["after_nofire"] is not None:
                e["after_fire"] = fire_metrics(imgs["after_nosmoke"] - imgs["after_nofire"], imgs["after_nosmoke"], roi)
            if imgs["after_default"] is not None and imgs["after_nosmoke"] is not None:
                e["smoke"] = smoke_metrics(imgs["after_default"] - imgs["after_nosmoke"])
            bf, af = e.get("base_fire"), e.get("after_fire")
            if bf and af:
                e["delta"] = {}
                for k in ("area_dy_ge2_px", "area_dy_ge4_px", "area_dy_ge6_px", "area_dy_ge12_px", "contribution_sum_dy",
                          "final_px_y_ge180_in_mask", "final_px_y_ge210_in_mask", "width_dy_ge6_px", "height_dy_ge6_px"):
                    if k in bf and k in af and bf[k]:
                        e["delta"][k + "_pct"] = round((af[k] - bf[k]) / bf[k] * 100.0, 2)
            res["frames"][key] = e
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(res, indent=2), encoding="utf-8")

    # console summary
    for key, e in res["frames"].items():
        print("==", key)
        if "base_clip" in e:
            c = e["base_clip"]
            print(f"  base  clip: any254={c['any_channel_ge254_px']} Y240={c['y_ge_240_px']} all250={c['all_channels_ge250_px']} maxY={c['max_y']:.2f} meanY={c['mean_y']:.2f}")
        if "after_clip" in e:
            c = e["after_clip"]
            print(f"  after clip: any254={c['any_channel_ge254_px']} Y240={c['y_ge_240_px']} all250={c['all_channels_ge250_px']} maxY={c['max_y']:.2f} meanY={c['mean_y']:.2f}")
        for tag in ("base_fire", "after_fire"):
            if tag in e:
                f = e[tag]
                ed = f["edges"]
                print(f"  {tag:10s}: area>=6={f['area_dy_ge6_px']} area>=12={f['area_dy_ge12_px']} bbox={f['bbox_dy_ge6']} sumdY={f['contribution_sum_dy']:.0f} meanY_mask={f['final_mean_y_in_mask']:.1f} p95Y_mask={f['final_p95_y_in_mask']:.1f} pxY>=180={f['final_px_y_ge180_in_mask']}")
                print(f"              edges: straightL={ed.get('longest_straight_left_rows')} {ed.get('longest_straight_left_span_y')} straightR={ed.get('longest_straight_right_rows')} {ed.get('longest_straight_right_span_y')} step median/p90/max={ed.get('boundary_luma_step_median')}/{ed.get('boundary_luma_step_p90')}/{ed.get('boundary_luma_step_max')} steps>=25: {ed.get('boundary_steps_ge25')}/{ed.get('boundary_rows_total')}")
        if "smoke" in e:
            s = e["smoke"]
            print(f"  smoke     : pos>=2={s['pos_dy_ge2_px']} >=5={s['pos_dy_ge5_px']} >=10={s['pos_dy_ge10_px']} neg<=-2={s['neg_dy_le_minus2_px']} mean+={s.get('mean_dy_pos')} p95+={s.get('p95_dy_pos')} max={s['max_pos_dy']} bbox={s.get('bbox_dy_ge2')} dRGB={s.get('mean_drgb_pos')}")
        if "delta" in e:
            print("  delta %   :", e["delta"])
    print("wrote", out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
