#!/usr/bin/env python3
"""Firelight / log-model: procedural 3D firewood log -> OBJ + MTL + baked maps.

Writes only inside assets/log_model/**.  Run from the workspace root:
    py -3.10 assets/log_model/scripts/generate_log.py

Outputs
    log.obj / log.mtl            main asset (LOD0)
    log_lod1.obj                 lighter LOD referencing the same log.mtl
    generated/endgrain_*.png     baked procedural end-grain PBR maps
    generated/barewood_*.png     baked procedural split/peeled wood PBR maps
    generated/log_mesh_lod*.npz  renderer cache (P,N,UV,tangents,triangles,kinds)
    generated/log_meta.json      parameters, counts, conventions

Geometry conventions: metres, log axis +X, Y up, Z toward the viewer; closed
manifold (outer bark shell + two cut-cap discs).  UV convention: v=0 is the
bottom of the image (OBJ style).  Normal maps are DirectX (green points to
image-down), matching the Poly Haven *_nor_dx maps.
"""
from __future__ import annotations

import datetime as dt
import json
import math
import os
import sys
from dataclasses import asdict, dataclass

import numpy as np
from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
OUT = os.path.join(ROOT, "assets", "log_model")
GEN = os.path.join(OUT, "generated")
sys.path.insert(0, OUT)
import log_burn_ref as lb  # noqa: E402

F32 = np.float32
PI2 = 2.0 * np.pi


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def wrap_pi(a):
    return (a + np.pi) % PI2 - np.pi


def normalize(v, eps=1e-12):
    n = np.linalg.norm(v, axis=-1, keepdims=True)
    return v / np.maximum(n, eps)


@dataclass
class LogSpec:
    name: str = "log"
    L: float = 0.42
    R: float = 0.075
    nx: int = 48
    nt: int = 128
    nr: int = 11
    tiltL: float = 0.010
    tiltR: float = 0.032
    seed: int = 20261219


class LatticeNoise:
    """Deterministic periodic trilinear value noise for geometry displacement."""

    def __init__(self, seed: int = 20261219, n: int = 48):
        self.n = n
        rng = np.random.default_rng(seed)
        self.v = rng.random((n, n, n), dtype=np.float32)

    def sample(self, x, y, z):
        x = np.asarray(x, dtype=np.float64)
        y = np.asarray(y, dtype=np.float64)
        z = np.asarray(z, dtype=np.float64)
        xi = np.floor(x).astype(np.int64)
        yi = np.floor(y).astype(np.int64)
        zi = np.floor(z).astype(np.int64)
        fx = (x - xi).astype(np.float32)
        fy = (y - yi).astype(np.float32)
        fz = (z - zi).astype(np.float32)
        fx = fx * fx * (3 - 2 * fx)
        fy = fy * fy * (3 - 2 * fy)
        fz = fz * fz * (3 - 2 * fz)
        n = self.n
        x0, x1 = xi % n, (xi + 1) % n
        y0, y1 = yi % n, (yi + 1) % n
        z0, z1 = zi % n, (zi + 1) % n
        v = self.v
        c000 = v[x0, y0, z0]; c100 = v[x1, y0, z0]
        c010 = v[x0, y1, z0]; c110 = v[x1, y1, z0]
        c001 = v[x0, y0, z1]; c101 = v[x1, y0, z1]
        c011 = v[x0, y1, z1]; c111 = v[x1, y1, z1]
        x00 = c000 + (c100 - c000) * fx
        x10 = c010 + (c110 - c010) * fx
        x01 = c001 + (c101 - c001) * fx
        x11 = c011 + (c111 - c011) * fx
        y0_ = x00 + (x10 - x00) * fy
        y1_ = x01 + (x11 - x01) * fy
        return (y0_ + (y1_ - y0_) * fz).astype(np.float32)


