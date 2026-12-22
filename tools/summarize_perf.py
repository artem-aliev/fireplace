import re, json, statistics as st
from pathlib import Path
R=Path('reports/stage4-perf')
def parse_baseline(path):
    out=[]
    for ln in Path(path).read_text(encoding='utf-8',errors='replace').splitlines():
        if not ln.startswith('profile:'): continue
        m=re.search(r'frames=(\d+) period=([\d.]+)ms \| cpu ms/frame: advance=([\d.]+) renderWall=([\d.]+) hudGdi=([\d.]+) alphaFix=([\d.]+) dibCopy=([\d.]+) timerWork=([\d.]+) paintBitBlt=([\d.]+)',ln)
        g=re.search(r'gpu ms/frame\(n=\d+\): env=([\d.]+) logs=([\d.]+) fire=([\d.]+) bloom=([\d.]+) comp=([\d.]+) copy=([\d.]+) total=([\d.]+)',ln)
        if not(m and g): continue
        out.append(dict(frames=int(m.group(1)),period_ms=float(m.group(2)),fps=round(1000.0/float(m.group(2)),1),advance_ms=float(m.group(3)),renderWall_ms=float(m.group(4)),hudGdi_ms=float(m.group(5)),alphaFix_ms=float(m.group(6)),memcpy_ms=float(m.group(7)),timerWork_ms=float(m.group(8)),bitblt_ms=float(m.group(9)),env_ms=float(g.group(1)),logs_ms=float(g.group(2)),fire_ms=float(g.group(3)),bloom_ms=float(g.group(4)),comp_ms=float(g.group(5)),copy_ms=float(g.group(6)),gpuTotal_ms=float(g.group(7))))
    return out
def parse_live(path):
    out=[]
    for ln in Path(path).read_text(encoding='utf-8',errors='replace').splitlines():
        if not ln.startswith('profile-live:'): continue
        m=re.search(r'frames=(\d+) period=([\d.]+)ms fps=([\d.]+) \| cpu ms/frame: advance=([\d.]+) submit\(noPresent\)=([\d.]+) presentWait=([\d.]+) loop=([\d.]+) \| hud GDI\+ redraws=(\d+) \(overlay=(\d+) base=(\d+); ([\d.]+)/frame\) avgRedrawMs=([\d.]+) amortizedMs=([\d.]+) max=([\d.]+)',ln)
        g=re.search(r'gpu ms/frame\(n=(\d+)\): env=([\d.]+) logs=([\d.]+) fire=([\d.]+) bloom=([\d.]+) comp=([\d.]+) hudOverlay=([\d.]+) total=([\d.]+)',ln)
        if not(m and g): continue
        out.append(dict(frames=int(m.group(1)),period_ms=float(m.group(2)),fps=float(m.group(3)),advance_ms=float(m.group(4)),submit_ms=float(m.group(5)),presentWait_ms=float(m.group(6)),loop_ms=float(m.group(7)),gdiRedraws=int(m.group(8)),overlayRedraws=int(m.group(9)),baseRedraws=int(m.group(10)),avgRedraw_ms=float(m.group(12)),amortizedGdi_ms=float(m.group(13)),maxRedraw_ms=float(m.group(14)),gpuSamples=int(g.group(1)),env_ms=float(g.group(2)),logs_ms=float(g.group(3)),fire_ms=float(g.group(4)),bloom_ms=float(g.group(5)),comp_ms=float(g.group(6)),hudOverlay_ms=float(g.group(7)),gpuTotal_ms=float(g.group(8))))
    return out
def avg(rows, fields):
    return {f: round(st.mean(r[f] for r in rows),3) for f in fields}
def hb(path):
    out=[]
    for ln in Path(path).read_text(encoding='utf-8',errors='replace').splitlines():
        m=re.search(r'heartbeat: t=([\d.]+)s frames=\d+ fps=([\d.]+)',ln)
        if m: out.append((float(m.group(1)),float(m.group(2))))
    return out
res={}
b=parse_baseline(R/'baseline/profile-live-logs/live-e2e-exe.log')
base_idle=[r for r in b if 0.8<r['env_ms']<1.2 and 5.5<r['fire_ms']<8 and r['logs_ms']>5.5]
base_burn=[r for r in b if r['fire_ms']>10 and r['env_ms']>1.6]
F=['fps','period_ms','renderWall_ms','hudGdi_ms','alphaFix_ms','memcpy_ms','timerWork_ms','bitblt_ms','env_ms','logs_ms','fire_ms','bloom_ms','comp_ms','copy_ms','gpuTotal_ms']
res['baseline_profile_e2e_idle']={'windows':len(base_idle),'avg':avg(base_idle,F),'rows':base_idle}
res['baseline_profile_e2e_burning']={'windows':len(base_burn),'avg':avg(base_burn,F),'rows':base_burn}
res['baseline_profile_e2e_all']=b
res['baseline_dedicated_idle_1440']={'heartbeats':hb(R/'baseline/idle-vsync-1440x810.log')}
res['baseline_dedicated_idle_720']={'heartbeats':hb(R/'baseline/idle-vsync-1280x720.log')}
v=parse_live(R/'final-live-vsync-logs/live-e2e-exe.log')
L=['fps','period_ms','submit_ms','presentWait_ms','amortizedGdi_ms','gdiRedraws','overlayRedraws','baseRedraws','env_ms','logs_ms','fire_ms','bloom_ms','comp_ms','hudOverlay_ms','gpuTotal_ms']
res['final_vsync_e2e_idle_held']={'avg':avg(v[1:5],L),'rows':v[1:5]}
res['final_vsync_e2e_burning']={'windows':6,'avg':avg(v[5:11],L),'rows':v[5:11]}
res['final_vsync_e2e_all']=v
u=parse_live(R/'final-live-uncapped-logs/live-e2e-exe.log')
res['final_uncapped_e2e_idle_held']={'rows':u[1:5]}
res['final_uncapped_e2e_burning']={'windows':6,'avg':avg(u[6:12],L),'rows':u[6:12]}
res['final_uncapped_e2e_all']=u
for nm,p in [('final_vsync_idle_1440',R/'logs/final-idle-vsync-1440x810.log'),('final_uncapped_idle_1440',R/'logs/final-idle-uncapped-1440x810.log'),('final_uncapped_idle_720',R/'logs/final-idle-uncapped-1280x720.log')]:
    rows=parse_live(p); steady=rows[1:]; res[nm]={'avg':avg(steady,L),'rows':steady}
(R/'artifacts/perf-summary.json').write_text(json.dumps(res,indent=2),encoding='utf-8')
for k in ('baseline_profile_e2e_idle','baseline_profile_e2e_burning','final_vsync_e2e_idle_held','final_vsync_e2e_burning','final_uncapped_e2e_burning'):
    print(k,res[k]['avg'])
for k in ('final_vsync_idle_1440','final_uncapped_idle_1440','final_uncapped_idle_720'):
    print(k,res[k]['avg'])
print('baseline idle hb 1440',res['baseline_dedicated_idle_1440']['heartbeats'])
print('baseline idle hb 720',res['baseline_dedicated_idle_720']['heartbeats'])
print('uncapped e2e early fps',[r['fps'] for r in res['final_uncapped_e2e_idle_held']['rows']])

