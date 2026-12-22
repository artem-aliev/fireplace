import sys, math
sys.path.insert(0, r"experiments/stage4-final/tools")
from proj import Cam

CANDS = [
    ("A tx=.44 ty=.26 d=1.9 el=15 zoom=.66 az=4", dict(tx=0.44, ty=0.26, dist=1.9, el=15.0, zoom=0.66, az=4.0)),
    ("B tx=.46 ty=.25 d=2.0 el=16 zoom=.68 az=4 fov=31", dict(tx=0.46, ty=0.25, dist=2.0, el=16.0, zoom=0.68, az=4.0)),
    ("C tx=.48 ty=.25 d=2.0 el=14 zoom=.66 az=3 fov=31", dict(tx=0.48, ty=0.25, dist=2.0, el=14.0, zoom=0.66, az=3.0)),
    ("D tx=.46 ty=.24 d=1.95 el=15 zoom=.645 az=3", dict(tx=0.46, ty=0.24, dist=1.95, el=15.0, zoom=0.645, az=3.0)),
    ("E tx=.5 ty=.25 d=2.1 el=15 zoom=.68 az=3 fov=29", dict(tx=0.5, ty=0.25, dist=2.1, el=15.0, zoom=0.68, az=3.0, fov=29.0)),
]
POINTS = {
    'hearth L base': (-0.50, 0.03, 0.0), 'hearth R base': (0.50, 0.03, 0.0), 'hearth R top': (0.50, 0.80, 0.0),
    'arch spring L': (-0.46, 0.43, 0.035), 'arch spring R': (0.46, 0.43, 0.035), 'arch crown': (0.0, 0.58, 0.035),
    'mantel bot right end (1.2,0.57,0.1)': (1.2, 0.57, 0.1),
    'rack shelf LF': (0.763, 0.24, 0.275), 'rack shelf RF': (1.437, 0.24, 0.275),
    'rack shelf RF back': (1.437, 0.24, -0.245),
    'rack board L top F': (0.763, 0.60, 0.275), 'rack board R top F': (1.437, 0.60, 0.275),
    'rack board R top B': (1.437, 0.60, -0.245),
    'rack top log tip': (1.10, 0.516, 0.195), 'rack top log butt': (1.10, 0.516, -0.22),
    'rack bottom L tip': (0.856, 0.303, 0.195), 'rack bottom R tip': (1.344, 0.303, 0.195),
    'pile centre': (0.0, 0.12, 0.0), 'pile top': (0.0, 0.26, 0.0),
}
for name, kw in CANDS:
    cam = Cam(**kw)
    print('==', name)
    for k, v in POINTS.items():
        p = cam.project(*v)
        print('   %-38s (%7.1f, %7.1f)' % (k, p[0], p[1]))
    for yp in (0.26, 0.32):
        print('   aim plane y=%.2f hits:' % yp)
        for lx, ly in [(40, 200), (40, 500), (40, 860), (400, 200), (400, 500), (400, 860), (800, 200), (800, 500), (800, 700), (800, 860), (1100, 500), (1100, 700), (1100, 860), (1300, 500), (1300, 700), (1300, 860), (1560, 500), (1560, 700), (1560, 860)]:
            h = cam.hit_y(lx, ly, yp)
            print('      (%4d,%4d) -> (%6.3f, %5.2f, %6.3f)%s' % (lx, ly, h[0], h[1], h[2], '' if h[2] < 0.9 else '  far'))