# ---------------------------------------------------------------------------
# Procedural outer surface
# ---------------------------------------------------------------------------
def outer_eval(theta, xf, spec: LogSpec, ln: LatticeNoise):
    """Evaluate the bark surface for angular coordinate theta and axial fraction xf.

    Returns (P[...,3], chip_mask, radius, x_boundary_info).  theta and xf must
    broadcast.  All lengths in metres.
    """
    L, R = spec.L, spec.R
    th = np.asarray(theta, dtype=np.float64)
    xf = np.asarray(xf, dtype=np.float64)
    xL = -L / 2 + spec.tiltL * np.sin(th)
    xR = L / 2 + spec.tiltR * np.sin(th)
    x = xL + (xR - xL) * xf

    # taper + low-frequency cross-section lobes
    r = R * (0.965 + 0.035 * (1.0 - xf))
    r = r * (1.0 + 0.026 * np.sin(2 * th + 1.1 + 2.2 * xf)
             + 0.014 * np.cos(3 * th - 0.5 + 3.6 * xf)
             + 0.008 * np.sin(5 * th + 0.8 + 7.0 * xf))
    # root flare at the left cut, slight swell at the right
    r = r + R * (0.032 * np.exp(-(xf / 0.10) ** 2) + 0.006 * np.exp(-((1 - xf) / 0.05) ** 2))
    # knot: radial bulge + concentric growth swell around it
    dth = wrap_pi(th - 1.15)
    dxk = (xf - 0.30) * L
    knot = np.exp(-(dxk / 0.028) ** 2 - (dth / 0.40) ** 2)
    r = r * (1.0 + 0.075 * knot)
    kr = np.exp(-(dxk / 0.045) ** 2 - (dth / 0.55) ** 2)
    r = r + R * 0.010 * np.sin(np.sqrt((dxk / 0.018) ** 2 + (dth / 0.28) ** 2) * PI2 * 1.3) * kr

    # bark lump geometry (lattice noise sampled on the cylinder)
    ct, st = np.cos(th), np.sin(th)
    n = (0.030 * (ln.sample(x * 17.0, ct * 2.2 + 1.3, st * 2.2 - 0.7) - 0.5)
         + 0.022 * (ln.sample(x * 52.0, ct * 6.5, st * 6.5 + 2.1) - 0.5)
         + 0.010 * (ln.sample(x * 130.0 + 3.0, ct * 17.0, st * 17.0 + 0.3) - 0.5))
    r = r * (1.0 + n)

    # main longitudinal fissure on the front-lower flank
    d = wrap_pi(th - (2.12 + 0.10 * np.sin(x * 34.0 + 0.4) + 0.05 * np.sin(x * 83.0 + 1.7)))
    prof = smoothstep(0.34, 0.60, xf) * (0.80 + 0.20 * np.sin(x * 52.0 + 1.1))
    r = r - R * 0.15 * np.exp(-(d / 0.050) ** 2) * prof
    # secondary hide-side drying check
    d2 = wrap_pi(th - (4.55 + 0.08 * np.sin(x * 31.0 + 2.2)))
    prof2 = smoothstep(0.08, 0.24, xf) * smoothstep(0.88, 0.55, xf)
    r = r - R * 0.085 * np.exp(-(d2 / 0.045) ** 2) * prof2

    # axe-peeled chip: elongated elliptical facet exposing paler inner wood
    dxc = (xf - 0.66) / 0.135
    dtc = wrap_pi(th - 0.98) / 0.19
    cd = np.sqrt(dxc * dxc + dtc * dtc)
    chip = 1.0 - smoothstep(0.55, 1.0, cd)
    chip_und = 0.30 * (ln.sample(x * 90.0, ct * 18.0 + 4.0, st * 18.0 + 1.0) - 0.5)
    r = r - R * (0.100 + 0.010 * chip_und) * chip

    P = np.stack((x, r * ct, r * st), axis=-1).astype(F32)
    return P, chip.astype(F32), r.astype(F32)


