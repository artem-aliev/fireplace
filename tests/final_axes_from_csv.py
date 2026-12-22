"""Print true final rest axes from sweep CSVs (dev helper). Usage: final_axes_from_csv.py CSV [only3ok]"""
import csv
import sys

rows = list(csv.DictReader(open(sys.argv[1], encoding='utf-8')))
only = len(sys.argv) > 2 and sys.argv[2] == 'only3ok'
out = []
for r in rows:
    if only and not (r.get('final_placed') == '3' and r.get('final_settled') == '3'):
        continue
    fin = []
    for k in (10, 11, 12):
        s = r.get(f'fin{k}_axis')
        if s is None:
            fin.append(None)
            continue
        a = [float(v) for v in s.split(',')]
        fin.append(a)
    if any(a is None for a in fin):
        continue
    az = [abs(a[2]) for a in fin]
    ax = [abs(a[0]) for a in fin]
    ay = [abs(a[1]) for a in fin]
    tag = ' '.join(f"{k}={r[k]}" for k in ('FL_TS', 'FL_TU', 'FL_TSPIN', 'FL_TAXIS', 'FL_TYAW') if k in r)
    out.append((max(az), sum(az), tag, az, ax, ay, r))
for maxaz, sumaz, tag, az, ax, ay, r in sorted(out):
    print(f"{tag}  maxfinaz={maxaz:.2f} sum={sumaz:.2f} fin az=[{az[0]:.2f},{az[1]:.2f},{az[2]:.2f}] ax=[{ax[0]:.2f},{ax[1]:.2f},{ax[2]:.2f}] ay=[{ay[0]:.2f},{ay[1]:.2f},{ay[2]:.2f}] "
          f"own az=[{r['t1_absz']},{r['t2_absz']},{r['t3_absz']}] pz=[{r['t1_pz']},{r['t2_pz']},{r['t3_pz']}]")
