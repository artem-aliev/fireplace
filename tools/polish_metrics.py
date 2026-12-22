"""Stage IV visual-polish metrics (framing + image statistics), before vs after.

Run with the bundled Python (Pillow + numpy):
  <deps>/python.exe experiments/stage4-final/tools/polish_metrics.py

Writes reports/stage4-polish/metrics.json and prints a compact table.
All numbers are measured from the actual deterministic PNGs (1600x900) and from
the same projection model the renderer uses (tools/proj.py).
"""
from __future__ import annotations

import json
import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
WS = ROOT.parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from proj import Cam  # noqa: E402

BEFORE_DIR = WS / "reports" / "stage4-final" / "artifacts"
AFTER_DIR = WS / "reports" / "stage4-polish" / "artifacts"
OUT = WS / "reports" / "stage4-polish" / "metrics.json"

BEFORE_CAM = dict(az=4.0, el=16.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=0.68)
WIDE_CAM = dict(az=2.0, el=15.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=0.86, offx=46.5396, offy=218.5090)
HERO_CAM = dict(az=2.0, el=15.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=1.24, offx=174.8489, offy=-23.4069)

STATES = [
    ("empty", "cap-empty-1600x900.png"),
    ("held", "cap-held-1600x900.png"),
    ("flight", "cap-flight-1600x900.png"),
    ("ready", "cap-ready-1600x900.png"),
    ("burning_bt2.5", "cap-burning-bt2.5-1600x900.png"),
    ("burning_bt5.0", "cap-burning-bt5.0-1600x900.png"),
    ("burned", "cap-burned-1600x900.png"),
]


def bbox(cam: Cam, pts: list[tuple[float, float, float]]) -> list[float]:
    q = [cam.project(*p) for p in pts]
    xs = [v[0] for v in q]
    ys = [v[1] for v in q]
    return [min(xs), min(ys), max(xs), max(ys)]


def framing() -> dict:
    cams = {"before": Cam(**BEFORE_CAM), "after_wide": Cam(**WIDE_CAM), "after_hero": Cam(**HERO_CAM)}
    hearth_floor = [(-0.465, 0.012, 0.14), (0.465, 0.012, 0.14)]
    hearth_mid = [(-0.465, 0.40, 0.0), (0.465, 0.40, 0.0)]
    # rack colliders (static boxes 1010..1014) + render-only legs (visual footprint)
    rack_boxes = [
        (0.763, 0.205, -0.245), (1.437, 0.205, -0.245), (0.763, 0.24, 0.275), (1.437, 0.24, 0.275),
        (0.763, 0.24, -0.245), (1.437, 0.24, -0.245), (0.763, 0.60, 0.275), (1.437, 0.60, 0.275),
        (0.763, 0.60, -0.245), (1.437, 0.60, -0.245), (1.437, 0.24, 0.275),
    ]
    rack_legs = [(0.802, 0.0, 0.25), (1.423, 0.0, 0.25), (0.802, 0.0, -0.22), (1.423, 0.0, -0.22),
                 (0.802, 0.24, 0.25), (1.423, 0.24, 0.25), (0.802, 0.60, 0.275), (1.423, 0.60, 0.275)]
    out = {}
    for name, cam in cams.items():
        fl = cam.project(*hearth_floor[0]); fr = cam.project(*hearth_floor[1])
        ml = cam.project(*hearth_mid[0]); mr = cam.project(*hearth_mid[1])
        mantel = cam.project(0.0, 0.68, 0.05)
        wall98 = cam.project(0.46, 0.98, 0.0)
        wall105 = cam.project(0.46, 1.05, 0.0)
        rb = bbox(cam, rack_boxes)
        rl = bbox(cam, rack_legs)
        pick = cam.project(1.10, 0.49, 0.08)
        out[name] = {
            "hearth_floor_width_px": round(fr[0] - fl[0], 1),
            "hearth_floor_share_of_1600": round((fr[0] - fl[0]) / 1600.0, 3),
            "hearth_mid_width_px": round(mr[0] - ml[0], 1),
            "hearth_floor_left_px": round(fl[0], 1),
            "hearth_floor_right_px": round(fr[0], 1),
            "mantel_top_v_px": round(mantel[1], 1),
            "wall_above_mantel_share_of_900": round(mantel[1] / 900.0, 3),
            "wall_y0.98_v_px": round(wall98[1], 1),
            "wall_y1.05_v_px": round(wall105[1], 1),
            "rack_collider_bbox": [round(v, 1) for v in rb],
            "rack_visual_bbox_incl_legs": [round(v, 1) for v in rl],
            "rack_right_edge_px": round(max(rb[2], rl[2]), 1),
            "rack_bottom_px": round(rl[3], 1),
            "pick_point_logical": [round(pick[0], 1), round(pick[1], 1)],
            "camera_eye": [round(v, 4) for v in cam.eye],
        }
    out["ratios_wide_vs_before"] = {
        "hearth_floor_width_x": round(out["after_wide"]["hearth_floor_width_px"] / out["before"]["hearth_floor_width_px"], 3),
        "wall_above_mantel_x": round(out["after_wide"]["mantel_top_v_px"] / out["before"]["mantel_top_v_px"], 3),
    }
    out["ratios_hero_vs_before"] = {
        "hearth_floor_width_x": round(out["after_hero"]["hearth_floor_width_px"] / out["before"]["hearth_floor_width_px"], 3),
        "wall_above_mantel_x": round(out["after_hero"]["mantel_top_v_px"] / out["before"]["mantel_top_v_px"], 3),
    }
    return out