# ---------------------------------------------------------------------------
# Mesh construction
# ---------------------------------------------------------------------------
def build_mesh(spec: LogSpec):
    ln = LatticeNoise(spec.seed)
    nx, nt, nr = spec.nx, spec.nt, spec.nr
    th1 = np.linspace(0.0, PI2, nt + 1)
    TH = np.tile(th1[None, :], (nx + 1, 1))
    XF = np.tile(np.linspace(0.0, 1.0, nx + 1)[:, None], (1, nt + 1))
    Pgrid, chip_grid, _ = outer_eval(TH, XF, spec, ln)

    # outer UVs: u = -theta/(2pi)*BARK_U_REP  (so +U tangent = -dP/dtheta), v = off + xf*rep
    U = -(TH / PI2) * lb.BARK_U_REP
    V = lb.BARK_V_OFF + XF * lb.BARK_V_REP

    # tangents from finite differences (per-vertex, unnormalised then normalised)
    h = 1e-3
    Pp, _, _ = outer_eval(TH + h, XF, spec, ln)
    Pm, _, _ = outer_eval(TH - h, XF, spec, ln)
    Tu = normalize(-(Pp - Pm))
    Bp, _, _ = outer_eval(TH, np.clip(XF + h, 0.0, 1.0), spec, ln)
    Bm, _, _ = outer_eval(TH, np.clip(XF - h, 0.0, 1.0), spec, ln)
    Bim = normalize(-(Bp - Bm))  # +V_obj along +X, image-down = -V_obj

    Vlist = []
    UVlist = []
    Tlist = []
    Blist = []

    def add_vertex(p, uv, t, b):
        Vlist.append(np.asarray(p, dtype=F32))
        UVlist.append(np.asarray(uv, dtype=F32))
        Tlist.append(np.asarray(t, dtype=F32))
        Blist.append(np.asarray(b, dtype=F32))
        return len(Vlist) - 1

    # ---- outer shell (row-major i*(nt+1)+j)
    for i in range(nx + 1):
        for j in range(nt + 1):
            add_vertex(Pgrid[i, j], (U[i, j], V[i, j]), Tu[i, j], Bim[i, j])
    n_outer_verts = len(Vlist)

    outer_tris = []
    tri_mat = []  # 0 bark, 1 endgrain, 2 barewood
    # chip mask at quad centres for material classification
    jc = np.arange(nt) + 0.5
    ic = np.arange(nx) + 0.5
    THc, XFc = np.meshgrid((jc / nt) * PI2, ic / nx)
    Pc, chip_c, _ = outer_eval(THc, XFc, spec, ln)
    chip_noise = ln.sample(Pc[..., 0] * 70.0, Pc[..., 1] * 95.0 + 2.1, Pc[..., 2] * 95.0 + 1.3)
    chip_edge = chip_c + 0.22 * (chip_noise - 0.5)
    for i in range(nx):
        for j in range(nt):
            a = i * (nt + 1) + j
            b = a + 1
            c = (i + 1) * (nt + 1) + j + 1
            d = (i + 1) * (nt + 1) + j
            outer_tris.append((a, b, c))
            outer_tris.append((a, c, d))
            mat = 2 if chip_edge[i, j] > 0.52 else 0
            tri_mat.extend((mat, mat))

    # ---- cut caps
    scale = lb.EG_UV_SCALE
    K = spec.L / 2.0
    cap_tris = []
    for side, sgn in (("L", -1.0), ("R", 1.0)):
        xf_end = 0.0 if side == "L" else 1.0
        xc = sgn * K
        Pb, _, _ = outer_eval(th1[:nt], np.full(nt, xf_end), spec, ln)  # boundary ring (no duplicate)
        # +X cap: T=+Z, B=-Y ; -X cap: T=-Z, B=-Y (right-handed T x B = N)
        tcap = np.asarray((0.0, 0.0, sgn), dtype=F32)
        bcap = np.asarray((0.0, -1.0, 0.0), dtype=F32)
        center = add_vertex((xc, 0.0, 0.0), (0.5, 0.5), tcap, bcap)
        ring_idx = np.zeros((nr, nt), dtype=np.int64)
        for k in range(1, nr + 1):
            frac = (k / nr) ** 0.95
            y = frac * Pb[:, 1].astype(np.float64)
            z = frac * Pb[:, 2].astype(np.float64)
            x = xc + frac * (Pb[:, 0].astype(np.float64) - xc)
            u = 0.5 + sgn * z / scale
            v = 0.5 + y / scale
            for j in range(nt):
                ring_idx[k - 1, j] = add_vertex((x[j], y[j], z[j]), (u[j], v[j]), tcap, bcap)
            # note: sgn=-1 -> u = 0.5 - z/scale  (T=-Z)
        # centre fan
        for j in range(nt):
            j1 = (j + 1) % nt
            a, b, c = center, int(ring_idx[0, j]), int(ring_idx[0, j1])
            if sgn < 0:
                cap_tris.append((a, c, b))
            else:
                cap_tris.append((a, b, c))
        # ring quads
        for k in range(nr - 1):
            for j in range(nt):
                j1 = (j + 1) % nt
                a = int(ring_idx[k, j]); b = int(ring_idx[k + 1, j])
                c = int(ring_idx[k + 1, j1]); d = int(ring_idx[k, j1])
                if sgn < 0:
                    cap_tris.append((a, d, c)); cap_tris.append((a, c, b))
                else:
                    cap_tris.append((a, b, c)); cap_tris.append((a, c, d))

    all_tris = np.array(outer_tris + cap_tris, dtype=np.int64)
    tri_mat = np.array(tri_mat + [1] * len(cap_tris), dtype=np.int32)
    P = np.stack(Vlist).astype(np.float64)
    UV = np.stack(UVlist).astype(np.float32)
    Tv = np.stack(Tlist).astype(np.float32)
    Bv = np.stack(Blist).astype(np.float32)

    # area-weighted vertex normals
    Nrm = np.zeros_like(P)
    for tri in all_tris:
        a, b, c = tri
        fn = np.cross(P[b] - P[a], P[c] - P[a])
        Nrm[a] += fn; Nrm[b] += fn; Nrm[c] += fn
    Nrm = normalize(Nrm)
    Pn = P.astype(np.float32)

    # checks: orientation & signed volume
    cr = np.cross(P[all_tris[:, 1]] - P[all_tris[:, 0]], P[all_tris[:, 2]] - P[all_tris[:, 0]])
    area2 = np.linalg.norm(cr, axis=1)
    signed_vol = float(np.sum(np.einsum("ij,ij->i", P[all_tris[:, 0]], np.cross(P[all_tris[:, 1]], P[all_tris[:, 2]]))) / 6.0)
    # outward check: dot face normal with (centroid - local axis point)
    cen = P[all_tris].mean(axis=1)
    axis_pt = np.zeros_like(cen); axis_pt[:, 0] = np.clip(cen[:, 0], -K, K)
    outward = np.einsum("ij,ij->i", cr, cen - axis_pt) > 0
    # (cap faces have tiny radial vector; their orientation is covered by signed volume)
    degenerate = int(np.sum(area2 < 1e-12))

    # UV sanity: tangents roughly orthogonal to normals (warn only)
    dotT = float(np.mean(np.abs(np.einsum("ij,ij->i", normalize(Tv), Nrm))))
    dotB = float(np.mean(np.abs(np.einsum("ij,ij->i", normalize(Bv), Nrm))))
    stats = {
        "vertices": int(len(P)), "triangles": int(len(all_tris)), "outer_vertices": int(n_outer_verts),
        "cap_vertices": int(len(P) - n_outer_verts), "degenerate_triangles": degenerate,
        "signed_volume_m3": signed_vol,
        "expected_cylinder_volume_m3": float(math.pi * spec.R ** 2 * spec.L),
        "bbox_min": P.min(axis=0).round(5).tolist(), "bbox_max": P.max(axis=0).round(5).tolist(),
        "outward_face_fraction_outer": float(outward[:len(outer_tris)].mean()),
        "mean_abs_tangent_dot_normal": dotT, "mean_abs_bitangent_dot_normal": dotB,
        "tri_material_counts": {"bark": int(np.sum(tri_mat == 0)), "endgrain": int(np.sum(tri_mat == 1)), "barewood": int(np.sum(tri_mat == 2))},
        "uv_min": UV.min(axis=0).tolist(), "uv_max": UV.max(axis=0).tolist(),
    }
    assert signed_vol > 0.003, "winding/volume check failed"
    assert degenerate == 0, "degenerate triangles present"
    assert stats["outward_face_fraction_outer"] > 0.999, "outer face winding is inverted"
    return {"P": Pn, "N": Nrm.astype(np.float32), "UV": UV, "T": Tv, "B": Bv, "tris": all_tris.astype(np.int32),
            "tri_mat": tri_mat, "stats": stats}


