"""Rank throw-fall sweep CSV rows (dev helper). Usage: analyze_throw_fall.py CSV [topN]"""
import collections
import csv
import sys

rows = list(csv.DictReader(open(sys.argv[1], encoding='utf-8')))
top = int(sys.argv[2]) if len(sys.argv) > 2 else 14
ok = [r for r in rows if float(r['final_placed']) == 3 and float(r['final_settled']) == 3 and all(float(r[f't{k}_inH']) == 1 for k in (1, 2, 3))]
print('rows', len(rows), 'all3ok', len(ok))
def knobs(r):
    return ' '.join(f"{k}={r[k]}" for k in ('FL_TS', 'FL_TU', 'FL_TSPIN', 'FL_TAXIS', 'FL_TYAW') if k in r)
def brief(r, with_steps=True):
    s = f"{knobs(r)} relW={float(r['t1_relW']):.2f} az=[{float(r['t1_absz']):.2f},{float(r['t2_absz']):.2f},{float(r['t3_absz']):.2f}] ax=[{float(r['t1_absx']):.2f},{float(r['t2_absx']):.2f},{float(r['t3_absx']):.2f}] pz=[{float(r['t1_pz']):.3f},{float(r['t2_pz']):.3f},{float(r['t3_pz']):.3f}]"
    if with_steps:
        s += f" steps=[{r['t1_steps']},{r['t2_steps']},{r['t3_steps']}]"
    return s
print('--- sorted by max |axis.z| at own rest')
ok.sort(key=lambda r: max(float(r[f't{k}_absz']) for k in (1, 2, 3)))
for r in ok[:top]:
    print(brief(r))
print('--- sorted by sum |axis.z| at own rest')
ok.sort(key=lambda r: sum(float(r[f't{k}_absz']) for k in (1, 2, 3)))
for r in ok[:min(top, 10)]:
    print(brief(r))
print('--- sorted by sum |axis.z| after later pile relaxation (final ids 10,11,12)')
def fin(r):
    return sum(float(r[f'fin{k}_absz']) for k in (10, 11, 12) if f'fin{k}_absz' in r)
ok.sort(key=fin)
for r in ok[:min(top, 10)]:
    az = [float(r.get(f'fin{k}_absz', -1)) for k in (10, 11, 12)]
    print(f"{knobs(r)} final_az=[{az[0]:.2f},{az[1]:.2f},{az[2]:.2f}] sum={fin(r):.2f} " + brief(r, False))
