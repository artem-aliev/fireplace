"""Collect the Stage VI throw-fall measurements into one JSON + Markdown table.

Run: py -3.12 experiments/stage6-throw/tools/throw_metrics.py
Reads only files in reports/stage6-throw/ (probe output, capture logs, live logs).
"""
from __future__ import annotations

import json
import math
import re
from pathlib import Path

WS = Path(__file__).resolve().parents[3]
REP = WS / "reports" / "stage6-throw"
OUT = REP / "artifacts"
CAM_RIGHT = (0.997564, 0.0, -0.069756)


def vec(s: str):
    return [float(v) for v in s.split(",")]


def norm(a):
    return math.sqrt(sum(v * v for v in a))


def axis_from_quat(q):
    x, y, z, w = q
    # body +Y rotated by q (x,y,z,w): R(q) * (0,1,0)
    return [2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)]


def quat_angle(qa, qb):
    dot = abs(sum(a * b for a, b in zip(qa, qb)))
    return 2.0 * math.acos(min(1.0, dot))


def read_text_smart(path: Path) -> str:
    """PowerShell '>' redirection on Windows writes UTF-16LE with a BOM."""
    raw = path.read_bytes()
    if raw[:2] in (b"\xff\xfe", b"\xfe\xff"):
        return raw.decode("utf-16", errors="replace")
    return raw.decode("utf-8", errors="replace")


def parse_probe(path: Path):
    out = {"release": [], "frames": {}, "summary": [], "final": {}}
    for line in read_text_smart(path).splitlines():
        m = re.match(r"^RELEASE throw=(\d+) id=(\d+) v=\(([^)]+)\) \|v\|=([\d.]+) w=\(([^)]+)\) \|w\|=([\d.]+)", line)
        if m:
            k = int(m.group(1))
            v, w = vec(m.group(3)), vec(m.group(5))
            ax = None
            out["release"].append({"throw": k, "id": int(m.group(2)), "v": v, "speed": float(m.group(4)), "w": w, "angSpeed": float(m.group(6))})
        m = re.match(r"^FRAME (\w+)\s+throw-step=\s*(\d+) t=([\d.]+) id=\s*(\d+) pos=\(([^)]+)\) v=\(([^)]+)\) \|v\|=([\d.]+) w=\(([^)]+)\) \|w\|=([\d.]+) wVert=([-+\d.]+) wTumble=([-+\d.]+) wRoll=([-+\d.]+) axis=\(([^)]+)\)", line)
        if m:
            tag, step = m.group(1), int(m.group(2))
            out["frames"].setdefault(str(step), []).append({
                "tag": tag, "step": step, "t": float(m.group(3)), "id": int(m.group(4)),
                "pos": vec(m.group(5)), "v": vec(m.group(6)), "speed": float(m.group(7)),
                "w": vec(m.group(8)), "angSpeed": float(m.group(9)), "wVert": float(m.group(10)),
                "wTumble": float(m.group(11)), "wRoll": float(m.group(12)), "axis": vec(m.group(13)),
            })
        m = re.match(r"^SUMMARY throw=(\d+) id=(\d+) restSteps=(\d+) landedStep=(-?\d+) contactStep=(-?\d+) firstContact_t=([-\d.]+) asleep=(\d) inHearth=(\d) pos=\(([^)]+)\) axis=\(([^)]+)\) \|az\|=([\d.]+) \|ax\|=([\d.]+) \|ay\|=([\d.]+) apexY=([\d.]+) maxFlightW=([\d.]+) wAtFirstContact=([\d.]+) releaseW=([\d.]+) placed=(\d+) settled=(\d+) phase=(\d+)", line)
        if m:
            out["summary"].append({
                "throw": int(m.group(1)), "id": int(m.group(2)), "restSteps": int(m.group(3)), "contactStep": int(m.group(5)),
                "firstContact_t": float(m.group(6)), "asleep": int(m.group(7)), "inHearth": int(m.group(8)),
                "pos": vec(m.group(9)), "axis": vec(m.group(10)), "absZ": float(m.group(11)), "absX": float(m.group(12)),
                "absY": float(m.group(13)), "apexY": float(m.group(14)), "releaseW": float(m.group(17)),
                "placed": int(m.group(18)), "settled": int(m.group(19)), "phase": int(m.group(20)),
            })
        m = re.match(r"^FINAL id=\s*(\d+) pos=\(([^)]+)\) axis=\(([^)]+)\) \|az\|=([\d.]+) \|ax\|=([\d.]+) \|ay\|=([\d.]+) sleeping=(\d) inHearth=(\d)", line)
        if m:
            out["final"][m.group(1)] = {"pos": vec(m.group(2)), "axis": vec(m.group(3)), "absZ": float(m.group(4)),
                                        "absX": float(m.group(5)), "absY": float(m.group(6)),
                                        "sleeping": int(m.group(7)), "inHearth": int(m.group(8))}
    return out