# ---------------------------------------------------------------------------
# OBJ / MTL writers
# ---------------------------------------------------------------------------
MAT_NAMES = {0: "log_bark", 1: "log_endgrain", 2: "log_barewood"}
MAT_GROUPS = {0: "bark", 1: "endgrain", 2: "barewood"}


def write_obj(path, mesh, mtl_name):
    P, N, UV, tris, mats = mesh["P"], mesh["N"], mesh["UV"], mesh["tris"], mesh["tri_mat"]
    lines = [
        "# Firelight log_model - procedural firewood log (3D, closed manifold)",
        "# Generated by assets/log_model/scripts/generate_log.py ; units = metres.",
        "# Axes: +X along log, +Y up, +Z toward viewer. v=0 is bottom of image (OBJ vt).",
        "# Normal maps referenced from the MTL are DirectX-convention (green = image down).",
        f"# vertices={len(P)} triangles={len(tris)} L=0.42 R~0.075",
        f"mtllib {mtl_name}",
        "o firewood_log",
    ]
    for p in P:
        lines.append(f"v {p[0]:.6f} {p[1]:.6f} {p[2]:.6f}")
    for uv in UV:
        lines.append(f"vt {uv[0]:.6f} {uv[1]:.6f}")
    for n in N:
        lines.append(f"vn {n[0]:.6f} {n[1]:.6f} {n[2]:.6f}")
    for m in (0, 2, 1):  # bark, barewood, endgrain
        idx = np.nonzero(mats == m)[0]
        if len(idx) == 0:
            continue
        lines.append(f"g {MAT_GROUPS[m]}")
        lines.append(f"usemtl {MAT_NAMES[m]}")
        lines.append("s 1")
        for ti in idx:
            a, b, c = tris[ti] + 1
            lines.append(f"f {a}/{a}/{a} {b}/{b}/{b} {c}/{c}/{c}")
    with open(path, "w", encoding="ascii", newline="\n") as f:
        f.write("\n".join(lines) + "\n")


