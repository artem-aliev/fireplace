"""Replica of FinalRenderer::updateCamera() (stage3-final) to plan framing.

row-major matrices, row vectors (v * M), RH look-at / perspective like DirectXMath.
Coordinates: metres, +Y up, camera on +Z side looking toward -Z.
"""
import math
import sys


def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def norm(a):
    l = math.sqrt(dot(a, a)); return (a[0] / l, a[1] / l, a[2] / l)
def mul4(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]
def xform(p, m):
    v = [p[0], p[1], p[2], 1.0]
    return tuple(sum(v[k] * m[k][j] for k in range(4)) for j in range(4))


def look_at_rh(eye, target, up=(0, 1, 0)):
    z = norm(sub(eye, target))
    x = norm(cross(up, z))
    y = cross(z, x)
    return [
        [x[0], y[0], z[0], 0.0],
        [x[1], y[1], z[1], 0.0],
        [x[2], y[2], z[2], 0.0],
        [-dot(x, eye), -dot(y, eye), -dot(z, eye), 1.0],
    ]


def perspective_fov_rh(fov_deg, aspect, zn, zf):
    ys = 1.0 / math.tan(math.radians(fov_deg) * 0.5)
    xs = ys / aspect
    return [
        [xs, 0, 0, 0],
        [0, ys, 0, 0],
        [0, 0, zf / (zn - zf), -1],
        [0, 0, zn * zf / (zn - zf), 0],
    ]


class Cam:
    def __init__(self, az=6.0, el=9.0, dist=1.13, fov=31.0, tx=0.0, ty=0.235, zoom=0.694, aspect=1600.0 / 900.0, offx=None, offy=None):
        # [stage4-polish] optional explicit logical offset (offx, offy):
        #   logical_pixel = zoom * base_logical_pixel + (offx, offy)
        # which is exactly what FinalRenderer::updateCamera(viewMode) uses for its
        # two framings (wide and fire-hero).  When omitted, the historical fixed
        # anchor (world origin at 648,756) is kept for the Stage III callers.
        self.p = (az, el, dist, fov, tx, ty, zoom, aspect)
        azr, elr = math.radians(az), math.radians(el)
        target = (tx, ty, 0.0)
        eye = (target[0] + dist * math.sin(azr) * math.cos(elr),
               target[1] + dist * math.sin(elr),
               target[2] + dist * math.cos(azr) * math.cos(elr))
        self.eye = eye
        view = look_at_rh(eye, target)
        proj = perspective_fov_rh(fov, aspect, 0.02, 20.0)
        base = mul4(view, proj)
        p0 = xform((0, 0, 0), base)
        p0 = (p0[0] / p0[3], p0[1] / p0[3], p0[2] / p0[3], 1.0)
        u0 = (p0[0] * 0.5 + 0.5) * 1600.0
        v0 = (0.5 - p0[1] * 0.5) * 900.0
        if offx is not None and offy is not None:
            ox = zoom - 1.0 + offx / 800.0
            oy = 1.0 - zoom - offy / 450.0
        else:
            du = 648.0 - u0 * zoom
            dv = 756.0 - v0 * zoom
            ox = zoom - 1.0 + du / 800.0
            oy = 1.0 - zoom - dv / 450.0
        fit = [[zoom, 0, 0, 0], [0, zoom, 0, 0], [0, 0, 1, 0], [ox, oy, 0, 1]]
        self.wvp = mul4(base, fit)
        # inverse wvp
        import itertools
        n = 4
        self.inv = invert(self.wvp)
        self.base = base

    def project(self, x, y, z):
        c = xform((x, y, z), self.wvp)
        if c[3] == 0: return None
        nx, ny = c[0] / c[3], c[1] / c[3]
        return ((nx * 0.5 + 0.5) * 1600.0, (0.5 - ny * 0.5) * 900.0)

    def ray(self, lx, ly):
        """logical pixel -> world ray (origin, unit dir)."""
        nx = lx / 1600.0 * 2.0 - 1.0
        ny = 1.0 - ly / 900.0 * 2.0
        h = xform((nx, ny, 1.0), self.inv)
        far = (h[0] / h[3], h[1] / h[3], h[2] / h[3])
        o = self.eye
        d = norm(sub(far, o))
        return o, d

    def hit_y(self, lx, ly, yplane):
        o, d = self.ray(lx, ly)
        t = (yplane - o[1]) / d[1]
        return (o[0] + d[0] * t, yplane, o[2] + d[2] * t)


def invert(m):
    n = 4
    a = [row[:] + [1.0 if i == j else 0.0 for j in range(n)] for i, row in enumerate(m)]
    for col in range(n):
        piv = max(range(col, n), key=lambda r: abs(a[r][col]))
        a[col], a[piv] = a[piv], a[col]
        pv = a[col][col]
        a[col] = [v / pv for v in a[col]]
        for r in range(n):
            if r != col and a[r][col] != 0:
                f = a[r][col]
                a[r] = [a[r][k] - f * a[col][k] for k in range(2 * n)]
    return [row[n:] for row in a]


def report(cam, label=''):
    print('==', label, cam.p)
    pts = {
        'floor centre (0,0,0)': (0, 0, 0),
        'hearth left wall outer (-0.54,0,0.0)': (-0.54, 0.0, 0.0),
        'hearth right wall outer (0.54,0.0,0.0)': (0.54, 0.0, 0.0),
        'hearth right wall top (0.54,0.92,0.0)': (0.54, 0.92, 0.0),
        'arch crown (0,0.58,0.035)': (0.0, 0.58, 0.035),
        'mantel left (-0.7,0.61,0.1)': (-0.7, 0.61, 0.1),
        'mantel right (0.7,0.61,0.1)': (0.7, 0.61, 0.1),
        'rack L bottom front': (0.55, 0.0, 0.3),
        'rack L top front': (0.55, 0.74, 0.3),
        'rack R bottom front': (1.20, 0.0, 0.3),
        'rack R top front': (1.20, 0.74, 0.3),
        'rack centre top (0.86,0.57,0.25)': (0.86, 0.57, 0.25),
        'rack shelf top left front (0.54,0.24,0.28)': (0.54, 0.24, 0.28),
        'rack shelf top right front (1.2,0.24,0.28)': (1.2, 0.24, 0.28),
        'held centre default (0.55,0.45,0.1)': (0.55, 0.45, 0.1),
        'held left (0.20,0.45,0.1)': (0.20, 0.45, 0.1),
        'held back (-0.1,0.45,-0.3)': (-0.1, 0.45, -0.3),
        'held front (-0.1,0.45,0.35)': (-0.1, 0.45, 0.35),
    }
    for k, v in pts.items():
        p = cam.project(*v)
        print('  %-46s -> (%7.1f, %7.1f)' % (k, p[0], p[1]))
    # where do logical pixels hit the y=0.45 aim plane?
    print('  aim plane y=0.45 hits:')
    for lx, ly in [(60, 450), (1540, 450), (800, 80), (800, 860), (700, 300), (1200, 300), (1350, 600), (600, 600), (900, 600), (1000, 650), (1500, 700), (60, 800)]:
        h = cam.hit_y(lx, ly, 0.45)
        print('    logical (%4d,%4d) -> world (%.3f, %.3f, %.3f)' % (lx, ly, h[0], h[1], h[2]))


if __name__ == '__main__':
    report(Cam(), 'stage3 canonical')
