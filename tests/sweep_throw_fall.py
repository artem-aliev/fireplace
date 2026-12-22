"""Stage VI throw-fall sweep driver (development helper, not shipped in exe).

Runs FirelightStage6ThrowFallProbe.exe --summary for a grid of temporary
FL_T* tuning env values and writes one CSV row per combination.
Usage: py -3.12 sweep_throw_fall.py OUT.csv [--spin-yaw ...] [--spin-tumble ...]
"""
import csv
import itertools
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / "bin" / "FirelightStage6ThrowFallProbe.exe"

def flist(name, default):
    if name not in sys.argv:
        return default
    i = sys.argv.index(name)
    return [float(v) for v in sys.argv[i + 1].split(",")]

def per_throw(name, default):
    """Per-throw override: '--name v1,v2,v3' -> list of 3 float lists."""
    if name not in sys.argv:
        return [default]
    i = sys.argv.index(name)
    vals = [[float(v) for v in tri.split(":")] for tri in sys.argv[i + 1].split(",")]
    return vals

NUM = r"([-+]?\d+(?:\.\d+)?)"
SUM_RE = re.compile(r"^SUMMARY throw=(\d+) id=(\d+) restSteps=(\d+) landedStep=(-?\d+) contactStep=(-?\d+) firstContact_t=" + NUM +
                    r" asleep=(\d+) inHearth=(\d+) pos=\(([^)]+)\) axis=\(([^)]+)\) \|az\|=" + NUM + r" \|ax\|=" + NUM + r" \|ay\|=" + NUM +
                    r" apexY=" + NUM + r" maxFlightW=" + NUM + r" wAtFirstContact=" + NUM + r" releaseW=" + NUM + r" placed=(\d+) settled=(\d+) phase=(\d+)")
FIN_RE = re.compile(r"^FINAL id=\s*(\d+) pos=\(([^)]+)\) axis=\(([^)]+)\) \|az\|=" + NUM + r" \|ax\|=" + NUM + r" \|ay\|=" + NUM + r" sleeping=(\d+) inHearth=(\d+)")

def run(env):
    e = os.environ.copy()
    e.update({k: str(v) for k, v in env.items()})
    out = subprocess.run([str(EXE), "--summary"], capture_output=True, text=True, env=e, timeout=120).stdout
    row = {}
    row.update(env)
    row["final_phase"] = -1
    for line in out.splitlines():
        m = SUM_RE.match(line)
        if m:
            k = int(m.group(1))
            p = [float(v) for v in m.group(8).split(",")]
            a = [float(v) for v in m.group(9).split(",")]
            row[f"t{k}_id"] = int(m.group(2)); row[f"t{k}_steps"] = int(m.group(3)); row[f"t{k}_contact"] = int(m.group(5))
            row[f"t{k}_asleep"] = int(m.group(7)); row[f"t{k}_inH"] = int(m.group(8))
            row[f"t{k}_px"], row[f"t{k}_py"], row[f"t{k}_pz"] = [float(v) for v in m.group(9).split(",")]
            row[f"t{k}_ax"], row[f"t{k}_ay"], row[f"t{k}_az"] = [float(v) for v in m.group(10).split(",")]
            row[f"t{k}_absz"] = float(m.group(11)); row[f"t{k}_absx"] = float(m.group(12)); row[f"t{k}_absy"] = float(m.group(13))
            row[f"t{k}_apex"] = float(m.group(14)); row[f"t{k}_maxW"] = float(m.group(15)); row[f"t{k}_wHit"] = float(m.group(16)); row[f"t{k}_relW"] = float(m.group(17))
            row[f"t{k}_placed"] = int(m.group(18)); row[f"t{k}_settled"] = int(m.group(19)); row[f"t{k}_phase"] = int(m.group(20))
        if line.startswith("FINAL phase="):
            m = re.search(r"FINAL phase=(\d+) placed=(\d+) settled=(\d+) asleep=(\d+)", line)
            row["final_phase"], row["final_placed"], row["final_settled"], row["final_asleep"] = map(int, m.groups())
        m = FIN_RE.match(line)
        if m:
            k = int(m.group(1))
            row[f"fin{k}_absz"] = float(m.group(4)); row[f"fin{k}_absx"] = float(m.group(5)); row[f"fin{k}_absy"] = float(m.group(6)); row[f"fin{k}_axis"] = m.group(3)
    return row

def main():
    out = Path(sys.argv[1])
    ts = flist("--ts", [1.35]); tu = flist("--tu", [0.45])
    tspin = flist("--tspin", [2.6]); taxis = flist("--taxis", [0.8]); tyaw = flist("--tyaw", [6.25])
    aimz = flist("--aimz", [None]); aimx = flist("--aimx", [None])
    # envs after the spin knobs: FL_A<n>X / FL_A<n>Z override the scripted aim
    # point; FL_A<n>YAW / FL_A<n>PITCH the scripted orientation.
    ayaw = flist("--aimyaw", [None]); apitch = flist("--aimpitch", [None])
    pz = per_throw("--aimzs", None); px = per_throw("--aimxs", None)
    pyaw = per_throw("--aimyaws", None); ppitch = per_throw("--aimpitches", None)
    rows = []
    for a, b, c, d, e, az, ax, ayw, apt, pza, pxa, pywa, ppa in itertools.product(ts, tu, tspin, taxis, tyaw, aimz, aimx, ayaw, apitch, pz, px, pyaw, ppitch):
        env = {"FL_TS": a, "FL_TU": b, "FL_TSPIN": c, "FL_TAXIS": d, "FL_TYAW": e}
        if az is not None:
            for k in (1, 2, 3): env[f"FL_A{k}Z"] = az
        if ax is not None:
            for k in (1, 2, 3): env[f"FL_A{k}X"] = ax
        if ayw is not None:
            for k in (1, 2, 3): env[f"FL_A{k}YAW"] = ayw
        if apt is not None:
            for k in (1, 2, 3): env[f"FL_A{k}PITCH"] = apt
        # per-throw triples "v1:v2:v3" (one value per throw) take precedence
        for base, tri in (("Z", pza), ("X", pxa), ("YAW", pywa), ("PITCH", ppa)):
            if tri is not None:
                for k in (1, 2, 3): env[f"FL_A{k}{base}"] = tri[k - 1]
        r = run(env); rows.append(r)
        print(f"TS={a} TU={b} spin={c} axis={d} yaw={e} -> phase={r.get('final_phase')} placed={r.get('final_placed')}/{r.get('final_settled')} | " +
              " | ".join(f"t{k}: inH={r.get(f't{k}_inH')} az={r.get(f't{k}_absz')} ax={r.get(f't{k}_absx')} steps={r.get(f't{k}_steps')} relW={r.get(f't{k}_relW')}" for k in (1, 2, 3)), flush=True)
    keys = []
    for r in rows:
        for k in r:
            if k not in keys: keys.append(k)
    with out.open("w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=keys); w.writeheader(); w.writerows(rows)
    print("wrote", out, len(rows), "rows")

if __name__ == "__main__":
    main()