MTL_TEXT = """# Firelight log_model - material library (generated by scripts/generate_log.py)
# Texture paths are relative to this .mtl file.  map_Kd / map_Bump / map_Pr / map_ao
# are widely supported; 'norm' + 'map_Pr' are PBR extensions (Blender, Assimp, etc.).
# All texture sources are CC0 Poly Haven scans or maps baked by our generator.
newmtl log_bark
Ka 0.050 0.040 0.030
Kd 0.402 0.325 0.252
Ks 0.020 0.020 0.020
Ns 10.0
Pr 0.707
Pm 0.0
d 1.0
illum 2
map_Kd textures/bark_pine/pine_bark_diff_2k.jpg
map_Bump -bm 1.0 textures/bark_pine/pine_bark_disp_2k.jpg
norm textures/bark_pine/pine_bark_nor_dx_2k.jpg
map_Pr textures/bark_pine/pine_bark_rough_2k.jpg
map_ao textures/bark_pine/pine_bark_ao_2k.jpg

newmtl log_endgrain
Ka 0.080 0.060 0.035
Kd 0.620 0.470 0.310
Ks 0.020 0.020 0.020
Ns 12.0
Pr 0.800
Pm 0.0
d 1.0
illum 2
map_Kd generated/endgrain_albedo.png
map_Bump -bm 1.0 generated/endgrain_height.png
norm generated/endgrain_normal_dx.png
map_Pr generated/endgrain_roughness.png

newmtl log_barewood
Ka 0.070 0.050 0.030
Kd 0.560 0.410 0.260
Ks 0.020 0.020 0.020
Ns 12.0
Pr 0.780
Pm 0.0
d 1.0
illum 2
map_Kd generated/barewood_albedo.png
map_Bump -bm 1.0 generated/barewood_height.png
norm generated/barewood_normal_dx.png
map_Pr generated/barewood_roughness.png
"""


# ---------------------------------------------------------------------------
# Baked textures (albedo sRGB PNG, DirectX normal map, height, roughness)
# ---------------------------------------------------------------------------
def normal_map_from_height(h, strength):
    gy, gx = np.gradient(h.astype(np.float32))
    nx = -gx * strength
    ny = -gy * strength
    nz = np.ones_like(h, dtype=np.float32)
    ln = np.sqrt(nx * nx + ny * ny + nz * nz)
    n = np.stack((nx / ln, ny / ln, nz / ln), axis=-1)
    return np.clip(n * 0.5 + 0.5, 0.0, 1.0)


