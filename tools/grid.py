import sys, math
sys.path.insert(0, r"experiments/stage4-final/tools")
from proj import Cam
for name,kw in [("B", dict(tx=0.46,ty=0.25,dist=2.0,el=16.0,zoom=0.68,az=4.0)), ("B2", dict(tx=0.46,ty=0.25,dist=2.0,el=22.0,zoom=0.68,az=4.0)), ("B3", dict(tx=0.46,ty=0.22,dist=1.9,el=20.0,zoom=0.66,az=4.0))]:
    cam=Cam(**kw)
    print("=====", name, kw, "eye", tuple(round(v,3) for v in cam.eye))
    for k,v in {"hearthL":(-0.5,0.03,0.0),"hearthR":(0.5,0.03,0.0),"archcrown":(0,0.58,0.035),"archspringL":(-0.46,0.43,0.035),"archspringR":(0.46,0.43,0.035),"rackLtop":(0.763,0.60,0.275),"rackRtop":(1.437,0.60,0.275),"rackLbot":(0.763,0.24,0.275),"rackRbot":(1.437,0.24,0.275),"pile":(0,0.12,0),"mantelmid":(0.46,0.60,0.105),"mantelL":(0.0,0.60,0.105)}.items():
        p=cam.project(*v); print("   %-14s (%7.1f, %7.1f)" % (k, p[0], p[1]))
    az=math.radians(kw.get("az",6.0)); fwd=(-math.sin(az),0,-math.cos(az)); e=cam.eye
    print("   horizon y=%.1f" % cam.project(e[0]+fwd[0]*100,e[1],e[2]+fwd[2]*100)[1])
    for yp in (0.24, 0.30):
        print("  plane y=%.2f" % yp)
        for ly in (480,540,580,620,660,700,740,780,820,860):
            row=[]
            for lx in (80,300,520,740,960,1180,1400,1540):
                try:
                    h=cam.hit_y(lx,ly,yp)
                    row.append("%5.2f/%5.2f" % (h[0],h[2]) if h[2]<1.3 and h[2]>-1.0 else "   far   ")
                except Exception: row.append("   no    ")
            print("    y=%3d: %s" % (ly, " ".join(row)))