def chroma_stats(rgb: np.ndarray) -> dict:
    """rgb: (h,w,3) uint8 -> mean RGB, HSV saturation, luma (0..255)."""
    a = rgb.astype(np.float32)
    r, g, b = a[..., 0], a[..., 1], a[..., 2]
    mx = a.max(axis=2); mn = a.min(axis=2)
    sat = np.where(mx > 0, (mx - mn) / np.maximum(mx, 1.0), 0.0)
    luma = 0.2126 * r + 0.7152 * g + 0.0722 * b
    return {"mean_rgb": [round(float(r.mean()), 1), round(float(g.mean()), 1), round(float(b.mean()), 1)],
            "mean_luma": round(float(luma.mean()), 1),
            "mean_hsv_saturation": round(float(sat.mean()), 3),
            "p95_luma": round(float(np.percentile(luma, 95)), 1),
            "frac_luma_gt_200": round(float((luma > 200).mean()), 4)}


def images() -> dict:
    out = {}
    cams = {"before": Cam(**BEFORE_CAM), "wide": Cam(**WIDE_CAM), "hero": Cam(**HERO_CAM)}
    for state, fn in STATES:
        cam_name = "hero" if state in ("burning_bt2.5", "burning_bt5.0", "burned") else "wide"
        cam = cams[cam_name]
        entry = {}
        for tag, d in (("before", BEFORE_DIR), ("after", AFTER_DIR)):
            im = Image.open(d / fn).convert("RGB")
            a = np.asarray(im)
            c = cams["before"] if tag == "before" else cam
            whole = chroma_stats(a)
            # rack ROI: projected collider bbox, inset 12 % horizontally / 8 % vertically
            r0, r1 = c.project(0.763, 0.60, 0.275), c.project(1.437, 0.205, -0.245)
            x0, x1 = sorted((r0[0], r1[0])); y0, y1 = 340.0, 852.0
            ix = (x1 - x0) * 0.10; iy = (y1 - y0) * 0.06
            rroi = a[int(y0 + iy):int(y1 - iy), int(x0 + ix):int(x1 - ix)]
            rack = chroma_stats(rroi)
            entry[tag] = {"whole": whole, "rack_roi": rack, "rack_roi_rect": [round(x0 + ix), round(y0 + iy), round(x1 - ix), round(y1 - iy)]}
            if state.startswith("burning") or state == "burned":
                # firebox ROI from the hearth interior projection (x +-0.465, y 0.02..0.66, z -0.45..0.14)
                pts = [c.project(x, y, z) for x in (-0.465, 0.465) for y in (0.02, 0.66) for z in (-0.45, 0.14)]
                fx0 = min(p[0] for p in pts); fx1 = max(p[0] for p in pts)
                fy0 = min(p[1] for p in pts); fy1 = max(p[1] for p in pts)
                # clip away the HUD hint strip at the bottom
                fy1 = min(fy1, 850.0)
                fx0 = max(fx0, 0.0); fx1 = min(fx1, 1600.0); fy0 = max(fy0, 0.0)
                roi = a[int(fy0):int(fy1), int(fx0):int(fx1)].astype(np.float32)
                rr, gg, bb = roi[..., 0], roi[..., 1], roi[..., 2]
                mx = roi.max(axis=2); mn = roi.min(axis=2)
                sat = np.where(mx > 0, (mx - mn) / np.maximum(mx, 1.0), 0.0)
                luma = 0.2126 * rr + 0.7152 * gg + 0.0722 * bb
                # flame-ish pixels: strongly red/orange and bright, clearly more red than blue
                fire = (rr > 185) & (gg > 95) & (rr > bb * 1.45 + 20)
                # deep charcoal / ash: dark pixels
                char = (luma < 95) & (sat < 0.55)
                entry[tag]["firebox_roi"] = [round(fx0), round(fy0), round(fx1), round(fy1)]
                entry[tag]["firebox_area_px"] = int((fx1 - fx0) * (fy1 - fy0))
                entry[tag]["firebox_fire_pixel_count"] = int(fire.sum())
                entry[tag]["firebox_fire_pixel_fraction"] = round(float(fire.mean()), 4)
                entry[tag]["firebox_dark_char_fraction"] = round(float(char.mean()), 4)
                entry[tag]["firebox_mean_luma"] = round(float(luma.mean()), 1)
        out[state] = entry
    return out