def save_rgb(name, arr):
    Image.fromarray(np.clip(arr * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGB").save(os.path.join(GEN, name), optimize=True)


def save_gray(name, arr):
    Image.fromarray(np.clip(arr * 255.0 + 0.5, 0, 255).astype(np.uint8), "L").save(os.path.join(GEN, name), optimize=True)


def bake_endgrain(size=1024, seed=7):
    W = H = size
    ut = (np.arange(W, dtype=np.float32) + 0.5) / W                # image left -> right
    vt = (np.arange(H, dtype=np.float32) + 0.5) / H                # image top -> bottom
    Z = ((ut[None, :] - 0.5) * lb.EG_UV_SCALE).astype(np.float32)
    Y = ((0.5 - vt[:, None]) * lb.EG_UV_SCALE).astype(np.float32)  # row0 = top = +Y
    qy = Y - F32(lb.EG_CY)
    qz = Z - F32(lb.EG_CZ)
    r = np.sqrt(qz * qz + qy * qy)
    ang = np.arctan2(qy, qz)

    warp = (0.32 * np.sin(qz * 95.0 + qy * 61.0) + 0.20 * np.sin(qz * 37.0 - qy * 83.0 + 1.3)
            + 0.10 * np.sin(qy * 140.0 + qz * 17.0 + 0.4)).astype(np.float32)
    phase = r / F32(lb.EG_SPACING) + F32(0.32) * warp + F32(0.06) * np.sin(ang * 3.0 + 0.7)
    ring = 0.5 + 0.5 * np.cos(PI2 * phase)
    late = smoothstep(0.52, 0.96, ring).astype(np.float32)

    Yg = np.broadcast_to(Y, (H, W)).astype(np.float32)
    Zg = np.broadcast_to(Z, (H, W)).astype(np.float32)
    Ptex = np.stack((np.zeros_like(Yg), Yg, Zg), axis=-1) + np.float32([0.13, 0.0, 0.0])
    n_low = lb.fbm3(Ptex * np.float32([1.0, 70.0, 70.0]) + 2.3, seed + 3)
    n_fine = lb.vnoise(Ptex * np.float32([1.0, 520.0, 520.0]) + 1.9, seed + 9)

    rays = 0.5 + 0.5 * np.sin(ang * 190.0 + 1.6 * warp + 8.0 * n_low)
    rays = smoothstep(0.45, 0.85, rays) * (0.35 + 0.65 * smoothstep(0.004, 0.030, r))
    pores = smoothstep(0.70, 0.88, n_fine) * (0.4 + 0.6 * n_low)

    # radial checks aligned with the burn-field constants
    crack = np.zeros_like(r)
    for k, a0 in enumerate(lb.EG_ANGLES):
        aw = F32(a0) + F32(0.14) * np.sin(r * F32(88.0) + F32(k * 1.7)) - F32(0.05) * warp
        da = np.abs(wrap_pi(ang - aw))
        width = 0.00045 + 0.00055 * smoothstep(0.010, 0.070, r)
        crack = np.maximum(crack, 1.0 - smoothstep(0.25, 1.0, da * np.maximum(r, F32(0.004)) / width))
    crack *= smoothstep(0.0, 0.010, r)
    pith = np.exp(-(r / 0.0055) ** 2).astype(np.float32)

    # sRGB albedo
    early = np.asarray((0.700, 0.585, 0.435), dtype=np.float32)
    latec = np.asarray((0.505, 0.360, 0.230), dtype=np.float32)
    alb = early[None, None, :] * (1.0 - late[..., None]) + latec[None, None, :] * late[..., None]
    alb = alb * (0.86 + 0.28 * n_low[..., None])
    alb = alb * (1.0 - 0.16 * rays[..., None]) * (1.0 - 0.30 * pores[..., None])
    alb = alb * (1.0 - np.float32(0.78) * crack[..., None])
    alb = alb * (1.0 - 0.38 * pith[..., None]) + np.asarray((0.20, 0.13, 0.08), dtype=np.float32) * (pith * 0.38)[..., None]
    alb = np.clip(alb, 0.0, 1.0)

    height = 0.58 + 0.30 * late + 0.10 * (n_low - 0.5) + 0.05 * rays - 0.035 * pores - 0.55 * crack - 0.25 * pith
    height = np.clip(height, 0.0, 1.0)
    rough = np.clip(0.74 + 0.12 * late + 0.10 * (n_low - 0.5) - 0.06 * rays + 0.10 * pore_mask(pores) + 0.12 * crack + 0.05 * pith, 0.55, 0.97)
    nrm = normal_map_from_height(height, 7.5).astype(np.float32)

    save_rgb("endgrain_albedo.png", alb)
    save_rgb("endgrain_normal_dx.png", nrm)
    save_gray("endgrain_height.png", height)
    save_gray("endgrain_roughness.png", rough)
    return {"files": ["endgrain_albedo.png", "endgrain_normal_dx.png", "endgrain_height.png", "endgrain_roughness.png"],
            "size": [W, H], "uv_scale_m": lb.EG_UV_SCALE, "ring_centre_yz_m": [lb.EG_CY, lb.EG_CZ],
            "ring_spacing_m": lb.EG_SPACING, "radial_crack_angles_rad": list(lb.EG_ANGLES)}


def pore_mask(pores):
    return np.clip(pores, 0.0, 1.0)


def bake_barewood(size=512, seed=11):
    W = H = size
    ut = ((np.arange(W, dtype=np.float32) + 0.5) / W)[None, :].repeat(H, axis=0)
    vt = ((np.arange(H, dtype=np.float32) + 0.5) / H)[:, None].repeat(W, axis=1)  # top→bottom
    # texture is periodic in U (around the log) — use sin/cos embedding for seamless wrap
    a = ut * PI2
    # fibres run along V (image vertical), which is +V_obj = along the log axis
    Ptex = np.stack((np.cos(a) * 0.9, np.sin(a) * 0.9, vt * 2.6), axis=-1).astype(np.float32) + 2.7
    n_low = lb.fbm3(Ptex * np.float32([1.0, 1.0, 3.4]) + 1.3, seed + 3)
    n_fib = lb.fbm3(Ptex * np.float32([7.0, 7.0, 1.8]) + 4.1, seed + 5)
    n_pore = lb.vnoise(np.stack((np.cos(a) * 7.0, np.sin(a) * 7.0, vt * 34.0), axis=-1).astype(np.float32) + 1.7, seed + 9)

    # growth-ring / fibre bands as vertical stripes with waviness
    stripes = (0.5 + 0.5 * np.sin(a * 37.0 + 1.5 * np.sin(a * 7.0 + vt * 5.0) + 2.3 * n_low)
               + 0.35 * (0.5 + 0.5 * np.sin(a * 91.0 + 2.0 * np.sin(a * 13.0 - vt * 3.0) + 4.0 * n_fib))) / 1.35
    fibre = np.clip(0.55 * stripes + 0.45 * n_fib, 0.0, 1.0)
    pores = smoothstep(0.72, 0.90, n_pore) * smoothstep(0.35, 0.70, n_fib)

    early = np.asarray((0.620, 0.480, 0.320), dtype=np.float32)
    dark = np.asarray((0.400, 0.275, 0.160), dtype=np.float32)
    alb = early[None, None, :] * (1.0 - fibre[..., None]) + dark[None, None, :] * fibre[..., None]
    alb = alb * (0.86 + 0.26 * n_low[..., None]) * (1.0 - 0.30 * pores[..., None])
    alb = np.clip(alb, 0.0, 1.0)

    height = np.clip(0.50 + 0.28 * (fibre - 0.5) + 0.16 * (n_low - 0.5) + 0.04 * np.sin(a * 31.0 + vt * 9.0) - 0.30 * pores, 0.0, 1.0)
    rough = np.clip(0.77 + 0.10 * (0.5 - fibre) + 0.10 * (n_low - 0.5) + 0.10 * pores, 0.60, 0.95)
    nrm = normal_map_from_height(height, 5.0).astype(np.float32)

    save_rgb("barewood_albedo.png", alb)
    save_rgb("barewood_normal_dx.png", nrm)
    save_gray("barewood_height.png", height)
    save_gray("barewood_roughness.png", rough)
    return {"files": ["barewood_albedo.png", "barewood_normal_dx.png", "barewood_height.png", "barewood_roughness.png"],
            "size": [W, H], "note": "procedural pale split/peeled wood, fibres run along +V (log axis); U wraps seamlessly"}


# ---------------------------------------------------------------------------
def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:  # noqa: BLE001
        pass
    os.makedirs(GEN, exist_ok=True)
    specs = [LogSpec(name="log", nx=48, nt=128, nr=11),
             LogSpec(name="log_lod1", nx=24, nt=64, nr=6)]
    meta = {"schema": "firelight.log-model.mesh.v1", "generated_at": dt.datetime.now(dt.timezone.utc).replace(microsecond=0).isoformat(),
            "units": "metres", "axes": "+X along log, +Y up, +Z toward viewer",
            "uv_convention": "OBJ vt: v=0 bottom of image. Normal maps: DirectX (green = image down).",
            "normal_map_tangent_frame": "T = dP/du, B = dP/dv_img (= -dP/dv_obj); T x B = outward N.",
            "lods": {}}
    for spec in specs:
        mesh = build_mesh(spec)
        obj_name = f"{spec.name}.obj"
        write_obj(os.path.join(OUT, obj_name), mesh, "log.mtl")
        np.savez_compressed(os.path.join(GEN, f"log_mesh_{spec.name}.npz"),
                            P=mesh["P"], N=mesh["N"], UV=mesh["UV"], T=mesh["T"], B=mesh["B"],
                            tris=mesh["tris"], tri_mat=mesh["tri_mat"])
        meta["lods"][spec.name] = {"obj": obj_name, "mtl": "log.mtl", "spec": asdict(spec), "stats": mesh["stats"]}
        print(spec.name, json.dumps(mesh["stats"], ensure_ascii=False))
    with open(os.path.join(OUT, "log.mtl"), "w", encoding="ascii", newline="\n") as f:
        f.write(MTL_TEXT)
    meta["baked_endgrain"] = bake_endgrain(1024, seed=7)
    meta["baked_barewood"] = bake_barewood(512, seed=11)
    meta["materials"] = {
        "log_bark": {"maps": {"albedo": "textures/bark_pine/pine_bark_diff_2k.jpg", "normal_dx": "textures/bark_pine/pine_bark_nor_dx_2k.jpg",
                              "roughness": "textures/bark_pine/pine_bark_rough_2k.jpg", "height": "textures/bark_pine/pine_bark_disp_2k.jpg",
                              "ao": "textures/bark_pine/pine_bark_ao_2k.jpg"}, "uv": "u=-theta/2pi*1.0, v=0.12+xf*0.75"},
        "log_endgrain": {"maps": {"albedo": "generated/endgrain_albedo.png", "normal_dx": "generated/endgrain_normal_dx.png",
                                   "roughness": "generated/endgrain_roughness.png", "height": "generated/endgrain_height.png"}, "uv": "planar cap, S=0.162 m; left cap u mirrored"},
        "log_barewood": {"maps": {"albedo": "generated/barewood_albedo.png", "normal_dx": "generated/barewood_normal_dx.png",
                                   "roughness": "generated/barewood_roughness.png", "height": "generated/barewood_height.png"}, "uv": "same as bark; fibres baked along +V (log axis)"},
    }
    meta["burn_constants"] = {"BARK_U_REP": lb.BARK_U_REP, "BARK_V_REP": lb.BARK_V_REP, "BARK_V_OFF": lb.BARK_V_OFF,
                              "LOG_RADIUS": lb.LOG_RADIUS, "LOG_LENGTH": lb.LOG_LENGTH,
                              "EG_CY": lb.EG_CY, "EG_CZ": lb.EG_CZ, "EG_SPACING": lb.EG_SPACING,
                              "EG_ANGLES": list(lb.EG_ANGLES), "EG_UV_SCALE": lb.EG_UV_SCALE}
    with open(os.path.join(GEN, "log_meta.json"), "w", encoding="utf-8") as f:
        json.dump(meta, f, ensure_ascii=False, indent=2)
    print("wrote", os.path.join(GEN, "log_meta.json"))


if __name__ == "__main__":
    main()