def f12_poses(log_text: str):
    """Return the F12 blocks: list of (state line, {id: pose})."""
    blocks = []
    cur = None
    for line in log_text.splitlines():
        if line.startswith("F12 state:"):
            cur = {"state": line, "poses": {}}
            blocks.append(cur)
        elif cur is not None and line.startswith("  F12 pose id="):
            m = re.match(r"  F12 pose id=\s*(\d+) pos=\(([^)]+)\) quat=\(([^)]+)\) vel=\(([^)]+)\) held=(\d) inWorld=(\d) sleeping=(\d)(?: angVel=\(([^)]+)\))?", line)
            if m:
                cur["poses"][int(m.group(1))] = {
                    "pos": vec(m.group(2)), "quat": vec(m.group(3)), "vel": vec(m.group(4)),
                    "held": int(m.group(5)), "inWorld": int(m.group(6)), "sleeping": int(m.group(7)),
                    "angVel": vec(m.group(8)) if m.group(8) else None,
                }
        elif line.startswith("heartbeat:") or line.startswith("F12 saved"):
            cur = None
    return blocks


def live_throw_summary(log_path: Path, baseline: bool):
    text = read_text_smart(log_path)
    rel = [ln for ln in text.splitlines() if ln.startswith("release(click):")][0]
    m = re.search(r"release\(click\): id=(\d+) v=\(([^)]+)\) w=\(([^)]+)\) from=\(([^)]+)\) yaw=([-\d.]+) pitch=([-\d.]+)", rel)
    blocks = f12_poses(text)
    held = None
    mid = None
    landed = None
    for b in blocks:
        p = b["poses"].get(11)
        if p is None:
            continue
        if p["held"] == 1 and held is None and "aim=(0.100" in b["state"]:
            held = {"state": b["state"], "pose": p}
        if p["held"] == 0 and p["sleeping"] == 0 and mid is None:
            mid = {"state": b["state"], "pose": p}
        if p["held"] == 0 and p["sleeping"] == 1 and landed is None:
            landed = {"state": b["state"], "pose": p}
    step = lambda st: int(re.search(r"step=(\d+)", st).group(1))
    res = {"releaseLine": rel, "release": {"id": int(m.group(1)), "v": vec(m.group(2)), "w": vec(m.group(3)), "from": vec(m.group(4))}}
    if held and mid:
        a0 = axis_from_quat(held["pose"]["quat"])
        a1 = axis_from_quat(mid["pose"]["quat"])
        dstep = step(mid["state"]) - step(held["state"])
        ang = math.degrees(quat_angle(held["pose"]["quat"], mid["pose"]["quat"]))
        # rewind: held F12 may be a few frames before release; use release step from the "after release" line
        mrel = re.search(r"after release:.*?step=(\d+)", text)
        rel_step = int(mrel.group(1)) if mrel else None
        res["heldF12"] = {"step": step(held["state"]), "quat": held["pose"]["quat"], "axis": a0}
        res["midF12"] = {"step": step(mid["state"]), "sinceReleaseSteps": step(mid["state"]) - rel_step if rel_step else None,
                         "quat": mid["pose"]["quat"], "axis": a1, "pos": mid["pose"]["pos"], "vel": mid["pose"]["vel"],
                         "angVel": mid["pose"]["angVel"], "angSpeed": norm(mid["pose"]["angVel"]) if mid["pose"]["angVel"] else None,
                         "axisTurnDeg": math.degrees(math.acos(max(-1.0, min(1.0, sum(x * y for x, y in zip(a0, a1)))))),
                         "quatTurnDeg": ang}
        if not baseline:
            # quaternion-derived mean angular speed over sinceReleaseSteps (for cross-check)
            res["midF12"]["quatDerivedMeanRateRadPerSec"] = ang * math.pi / 180.0 / ((step(mid["state"]) - rel_step) / 60.0)
    if landed:
        a = axis_from_quat(landed["pose"]["quat"])
        res["landedF12"] = {"step": step(landed["state"]), "quat": landed["pose"]["quat"], "axis": a,
                            "absZ": abs(a[2]), "absX": abs(a[0]), "absY": abs(a[1]), "pos": landed["pose"]["pos"]}
    return res


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    before = parse_probe(REP / "probe-baseline.txt")
    after = parse_probe(REP / "probe-final.txt")
    data = {
        "note": "Stage VI throw-fall: baseline = stage5-final snapshot, after = experiments/stage6-throw final. Angles in degrees, w in rad/s, v in m/s; 60 Hz fixed steps.",
        "baseline_probe": before, "after_probe": after,
        "live_baseline_vsync": live_throw_summary(WS / "reports/stage5-final/live/final-vsync-logs/live-e2e-exe.log", True),
        "live_after": live_throw_summary(REP / "live-logs/primary/live-e2e-exe.log", False),
    }
    (OUT / "throw-metrics.json").write_text(json.dumps(data, indent=2), encoding="utf-8")

    L = []
    L.append("| throw | BEFORE release w=(wx,wy,wz) rad/s | \\|w\\| | AFTER release w=(wx,wy,wz) rad/s | \\|w\\| | BEFORE v m/s | AFTER v m/s |")
    L.append("|---|---|---|---|---|---|---|")
    for b, a in zip(before["release"], after["release"]):
        L.append(f"| {b['throw']} (id {b['id']}) | ({b['w'][0]:+.3f}, {b['w'][1]:+.3f}, {b['w'][2]:+.3f}) | {b['angSpeed']:.2f} | ({a['w'][0]:+.3f}, {a['w'][1]:+.3f}, {a['w'][2]:+.3f}) | {a['angSpeed']:.2f} | ({b['v'][0]:+.3f}, {b['v'][1]:+.3f}, {b['v'][2]:+.3f}) | ({a['v'][0]:+.3f}, {a['v'][1]:+.3f}, {a['v'][2]:+.3f}) |")
    L.append("")
    L.append("| throw | rest axis BEFORE (|axis.z|) | rest axis AFTER (|axis.z|) | AFTER \\|axis.x\\| / \\|axis.y\\| | first contact BEFORE→AFTER (s) | steps to sleep BEFORE→AFTER | apex Y BEFORE→AFTER (m) |")
    L.append("|---|---|---|---|---|---|---|")
    for b, a in zip(before["summary"], after["summary"]):
        L.append(f"| {b['throw']} (id {b['id']}) | ({b['axis'][0]:+.3f},{b['axis'][1]:+.3f},{b['axis'][2]:+.3f}) ({b['absZ']:.3f}) | ({a['axis'][0]:+.3f},{a['axis'][1]:+.3f},{a['axis'][2]:+.3f}) ({a['absZ']:.3f}) | {a['absX']:.3f} / {a['absY']:.3f} | {b['firstContact_t']:.3f}→{a['firstContact_t']:.3f} | {b['restSteps']}→{a['restSteps']} | {b['apexY']:.4f}→{a['apexY']:.4f} |")
    L.append("")
    L.append("| final ready pile id | BEFORE axis (|axis.z|, |axis.y|) | AFTER axis (|axis.z|, |axis.y|) |")
    L.append("|---|---|---|")
    for k in ("10", "11", "12"):
        b, a = before["final"][k], after["final"][k]
        L.append(f"| {k} | ({b['axis'][0]:+.3f},{b['axis'][1]:+.3f},{b['axis'][2]:+.3f}) ({b['absZ']:.3f}, {b['absY']:.3f}) | ({a['axis'][0]:+.3f},{a['axis'][1]:+.3f},{a['axis'][2]:+.3f}) ({a['absZ']:.3f}, {a['absY']:.3f}) |")
    (OUT / "throw-tables.md").write_text("\n".join(L) + "\n", encoding="utf-8")
    print("\n".join(L))

    lb, la = data["live_baseline_vsync"], data["live_after"]
    print("\nLIVE F12 baseline midflight:", json.dumps(lb.get("midF12")), "\n held:", json.dumps(lb.get("heldF12")))
    print("LIVE F12 after midflight:", json.dumps(la.get("midF12")), "\n held:", json.dumps(la.get("heldF12")))


if __name__ == "__main__":
    main()
