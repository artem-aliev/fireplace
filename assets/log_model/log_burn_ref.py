"""Firelight log-burn reference (numpy).

This module is the CPU reference twin of ``log_burn.hlsl``.  It takes the 3D
log surface (log-local position P, normal N, surface kind) and a global
``progress`` in [0, 1] and computes a deterministic, object-space pyrolysis
state: where the front is, how wide the char cracks are, how much ash is on
the surface, which fissure cores are still glowing, and an indicative local
temperature.

It is used by ``scripts/generate_log.py`` (baked end-grain constants) and
``scripts/render_preview.py`` (G-buffer shading).  It does NOT read images,
OpenGL state or the clock: pass ``time`` explicitly.  The hash / value-noise
/ Voronoi primitives intentionally use uint32 integer hashing so that the
HLSL twin can reproduce the same lattice values on the GPU.

Coordinates: metres, log axis = +X, Y up, Z toward the viewer.  The log has
length 0.42 m and a nominal radius of 0.075 m (see LogSpec in generator).
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Dict, Optional

import numpy as np

# Nominal geometry (must match scripts/generate_log.py and log_burn.hlsl).
LOG_LENGTH = 0.42
LOG_RADIUS = 0.075

# End-grain ring / radial crack constants (shared with the baked end-grain maps).
EG_CY = 0.005          # ring centre in log-local Y (m)
EG_CZ = -0.004         # ring centre in log-local Z (m)
EG_SPACING = 0.0062    # mean growth-ring spacing (m)
EG_ANGLES = (0.62, 2.01, 3.28, 4.55, 5.47)  # radial checks, atan2(y-cy, z-cz)
EG_UV_SCALE = 0.162    # metres covered by UV [0,1] on a cut face (2*R*1.08)
BARK_U_REP = 1.0       # bark texture repeats around circumference
BARK_V_REP = 0.75      # bark texture repeats along log length
BARK_V_OFF = 0.12

F32 = np.float32
U32 = np.uint32


# ---------------------------------------------------------------------------
# Deterministic integer-hash primitives (exact uint32 wrap-around, mirrored in HLSL)
# ---------------------------------------------------------------------------
def _u32(a):
    return np.asarray(a, dtype=np.int64).astype(np.uint32)


def hash31(ix, iy, iz, seed: int):
    """uint32 hash of an integer lattice point -> float in [0,1)."""
    with np.errstate(over="ignore"):
        h = (_u32(ix) * U32(73856093)) ^ (_u32(iy) * U32(19349663)) ^ (_u32(iz) * U32(83492791)) ^ U32(int(seed) & 0xFFFFFFFF)
        h = h ^ (h >> U32(16))
        h = h * U32(0x7FEB352D)
        h = h ^ (h >> U32(15))
        h = h * U32(0x846CA68B)
        h = h ^ (h >> U32(16))
        return (h & U32(0x00FFFFFF)).astype(F32) * F32(1.0 / 16777216.0)


def vnoise(P: np.ndarray, seed: int):
    """Trilinear value noise on the integer lattice, output in [0,1]."""
    P = np.asarray(P, dtype=F32)
    i = np.floor(P).astype(np.int32)
    f = P - i.astype(F32)
    u = f * f * (F32(3.0) - F32(2.0) * f)
    ix, iy, iz = i[..., 0], i[..., 1], i[..., 2]
    ux, uy, uz = u[..., 0], u[..., 1], u[..., 2]
    c000 = hash31(ix, iy, iz, seed)
    c100 = hash31(ix + 1, iy, iz, seed)
    c010 = hash31(ix, iy + 1, iz, seed)
    c110 = hash31(ix + 1, iy + 1, iz, seed)
    c001 = hash31(ix, iy, iz + 1, seed)
    c101 = hash31(ix + 1, iy, iz + 1, seed)
    c011 = hash31(ix, iy + 1, iz + 1, seed)
    c111 = hash31(ix + 1, iy + 1, iz + 1, seed)
    x00 = c000 + (c100 - c000) * ux
    x10 = c010 + (c110 - c010) * ux
    x01 = c001 + (c101 - c001) * ux
    x11 = c011 + (c111 - c011) * ux
    y0 = x00 + (x10 - x00) * uy
    y1 = x01 + (x11 - x01) * uy
    return y0 + (y1 - y0) * uz


_FBM_OFFSETS = (
    (17.3, 9.1, 3.7),
    (4.7, 21.9, 11.3),
    (31.1, 2.3, 17.9),
    (8.9, 13.7, 29.1),
)


def fbm3(P: np.ndarray, seed: int, octaves: int = 4):
    """Fractal value noise, amplitude-normalised to [0,1]."""
    P = np.asarray(P, dtype=F32)
    total = None
    amp = F32(0.5)
    norm = F32(0.0)
    q = P.copy()
    for k in range(octaves):
        o = np.asarray(_FBM_OFFSETS[k % len(_FBM_OFFSETS)], dtype=F32)
        v = vnoise(q + o, int(seed) + 1013 * k)
        total = v * amp if total is None else total + v * amp
        norm += amp
        q = q * F32(2.03) + F32(0.37)
        amp *= F32(0.5)
    return (total / norm).astype(F32)


def _cell_hash(ix, iy, iz, seed):
    return hash31(ix, iy, iz, seed + 797)


def voronoi3(P: np.ndarray, seed: int):
    """3D Voronoi: returns (F1, F2, cellHash).  F2-F1 is the crack distance."""
    P = np.asarray(P, dtype=F32)
    ip = np.floor(P).astype(np.int32)
    fp = P - ip.astype(F32)
    ix, iy, iz = ip[..., 0], ip[..., 1], ip[..., 2]
    fx, fy, fz = fp[..., 0], fp[..., 1], fp[..., 2]
    shape = fx.shape
    f1 = np.full(shape, F32(1e9), dtype=F32)
    f2 = np.full(shape, F32(1e9), dtype=F32)
    cell = np.zeros(shape, dtype=F32)
    for dz in (-1, 0, 1):
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                cx, cy, cz = ix + dx, iy + dy, iz + dz
                ox = hash31(cx, cy, cz, seed)
                oy = hash31(cx, cy, cz, seed + 101)
                oz = hash31(cx, cy, cz, seed + 211)
                rx = F32(dx) + ox - fx
                ry = F32(dy) + oy - fy
                rz = F32(dz) + oz - fz
                d = rx * rx + ry * ry + rz * rz
                first = d < f1
                f2 = np.where(first, f1, np.minimum(f2, d))
                cell = np.where(first, _cell_hash(cx, cy, cz, seed), cell)
                f1 = np.where(first, d, f1)
    return np.sqrt(f1), np.sqrt(f2), cell


def voronoi2(P2: np.ndarray, seed: int):
    """2D Voronoi (used for diagnostic fields / experiments)."""
    P2 = np.asarray(P2, dtype=F32)
    ip = np.floor(P2).astype(np.int32)
    fp = P2 - ip.astype(F32)
    ix, iy = ip[..., 0], ip[..., 1]
    fx, fy = fp[..., 0], fp[..., 1]
    shape = fx.shape
    f1 = np.full(shape, F32(1e9), dtype=F32)
    f2 = np.full(shape, F32(1e9), dtype=F32)
    cell = np.zeros(shape, dtype=F32)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            cx, cy = ix + dx, iy + dy
            ox = hash31(cx, cy, 0, seed)
            oy = hash31(cx, cy, 0, seed + 101)
            rx = F32(dx) + ox - fx
            ry = F32(dy) + oy - fy
            d = rx * rx + ry * ry
            first = d < f1
            f2 = np.where(first, f1, np.minimum(f2, d))
            cell = np.where(first, _cell_hash(cx, cy, 0, seed), cell)
            f1 = np.where(first, d, f1)
    return np.sqrt(f1), np.sqrt(f2), cell


# ---------------------------------------------------------------------------
# Small helpers
# ---------------------------------------------------------------------------
def saturate(x):
    return np.clip(x, 0.0, 1.0)


def smoothstep(e0, e1, x):
    x = np.asarray(x, dtype=F32)
    t = np.clip((x - F32(e0)) / (F32(e1) - F32(e0)), 0.0, 1.0)
    return t * t * (F32(3.0) - F32(2.0) * t)


def lerp(a, b, t):
    return a + (b - a) * t


def wrap_pi(a):
    return (a + np.pi) % (2.0 * np.pi) - np.pi


def default_contact(P: np.ndarray, N: np.ndarray, seed: int = 7):
    """Heated contact mask from geometry: underside and lower end faces hot.

    P is log-local metres; N is the (normal-mapped) unit normal.  The mask is
    returned in [0,1].  Callers may override it with a simulation / proximity
    field; it is the only external spatial input to the burn front.
    """
    P = np.asarray(P, dtype=F32)
    N = np.asarray(N, dtype=F32)
    q = P / F32(LOG_RADIUS)
    below = smoothstep(0.95, -0.65, q[..., 1])
    down = saturate(F32(0.5) - F32(0.5) * N[..., 1])
    ends = smoothstep(0.62, 1.02, np.abs(q[..., 0])) * below
    wisp = fbm3(P * np.asarray((14.0, 16.0, 14.0), dtype=F32) + F32(2.7), seed + 301)
    c = F32(0.55) * below * (F32(0.40) + F32(0.60) * down) + F32(0.20) * ends + F32(0.14) * below * wisp
    return saturate(c * F32(1.14)).astype(F32)


# ---------------------------------------------------------------------------
# Crack geometry (kind-specific, object-space)
#   kind 0 = bark (isotropic alligator plates + macro checks)
#   kind 1 = sawn end grain (concentric ring checks + radial splits)
#   kind 2 = chipped / split bare wood (checks elongated along the log axis)
# ---------------------------------------------------------------------------
def crack_geometry(P: np.ndarray, kind: np.ndarray, seed: int = 7) -> Dict[str, np.ndarray]:
    P = np.asarray(P, dtype=F32)
    kind = np.asarray(kind)
    shape = P.shape[:-1]
    d_main = np.zeros(shape, dtype=F32)
    d_macro = np.zeros(shape, dtype=F32)
    cell = np.zeros(shape, dtype=F32)
    cell_macro = np.zeros(shape, dtype=F32)

    w0 = fbm3(P * F32(11.0) + F32(1.3), seed)
    w1 = fbm3(P * F32(11.0) + F32(5.1), seed)
    w2 = fbm3(P * F32(11.0) + F32(8.7), seed)
    warp = np.stack((w0 - F32(0.5), w1 - F32(0.5), w2 - F32(0.5)), axis=-1)

    # ---- bark
    m = kind == 0
    if np.any(m):
        Pm = P[m]
        wm = warp[m]
        f1_, f2_, c_ = voronoi3(Pm * F32(64.0) + wm * F32(2.0) + F32(1.3), seed + 11)
        d_main[m] = (f2_ - f1_).astype(F32)
        cell[m] = c_
        g1, g2, cm = voronoi3(Pm * F32(22.0) + wm * F32(1.1) + F32(5.7), seed + 29)
        d_macro[m] = (g2 - g1).astype(F32)
        cell_macro[m] = cm

    # ---- bare / split wood, elongated along +X
    m = kind == 2
    if np.any(m):
        Pm = P[m]
        wm = warp[m]
        s1 = np.asarray((9.5, 80.0, 80.0), dtype=F32)
        f1_, f2_, c_ = voronoi3(Pm * s1 + wm * F32((1.6, 2.4, 2.4)) + F32(1.1), seed + 5)
        d_main[m] = (f2_ - f1_).astype(F32)
        cell[m] = c_
        s2 = np.asarray((4.0, 29.0, 29.0), dtype=F32)
        g1, g2, cm = voronoi3(Pm * s2 + wm * F32((1.0, 1.5, 1.5)) + F32(4.3), seed + 37)
        d_macro[m] = (g2 - g1).astype(F32)
        cell_macro[m] = cm

    # ---- end grain: ring delamination (main) + radial splits (macro)
    m = kind == 1
    if np.any(m):
        Pm = P[m]
        qz = Pm[:, 2] - F32(EG_CZ)
        qy = Pm[:, 1] - F32(EG_CY)
        r = np.sqrt(qz * qz + qy * qy)
        ang = np.arctan2(qy, qz)
        w = fbm3(Pm * F32(38.0) + F32(1.7), seed + 43) - F32(0.5)
        phase = r / F32(EG_SPACING) + F32(0.45) * w + F32(0.08) * np.sin(ang * F32(3.0) + F32(0.7))
        fr = phase - np.floor(phase)
        dring = np.minimum(fr, F32(1.0) - fr)
        d_main[m] = (dring * F32(1.55)).astype(F32)
        best = np.full(r.shape, F32(1e9), dtype=F32)
        for k, a0 in enumerate(EG_ANGLES):
            aw = F32(a0) + F32(0.14) * np.sin(r * F32(88.0) + F32(k * 1.7)) + F32(0.07) * w
            da = np.abs(wrap_pi(ang - aw))
            dm = da * np.maximum(r, F32(0.005))
            best = np.minimum(best, dm)
        fade = smoothstep(0.0, 0.012, r)
        d_macro[m] = (best / F32(0.004) + (F32(1.0) - fade) * F32(1.0)).astype(F32)
        cell[m] = fbm3(Pm * F32(17.0) + F32(4.1), seed + 47)
        cell_macro[m] = cell[m]

    return {"d_main": d_main, "d_macro": d_macro, "cell": cell, "cell_macro": cell_macro}


# ---------------------------------------------------------------------------
# Burn evaluation (cached part + per-progress part)
# ---------------------------------------------------------------------------
@dataclass
class BurnParams:
    progress: float = 0.0
    time: float = 1.4
    seed: int = 7
    ember_intensity: float = 1.0
    relief: float = 1.0


class BurnField:
    """Pre-computes the progress-independent lattice fields for a pixel set.

    ``P`` (n,3) log-local metres, ``N`` (n,3) unit normals, ``kind`` (n,)
    integers (0 bark, 1 end grain, 2 bare wood; other = not burnable), optional
    ``contact`` (n,).  ``evaluate`` may then be called for many progress values
    without re-evaluating noise or Voronoi (which is what the Python renderer
    does for its stage sheet).
    """

    def __init__(self, P: np.ndarray, N: np.ndarray, kind: np.ndarray, seed: int = 7,
                 contact: Optional[np.ndarray] = None):
        self.P = np.asarray(P, dtype=F32)
        self.N = np.asarray(N, dtype=F32)
        self.kind = np.asarray(kind).astype(np.int32)
        self.seed = int(seed)
        self.shape = self.P.shape[:-1]
        n = self.P.reshape(-1, 3).shape[0]
        self.n = n

        if contact is None:
            contact = default_contact(self.P, self.N, seed)
        self.contact = saturate(np.asarray(contact, dtype=F32)).astype(F32)

        # heated underside + hotspots -> ignition threshold (global progress units)
        q = self.P / F32(LOG_RADIUS)
        below = smoothstep(0.95, -0.65, q[..., 1])
        down = saturate(F32(0.5) - F32(0.5) * self.N[..., 1])
        self.hot = fbm3(self.P * F32(19.0) + F32(3.1), seed + 23)
        self.fine = fbm3(self.P * F32(53.0) + F32(7.7), seed + 71)
        self.lobe = fbm3(self.P * F32(6.5) + F32(11.3), seed + 83)
        exposure = saturate(self.contact * F32(1.15) + F32(0.10) * down * below + F32(0.08) * (self.hot - F32(0.5)))
        ign = (F32(1.0) - F32(0.86) * exposure + F32(0.26) * (self.hot - F32(0.5))
               + F32(0.10) * (self.fine - F32(0.5)) + F32(0.16) * (self.lobe - F32(0.5)))
        self.ignition = np.clip(ign, F32(0.03), F32(1.0)).astype(F32)
        # Wide transition band: a clearly readable char-only zone precedes ash at every stage.
        self.front_w = (F32(0.40) + F32(0.12) * self.hot).astype(F32)

        cg = crack_geometry(self.P, self.kind, seed)
        self.d_main = cg["d_main"]
        self.d_macro = cg["d_macro"]
        self.cell = cg["cell"]
        self.cell_macro = cg["cell_macro"]

        self.ash_noise = fbm3(self.P * np.asarray((24.0, 28.0, 24.0), dtype=F32) + F32(2.3), seed + 41)
        self.ash_fine = fbm3(self.P * np.asarray((120.0, 132.0, 120.0), dtype=F32) + F32(6.1), seed + 43)
        self.roast = fbm3(self.P * np.asarray((7.0, 42.0, 42.0), dtype=F32) + F32(3.3), seed + 47)
        self.glaze = fbm3(self.P * np.asarray((35.0, 38.0, 35.0), dtype=F32) + F32(5.9), seed + 49)
        self.pulse = fbm3(self.P * np.asarray((21.0, 24.0, 21.0), dtype=F32) + F32(9.1), seed + 53)
        self.grain = fbm3(self.P * np.asarray((42.0, 186.0, 186.0), dtype=F32) + F32(3.7), seed + 59)
        self.dust = fbm3(self.P * np.asarray((64.0, 70.0, 64.0), dtype=F32) + F32(8.3), seed + 61)

    # -- per-progress evaluation ------------------------------------------------
    def evaluate(self, progress: float, time: float = 1.4, ember_intensity: float = 1.0,
                 char_color: Optional[np.ndarray] = None, ash_color: Optional[np.ndarray] = None) -> Dict[str, np.ndarray]:
        p = float(progress)
        b = saturate((F32(p) * (F32(1.0) + self.front_w) - self.ignition) / self.front_w)
        b = b * b * (F32(3.0) - F32(2.0) * b)  # smoothstep
        vis = smoothstep(0.05, 0.35, b)

        w_core_main = F32(0.022) + F32(0.045) * smoothstep(0.20, 0.90, b)
        w_halo_main = F32(0.070) + F32(0.120) * smoothstep(0.15, 0.90, b)
        w_core_macro = F32(0.012) + F32(0.025) * smoothstep(0.20, 0.90, b)
        w_halo_macro = F32(0.040) + F32(0.075) * smoothstep(0.15, 0.90, b)

        core_main = vis * (F32(1.0) - smoothstep(0.0, 1.0, self.d_main / w_core_main))
        halo_main = vis * (F32(1.0) - smoothstep(0.0, 1.0, self.d_main / w_halo_main))
        core_macro = vis * (F32(1.0) - smoothstep(0.0, 1.0, self.d_macro / w_core_macro))
        halo_macro = vis * (F32(1.0) - smoothstep(0.0, 1.0, self.d_macro / w_halo_macro))

        crack_core = np.maximum(core_main, core_macro).astype(F32)
        crack_halo = np.maximum(halo_main, halo_macro).astype(F32)

        char_m = smoothstep(0.08, 0.42, b)
        ash_gate = smoothstep(0.68, 0.97, b)
        ash_sel = smoothstep(0.47, 0.66, self.ash_noise + F32(0.10) * self.contact + F32(0.06) * (self.roast - F32(0.5)))
        ash = saturate(ash_gate * ash_sel * (F32(1.0) - F32(0.90) * crack_core)
                       + F32(0.18) * ash_gate * smoothstep(0.66, 0.82, self.ash_fine) * (F32(1.0) - crack_core))
        ash = saturate(ash).astype(F32)

        # ---- albedo ----------------------------------------------------------
        base = char_m  # alias name below
        # caller passes linear RGB base albedo in evaluate() through set_base
        base_albedo = self.base_albedo
        darkened = base_albedo * lerp(F32(1.0), np.asarray((0.45, 0.34, 0.26), dtype=F32), smoothstep(0.0, 0.30, b)[..., None])
        darkened = darkened + np.asarray((0.010, 0.004, 0.001), dtype=F32) * smoothstep(0.0, 0.30, b)[..., None]

        cell = self.cell
        roast_mask = smoothstep(0.46, 0.66, self.roast + F32(0.10) * (self.contact - F32(0.5))) * (F32(1.0) - ash)
        if char_color is None:
            cc = lerp(F32(0.006) * np.ones_like(cell)[..., None] + np.asarray((0.001, 0.0007, 0.0005), dtype=F32),
                      np.asarray((0.020, 0.016, 0.013), dtype=F32), (cell * (F32(0.55) + F32(0.45) * self.grain))[..., None])
            cc = cc * (F32(0.78) + F32(0.45) * self.grain)[..., None]
        else:
            cc = np.asarray(char_color, dtype=F32)
        umber = (cc * F32(2.2) + np.asarray((0.034, 0.018, 0.008), dtype=F32) * (F32(0.7) + F32(0.6) * self.roast)[..., None])
        char_col = lerp(cc, umber, (roast_mask * F32(0.80))[..., None])

        a = lerp(darkened, char_col, char_m[..., None])
        a = a * lerp(F32(1.0), F32(0.30), crack_core)[..., None]
        a = a * (F32(1.0) - F32(0.20) * crack_halo * (F32(1.0) - crack_core))[..., None]

        if ash_color is None:
            ac = lerp(np.asarray((0.075, 0.075, 0.072), dtype=F32), np.asarray((0.36, 0.345, 0.32), dtype=F32),
                      smoothstep(0.25, 0.80, self.ash_noise)[..., None])
            ac = ac * (F32(0.82) + F32(0.32) * self.ash_fine)[..., None]
        else:
            ac = np.asarray(ash_color, dtype=F32)
        a = lerp(a, ac, ash[..., None])
        a = saturate(a).astype(F32)

        # ---- roughness -------------------------------------------------------
        glaze_mask = smoothstep(0.52, 0.78, self.glaze)
        r = self.base_roughness.astype(F32)
        r = lerp(r, F32(0.86) + F32(0.07) * (self.grain - F32(0.5)), char_m)
        r = lerp(r, F32(0.52), char_m * glaze_mask * F32(0.55) * (F32(1.0) - ash))
        r = lerp(r, F32(0.95) + F32(0.035) * (self.ash_fine - F32(0.5)), ash)
        r = lerp(r, F32(0.90), crack_core * char_m * F32(0.6))
        r = np.clip(r, 0.30, 0.995).astype(F32)

        # ---- embers ----------------------------------------------------------
        hotspot = smoothstep(0.43, 0.69, self.pulse + F32(0.30) * (self.contact - F32(0.5)))
        ember_win = smoothstep(0.22, 0.52, b) * (F32(1.0) - F32(0.62) * smoothstep(0.86, 1.0, b))
        emit = crack_core * (F32(0.28) + F32(0.72) * hotspot) * ember_win * (F32(0.30) + F32(0.70) * self.contact)
        flake = smoothstep(0.66, 0.82, self.ash_fine) * (F32(1.0) - F32(0.70) * crack_core) * smoothstep(0.38, 0.62, b) \
            * (F32(1.0) - F32(0.85) * smoothstep(0.88, 1.0, b)) * hotspot * (F32(0.20) + F32(0.80) * self.contact) * F32(0.45)
        emit = emit + F32(0.09) * crack_halo * hotspot * ember_win * (F32(0.2) + F32(0.8) * self.contact)
        emit = emit + F32(0.22) * crack_core * hotspot * smoothstep(0.92, 1.0, b) * self.contact  # residual at progress 1
        emit = saturate(emit).astype(F32)

        # deterministic breathing pulse (time is an explicit input, never a clock)
        ph = self.cell * F32(37.0) + self.cell_macro * F32(13.0)
        breathe = F32(0.82) + F32(0.12) * np.sin(F32(time) * (F32(2.0) + F32(2.5) * self.cell) + ph) \
            + F32(0.06) * np.sin(F32(time) * F32(5.3) + self.P[..., 0] * F32(47.0) + self.P[..., 2] * F32(39.0) + self.pulse * F32(12.0))
        breathe = np.clip(breathe, F32(0.45), F32(1.0))
        glow = saturate(emit * breathe).astype(F32)

        c0 = np.asarray((0.45, 0.012, 0.0005), dtype=F32)
        c1 = np.asarray((1.00, 0.16, 0.012), dtype=F32)
        c2 = np.asarray((1.00, 0.55, 0.16), dtype=F32)
        hot_col = lerp(c0, c1, smoothstep(0.0, 0.45, glow)[..., None])
        hot_col = lerp(hot_col, c2, smoothstep(0.45, 0.95, glow)[..., None])
        emission = (hot_col * ((glow ** F32(1.6)) * F32(8.0) + glow * F32(0.8))[..., None] * F32(ember_intensity)).astype(F32)

        # ---- indicative local temperature (K) ---------------------------------
        T = F32(300.0) + F32(360.0) * smoothstep(0.02, 0.28, b) + F32(300.0) * smoothstep(0.30, 0.65, b)
        T = T + F32(520.0) * saturate(glow * F32(1.2)) + F32(60.0) * smoothstep(0.80, 1.0, b)
        T = F32(300.0) + (T - F32(300.0)) * (F32(1.0) - F32(0.30) * smoothstep(0.88, 1.0, b) * (F32(1.0) - glow))
        T = T.astype(F32)

        # ---- relief height (for gradient -> normal, also exported for debugging)
        plate_main = smoothstep(0.0, 0.16, self.d_main)
        plate_macro = smoothstep(0.0, 0.12, self.d_macro)
        h = char_m * (F32(0.55) * plate_main + F32(0.28) * plate_macro - F32(0.62) * core_main - F32(0.40) * core_macro
                      + F32(0.10) * (self.grain - F32(0.5)))
        h = lerp(h, F32(0.22) + F32(0.32) * (self.ash_fine - F32(0.25)), F32(0.55) * ash_gate)

        return {
            "albedo": a, "roughness": r, "emission": emission, "relief": h.astype(F32),
            "burn": b.astype(F32), "char": char_m.astype(F32), "ash": ash, "crack_core": crack_core.astype(F32),
            "crack_halo": crack_halo.astype(F32), "ember": glow, "temperatureK": T, "contact": self.contact,
            "hotspot": hotspot.astype(F32), "ignition": self.ignition, "glaze": glaze_mask.astype(F32),
            "plate_main": plate_main.astype(F32), "plate_macro": plate_macro.astype(F32),
        }

    def set_base(self, albedo: np.ndarray, roughness: np.ndarray):
        self.base_albedo = np.asarray(albedo, dtype=F32)
        self.base_roughness = np.asarray(roughness, dtype=F32)


def evaluate_burn(P, N, kind, progress, *, seed=7, time=1.4, ember_intensity=1.0,
                  contact=None, albedo=None, roughness=None, char_color=None, ash_color=None):
    """Convenience one-shot wrapper (recomputes lattice fields)."""
    bf = BurnField(P, N, kind, seed, contact)
    if albedo is None:
        albedo = np.full(np.asarray(P).shape, 0.3, dtype=F32)
    if roughness is None:
        roughness = np.full(np.asarray(P).shape[:-1], 0.8, dtype=F32)
    bf.set_base(albedo, roughness)
    return bf.evaluate(progress, time, ember_intensity, char_color, ash_color)


if __name__ == "__main__":
    # Tiny self-test: deterministic, in-range outputs on a synthetic patch.
    rng = np.random.default_rng(3)
    P = rng.uniform(-1, 1, (2048, 3)).astype(F32) * np.asarray((0.21, 0.075, 0.075), dtype=F32)
    N = P / np.maximum(np.linalg.norm(P, axis=1, keepdims=True), 1e-6)
    kind = np.zeros(2048, dtype=np.int32)
    bf = BurnField(P, N, kind)
    bf.set_base(np.full((2048, 3), 0.2, dtype=F32), np.full(2048, 0.75, dtype=F32))
    import time as _t
    t0 = _t.time()
    out = bf.evaluate(0.5)
    print("evaluate 2048 px in %.2fs" % (_t.time() - t0))
    for k in ("burn", "ash", "ember", "temperatureK"):
        print(k, float(out[k].min()), float(out[k].max()), float(out[k].mean()))
    out0 = bf.evaluate(0.0)
    print("progress 0: burn max", float(out0["burn"].max()), "emission max", float(out0["emission"].max()))
    out1 = bf.evaluate(1.0)
    print("progress 1: burn min", float(out1["burn"].min()), "ash mean", float(out1["ash"].mean()), "ember max", float(out1["ember"].max()))
