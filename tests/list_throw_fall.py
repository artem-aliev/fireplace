"""List selected throw-fall sweep rows (dev helper). Usage: list_throw_fall.py CSV [maxTS]"""
import csv
import sys

rows = list(csv.DictReader(open(sys.argv[1], encoding='utf-8')))
max_ts = float(sys.argv[2]) if len(sys.argv) > 2 else 1e9
for r in rows:
    if float(r.get('FL_TS', 1.35)) > max_ts:
        continue
    if not all(f'fin{k}_absz' in r for k in (10, 11, 12)):
        continue
    print(f"TS={r['FL_TS']:>4} TU={r['FL_TU']:>4} spin={r.get('FL_TSPIN', 0):>3} yaw={r.get('FL_TYAW', 0):>3} placed={r['final_placed']}/{r['final_settled']} "
          f"ownaz=[{float(r['t1_absz']):.2f},{float(r['t2_absz']):.2f},{float(r['t3_absz']):.2f}] "
          f"finaz=[{float(r['fin10_absz']):.2f},{float(r['fin11_absz']):.2f},{float(r['fin12_absz']):.2f}] "
          f"finax=[{float(r['fin10_absx']):.2f},{float(r['fin11_absx']):.2f},{float(r['fin12_absx']):.2f}] "
          f"finay=[{float(r['fin10_absy']):.2f},{float(r['fin11_absy']):.2f},{float(r['fin12_absy']):.2f}] "
          f"pz=[{float(r['t1_pz']):+.3f},{float(r['t2_pz']):+.3f},{float(r['t3_pz']):+.3f}] steps=[{r['t1_steps']},{r['t2_steps']},{r['t3_steps']}] ids=[{r['t1_id']},{r['t2_id']},{r['t3_id']}]")
