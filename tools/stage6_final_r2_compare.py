"""Compare merged r2 added light against the archived merged r1 frames/metrics.

Inputs:
  reports/stage6-final/archive-r1/metrics.json    (merged r1: light calibration 98BF4255 branch era)
  reports/stage6-final/artifacts/metrics.json    (current merged r2)

For each ROI, "added light" is default meanY - same-exe zero-new-light fallback
meanY. The ratio r2_added / r1_added measures how much of the r1 bounce/GGX/sheen
energy remains after the round64 tune. Writes artifacts/r2-vs-r1-light.json.
"""
from __future__ import annotations

import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
WS = HERE.parents[2]
REP = WS / "reports" / "stage6-final"
R1 = REP / "archive-r1" / "metrics.json"
R2 = REP / "artifacts" / "metrics.json"
OUT = REP / "artifacts" / "r2-vs-r1-light.json"


def main() -> int:
    a = json.loads(R1.read_text(encoding="utf-8"))["light_ablation"]
    b = json.loads(R2.read_text(encoding="utf-8"))["light_ablation"]
    out = {"note": "same-exe ablation: default - zero-new-light fallback. Added light = after.meanY - before.meanY. r2/r1 < 1 means r2 adds less light. r1 frames are archived under captures/r1-merged; r1 HUD caption differs, which is immaterial to the ROI added-light subtraction.",
           "pairs": {}}
    rois = ["full_frame", "backwall_upper", "backwall_lower", "left_reveal", "vault", "hearth_front", "logs", "mantel_soffit", "facade_left_control", "facade_above_control"]
    for bt in ("bt2.5-1600x900", "bt5.0-1600x900", "bt7.0-1600x900"):
        rec = {"r1": {}, "r2": {}}
        for tag, src in (("r1", a[bt]["rois"]), ("r2", b[bt]["rois"])):
            for roi in rois:
                before, after = src[roi]["before"]["meanY"], src[roi]["after"]["meanY"]
                rec[tag][roi] = {"fallback_meanY": before, "default_meanY": after, "added_meanY": round(after - before, 3)}
        for roi in rois:
            r1_add, r2_add = rec["r1"][roi]["added_meanY"], rec["r2"][roi]["added_meanY"]
            rec["r2"][roi]["added_vs_r1_ratio"] = round(r2_add / r1_add, 4) if abs(r1_add) > 1e-6 else None
            rec["r2"][roi]["added_reduction_pct"] = round(100.0 * (1.0 - r2_add / r1_add), 2) if abs(r1_add) > 1e-6 else None
        rec["r2"]["firebox_interior_added"] = {
            "r1_added_meanY": round(a[bt]["firebox_interior_meanY"]["delta"], 3),
            "r2_added_meanY": round(b[bt]["firebox_interior_meanY"]["delta"], 3),
            "ratio_r2_over_r1": round(b[bt]["firebox_interior_meanY"]["delta"] / a[bt]["firebox_interior_meanY"]["delta"], 4),
            "reduction_pct": round(100.0 * (1.0 - b[bt]["firebox_interior_meanY"]["delta"] / a[bt]["firebox_interior_meanY"]["delta"]), 2),
        }
        out["pairs"][bt] = rec
    OUT.write_text(json.dumps(out, indent=2), encoding="utf-8")
    print("wrote", OUT)
    for bt, rec in out["pairs"].items():
        print(f"== {bt} ==")
        for roi in rois + ["firebox_interior_added"]:
            if roi == "firebox_interior_added":
                x = rec["r2"][roi]
                print(f"  {roi:22s} r1_added={x['r1_added_meanY']:+7.3f} r2_added={x['r2_added_meanY']:+7.3f} ratio={x['ratio_r2_over_r1']:.4f} reduction={x['reduction_pct']:.2f}%")
            else:
                r1, r2 = rec["r1"][roi], rec["r2"][roi]
                print(f"  {roi:22s} r1 {r1['fallback_meanY']:6.2f}->{r1['default_meanY']:6.2f} add {r1['added_meanY']:+6.3f} | r2 {r2['fallback_meanY']:6.2f}->{r2['default_meanY']:6.2f} add {r2['added_meanY']:+6.3f} ratio={r2['added_vs_r1_ratio']} ({r2['added_reduction_pct']}% less)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
