import sys, math
sys.path.insert(0, r"experiments/stage4-final/tools")
from proj import Cam

CANDS = [
    ("canonical", dict()),
    ("target x=.42 ty=.28 d=1.7 el=14 zoom=.72", dict(tx=0.42, ty=0.28, dist=1.7, el=14.0, zoom=0.72)),
    ("target x=.42 ty=.28 d=1.8 el=18 zoom=.74", dict(tx=0.42, ty=0.28, dist=1.8, el=18.0, zoom=0.74)),
    ("target x=.45 ty=.28 d=1.9 el=15 zoom=.80 az=4", dict(tx=0.45, ty=0.28, dist=1.9, el=15.0, zoom=0.80, az=4.0)),
    ("target x=.42 ty=.26 d=1.8 el=13 zoom=.78 fov=33 az=4", dict(tx=0.42, ty=0.26, dist=1.8, el=13.0, zoom=0.78, fov=33.0, az=4.0)),
    ("target x=.42 ty=.26 d=1.7 el=12 zoom=.72 fov=33 az=4", dict(tx=0.42, ty=0.26, dist=1.7, el=12.0, zoom=0.72, fov=33.0, az=4.0)),
]

POINTS = {
    'floor origin': (0, 0.03, 0),
    'hearth L wall base': (-0.46, 0.03, 0.0),
    'hearth R wall base': (0.46, 0.03, 0.0),
    'hearth R wall top': (0.46, 0.80, 0.0),
    'arch crown': (0.0, 0.60, 0.035),
    'rack shelf L front': (0.763, 0.24, 0.275),
    'rack shelf R front': (1.437, 0.24, 0.275),
    'rack board L top front': (0.763, 0.60, 0.275),
    'rack board R top front': (1.437, 0.60, 0.275),
    'rack top log tip': (1.10, 0.516, 0.195),
    'rack bottom log L tip': (0.856, 0.303, 0.195),
    'rack bottom log R tip': (1.344, 0.303, 0.195),
    'hearth pile centre': (0.0, 0.12, 0.0),
    'hearth pile top': (0.0, 0.26, 0.0),
}

for name, kw in CANDS:
    cam = Cam(**kw)
    print('==', name)
    for k, v in POINTS.items():
        p = cam.project(*v)
        print('   %-28s (%7.1f, %7.1f)' % (k, p[0], p[1]))
    # horizon: project point far along camera horizontal forward at eye height
    az = math.radians(kw.get('az', 6.0))
    fwd = (-math.sin(az), 0.0, -math.cos(az))
    e = cam.eye
    p = cam.project(e[0] + fwd[0] * 50, e[1], e[2] + fwd[2] * 50)
    print('   horizon logical y=%.1f' % p[1])
    for yp in (0.22, 0.30):
        print('   aim plane y=%.2f hits:' % yp)
        for lx, ly in [(40, 320), (40, 560), (40, 840), (400, 320), (400, 840), (800, 320), (800, 500), (800, 700), (800, 860), (1100, 320), (1100, 500), (1100, 700), (1100, 860), (1300, 320), (1300, 500), (1300, 700), (1300, 860), (1560, 320), (1560, 560), (1560, 840)]:
            try:
                h = cam.hit_y(lx, ly, yp)
                ok = h[2] < 1.0
                print('      logical (%4d,%4d) -> world (%6.3f, %5.2f, %6.3f)%s' % (lx, ly, h[0], h[1], h[2], '' if ok else '  far'))
            except Exception as ex:
                print('      logical (%4d,%4d) -> none' % (lx, ly))