def throws() -> dict:
    """World-space long axis of the three thrown logs at rest, from the Jolt
    quaternions logged by the deterministic ready capture.  |axis.z| = 1 means
    the log points straight at the viewer (clean butt disc); |axis.x| = 1 means
    it lies sideways across the view."""
    import re
    res: dict = {}
    for tag, d in (("before", WS / "reports" / "stage4-final" / "logs" / "cap-ready-1600x900.log"),
                   ("after", WS / "reports" / "stage4-polish" / "logs" / "cap-ready-1600x900.log")):
        rows = {}
        for ln in d.read_text(errors="replace").splitlines():
            m = re.search(r"pose id=\s*(\d+) pos=\(([^)]+)\) quat=\(([^)]+)\)", ln)
            if m and int(m.group(1)) in (10, 11, 12):
                x, y, z, w = [float(v) for v in m.group(3).split(",")]
                axis = (2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x))
                rows[int(m.group(1))] = {"pos": [round(float(v), 4) for v in m.group(2).split(",")],
                                         "quat": [round(v, 5) for v in (x, y, z, w)],
                                         "axis": [round(v, 3) for v in axis],
                                         "abs_axis_z": round(abs(axis[2]), 3), "abs_axis_x": round(abs(axis[0]), 3)}
        res[tag] = rows
    res["summary"] = {}
    for tag in ("before", "after"):
        r = res[tag]
        res["summary"][tag] = {"max_abs_axis_z": max(v["abs_axis_z"] for v in r.values()),
                               "sum_abs_axis_z": round(sum(v["abs_axis_z"] for v in r.values()), 3),
                               "min_abs_axis_x": min(v["abs_axis_x"] for v in r.values())}
    return res


def main() -> int:
    res = {"framing": framing(), "throws": throws(), "images": images()}
    OUT.write_text(json.dumps(res, indent=2), encoding="utf-8")
    f = res["framing"]
    for k in ("before", "after_wide", "after_hero"):
        x = f[k]
        print(f"{k:11s} hearth_floor_w={x['hearth_floor_width_px']:6.1f}px mantel_v={x['mantel_top_v_px']:6.1f} wall98_v={x['wall_y0.98_v_px']:6.1f} rack_right={x['rack_right_edge_px']:6.1f} rack_bottom={x['rack_bottom_px']:6.1f} pick={x['pick_point_logical']}")
    print("ratios wide vs before:", f["ratios_wide_vs_before"], "hero vs before:", f["ratios_hero_vs_before"])
    th = res["throws"]
    for tag in ("before", "after"):
        print(f"throws {tag:6s}: " + "  ".join(f"id{i}: axis={tuple(v['axis'])} |z|={v['abs_axis_z']:.3f} |x|={v['abs_axis_x']:.3f}" for i, v in th[tag].items()))
    print("throws summary:", th["summary"])
    for state, e in res["images"].items():
        b, a = e["before"], e["after"]
        print(f"{state:14s} rack luma {b['rack_roi']['mean_luma']:5.1f}->{a['rack_roi']['mean_luma']:5.1f} rack sat {b['rack_roi']['mean_hsv_saturation']:.3f}->{a['rack_roi']['mean_hsv_saturation']:.3f}", end="")
        if "firebox_roi" in b:
            print(f" | firebox px {b['firebox_area_px']}->{a['firebox_area_px']} fire px {b['firebox_fire_pixel_count']}->{a['firebox_fire_pixel_count']} ({b['firebox_fire_pixel_fraction']*100:.2f}%->{a['firebox_fire_pixel_fraction']*100:.2f}%) dark% {b['firebox_dark_char_fraction']*100:.1f}->{a['firebox_dark_char_fraction']*100:.1f}")
        else:
            print()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
