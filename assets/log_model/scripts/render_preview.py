#!/usr/bin/env python3
"""Firelight / log-model: CPU G-buffer rasterizer, PBR-ish preview shading and burn stage sheets.

Writes only inside reports/log-model/** (previews/frames) using assets from
assets/log_model/**.  Not a real-time renderer: it is a validation/reference
renderer that proves the OBJ is a true 3D surface, that the CC0 maps bind and
decode, and visualises the deterministic burn field of log_burn_ref.py.

Run from workspace root (py -3.10 has numpy/Pillow/scipy):
    py -3.10 assets/log_model/scripts/render_preview.py            # everything
    py -3.10 assets/log_model/scripts/render_preview.py --fast     # skip turnaround/hero

Camera: perspective, y-up world, log axis +X.  Shading: Lambert + GGX for
three soft key/fill/rim directionals, hemisphere ambient*AO, optional warm
fire light from below that ramps with progress, deterministic emission bloom.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import sys
import time
from dataclasses import dataclass

import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
OUT = os.path.join(ROOT, "assets", "log_model")
GEN = os.path.join(OUT, "generated")
REP = os.path.join(ROOT, "reports", "log-model")
FRAMES = os.path.join(REP, "frames")
sys.path.insert(0, OUT)
import log_burn_ref as lb  # noqa: E402

F32 = np.float32
U32 = np.uint32


# ---------------------------------------------------------------------------
# Texture handling
# ---------------------------------------------------------------------------
def srgb_to_linear(c):
    c = np.asarray(c, dtype=F32)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4).astype(F32)


class Tex:
    """Float32 image array (H,W,C) with bilinear lookup and OBJ/OpenGL UV origin."""

    def __init__(self, arr):
        self.a = arr.astype(F32)
        if self.a.ndim == 2:
            self.a = self.a[..., None]
        self.h, self.w = self.a.shape[:2]

    @property
    def ch(self):
        return self.a.shape[2]

    def sample(self, u, v, wrap=True):
        u = np.asarray(u, dtype=F32)
        v = np.asarray(v, dtype=F32)
        x = u * self.w - 0.5
        y = (1.0 - v) * self.h - 0.5
        if wrap:
            xi = np.floor(x).astype(np.int64)
            yi = np.floor(y).astype(np.int64)
            x0 = xi % self.w; x1 = (xi + 1) % self.w
            y0 = yi % self.h; y1 = (yi + 1) % self.h
        else:
            x = np.clip(x, 0.0, self.w - 1.0)
            y = np.clip(y, 0.0, self.h - 1.0)
            xi = np.floor(x).astype(np.int64)
            yi = np.floor(y).astype(np.int64)
            x0 = np.clip(xi, 0, self.w - 1); x1 = np.clip(xi + 1, 0, self.w - 1)
            y0 = np.clip(yi, 0, self.h - 1); y1 = np.clip(yi + 1, 0, self.h - 1)
        fx = (x - np.floor(x)).astype(F32)[..., None]
        fy = (y - np.floor(y)).astype(F32)[..., None]
        a = self.a
        c00 = a[y0, x0]; c10 = a[y0, x1]; c01 = a[y1, x0]; c11 = a[y1, x1]
        top = c00 + (c10 - c00) * fx
        bot = c01 + (c11 - c01) * fx
        return (top + (bot - top) * fy).astype(F32)


def load_image(path, mode="RGB"):
    return np.asarray(Image.open(path).convert(mode), dtype=F32) / F32(255.0)


def make_tex_set(alb_path, nrm_path, rough_path, ao_path=None):
    alb = Tex(srgb_to_linear(load_image(alb_path, "RGB")))
    nrm = Tex(load_image(nrm_path, "RGB") * 2.0 - 1.0)
    rough = Tex(load_image(rough_path, "L"))
    ao = Tex(load_image(ao_path, "L")) if ao_path else None
    return {"albedo": alb, "normal": nrm, "roughness": rough, "ao": ao}


def load_assets():
    man = json.load(open(os.path.join(OUT, "sources.json"), encoding="utf-8"))
    by_id = {m["id"]: {x["role"]: os.path.join(OUT, x["local"]) for x in m["maps"]} for m in man["materials"]}
    sets = {}
    b = by_id["bark_pine"]
    sets["bark"] = make_tex_set(b["albedo"], b["normal_dx"], b["roughness"], b["ao"])
    r = by_id["rock_surface"]
    sets["rock"] = make_tex_set(r["albedo"], r["normal_dx"], r["roughness"], r["ao"])
    sets["endgrain"] = make_tex_set(os.path.join(GEN, "endgrain_albedo.png"), os.path.join(GEN, "endgrain_normal_dx.png"),
                                    os.path.join(GEN, "endgrain_roughness.png"))
    sets["barewood"] = make_tex_set(os.path.join(GEN, "barewood_albedo.png"), os.path.join(GEN, "barewood_normal_dx.png"),
                                    os.path.join(GEN, "barewood_roughness.png"))
    # albedo-only extras for the burn palette
    sets["char_tex"] = Tex(srgb_to_linear(load_image(by_id["charred_wood"]["albedo"], "RGB")))
    sets["ash_tex"] = Tex(srgb_to_linear(load_image(by_id["ash_burned_ground"]["albedo"], "RGB")))
    return sets


def normalize(v, eps=1e-12):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), eps)


# ---------------------------------------------------------------------------
# Camera + G-buffer rasterizer
# ---------------------------------------------------------------------------
def camera(az_deg, el_deg, dist, target=(0.0, 0.002, 0.0), fov_deg=27.0):
    az = math.radians(az_deg); el = math.radians(el_deg)
    t = np.asarray(target, dtype=F32)
    eye = t + dist * np.asarray((math.sin(az) * math.cos(el), math.sin(el), math.cos(az) * math.cos(el)), dtype=F32)
    return {"eye": eye, "target": t, "fov": float(fov_deg)}


def cam_basis(cam, W, H):
    eye = np.asarray(cam["eye"], dtype=F32); target = np.asarray(cam["target"], dtype=F32)
    f = normalize(target - eye)
    r = normalize(np.cross(f, np.asarray((0.0, 1.0, 0.0), dtype=F32)))
    u = np.cross(r, f)
    tanv = math.tan(math.radians(cam["fov"]) * 0.5)
    aspect = W / H
    px = np.arange(W, dtype=F32) + F32(0.5)
    py = np.arange(H, dtype=F32) + F32(0.5)
    xc = ((px - W / 2) / (W / 2)) * tanv * aspect
    yc = ((H / 2 - py) / (H / 2)) * tanv
    dirs = f[None, None, :] + r[None, None, :] * xc[None, :, None] + u[None, None, :] * yc[:, None, None]
    return eye, f, r, u, tanv, aspect, dirs.astype(F32)


def build_gbuffer(mesh, cam, W, H, ground_y=-0.0808, progress_note=""):
    t0 = time.time()
    eye, f, r, u, tanv, aspect, dirs = cam_basis(cam, W, H)
    P = mesh["P"]; N = mesh["N"]; UV = mesh["UV"]; Tv = mesh["T"]; Bv = mesh["B"]
    tris = mesh["tris"]; tri_mat = mesh["tri_mat"]
    V = P.astype(F32) - eye[None, :]
    xc = V @ r; yc = V @ u; zc = V @ f
    sx = ((xc / (zc * tanv * aspect)) * 0.5 + 0.5) * W - 0.5
    sy = (0.5 - (yc / (zc * tanv)) * 0.5) * H - 0.5

    depth = np.full((H, W), np.inf, dtype=F32)
    tri_buf = np.full((H, W), -1, dtype=np.int32)
    Pb = np.zeros((H, W, 3), dtype=F32)
    Nb = np.zeros((H, W, 3), dtype=F32)
    UVb = np.zeros((H, W, 2), dtype=F32)
    Tb = np.zeros((H, W, 3), dtype=F32)
    Bb = np.zeros((H, W, 3), dtype=F32)

    sxm = sx[tris]; sym = sy[tris]; zm = zc[tris]  # M,3
    # trivial reject
    minx = np.floor(sxm.min(axis=1)).astype(np.int32); maxx = np.ceil(sxm.max(axis=1)).astype(np.int32)
    miny = np.floor(sym.min(axis=1)).astype(np.int32); maxy = np.ceil(sym.max(axis=1)).astype(np.int32)
    minx = np.clip(minx, 0, W - 1); maxx = np.clip(maxx, 0, W - 1)
    miny = np.clip(miny, 0, H - 1); maxy = np.clip(maxy, 0, H - 1)
    ax0, ax1, ax2 = sxm[:, 0], sxm[:, 1], sxm[:, 2]
    ay0, ay1, ay2 = sym[:, 0], sym[:, 1], sym[:, 2]
    det = (ay1 - ay2) * (ax0 - ax2) + (ax2 - ax1) * (ay0 - ay2)
    visible = (zm.min(axis=1) > 0.02) & (np.abs(det) > 1e-7) & (maxx >= minx) & (maxy >= miny) & (minx < W) & (miny < H)
    idxs = np.nonzero(visible)[0]
    raster_tris = 0
    for ti in idxs:
        i0, i1, i2 = tris[ti]
        x0, x1, x2 = ax0[ti], ax1[ti], ax2[ti]
        y0, y1, y2 = ay0[ti], ay1[ti], ay2[ti]
        z0, z1, z2 = zm[ti]
        xa = int(minx[ti]); xb = int(maxx[ti]); ya = int(miny[ti]); yb = int(maxy[ti])
        xx = np.arange(xa, xb + 1, dtype=F32)[None, :]
        yy = np.arange(ya, yb + 1, dtype=F32)[:, None]
        d = det[ti]
        l0 = ((y1 - y2) * (xx - x2) + (x2 - x1) * (yy - y2)) / d
        l1 = ((y2 - y0) * (xx - x2) + (x0 - x2) * (yy - y2)) / d
        l2 = 1.0 - l0 - l1
        inside = (l0 >= -1e-4) & (l1 >= -1e-4) & (l2 >= -1e-4)
        if not inside.any():
            continue
        iz0, iz1, iz2 = 1.0 / z0, 1.0 / z1, 1.0 / z2
        denom = l0 * iz0 + l1 * iz1 + l2 * iz2
        zval = 1.0 / denom
        sl = (slice(ya, yb + 1), slice(xa, xb + 1))
        closer = inside & (zval < depth[sl])
        if not closer.any():
            continue
        raster_tris += 1
        w0 = l0 * iz0 / denom; w1 = l1 * iz1 / denom; w2 = l2 * iz2 / denom
        depth[sl][closer] = zval[closer]
        tri_buf[sl][closer] = ti
        for buf, attr in ((Pb, P), (Nb, N), (Tb, Tv), (Bb, Bv)):
            val = attr[i0][None, None, :] * w0[..., None] + attr[i1][None, None, :] * w1[..., None] + attr[i2][None, None, :] * w2[..., None]
            buf[sl][closer] = val[closer].astype(F32)
        uvval = UV[i0][None, None, :] * w0[..., None] + UV[i1][None, None, :] * w1[..., None] + UV[i2][None, None, :] * w2[..., None]
        UVb[sl][closer] = uvval[closer].astype(F32)

    mask_log = tri_buf >= 0
    kind = np.full((H, W), -1, dtype=np.int8)
    kind[mask_log] = tri_mat[tri_buf[mask_log]].astype(np.int8)

    # analytic ground plane for every remaining pixel with a downward ray
    dy = dirs[..., 1]
    tg = np.where(dy < -1e-5, (ground_y - eye[1]) / np.minimum(dy, -1e-5), np.inf).astype(F32)
    Pg = eye[None, None, :] + dirs * tg[..., None]
    gmask = (~mask_log) & np.isfinite(tg) & (tg > 0.05) & (tg < 20.0) & (np.abs(Pg[..., 0]) < 2.2) & (np.abs(Pg[..., 2]) < 1.8)
    Pb[gmask] = Pg[gmask].astype(F32)
    Nb[gmask] = np.asarray((0.0, 1.0, 0.0), dtype=F32)
    Tb[gmask] = np.asarray((1.0, 0.0, 0.0), dtype=F32)
    Bb[gmask] = np.asarray((0.0, 0.0, -1.0), dtype=F32)
    UVb[gmask, 0] = Pg[gmask, 0] * F32(0.80) + F32(0.13)
    UVb[gmask, 1] = Pg[gmask, 2] * F32(0.80) + F32(0.31)
    kind[gmask] = 3
    return {"P": Pb, "N": Nb, "UV": UVb, "T": Tb, "B": Bb, "kind": kind, "mask_log": mask_log, "mask_ground": gmask,
            "eye": eye, "f": f, "r": r, "u": u, "dirs": dirs, "W": W, "H": H, "ground_y": ground_y,
            "stats": {"raster_tris": int(raster_tris), "visible_tris": int(len(idxs)), "log_pixels": int(mask_log.sum()),
                      "ground_pixels": int(gmask.sum()), "seconds": round(time.time() - t0, 2)}, "mesh": mesh}


# ---------------------------------------------------------------------------
# Base material sampling (albedo, roughness, normal map, AO)
# ---------------------------------------------------------------------------
def sample_base_material(gb, texsets, seed=7):
    W, H = gb["W"], gb["H"]
    kind = gb["kind"]
    P = gb["P"]; N = gb["N"]; UV = gb["UV"]; Tv = gb["T"]; Bv = gb["B"]
    alb = np.zeros((H, W, 3), dtype=F32)
    rough = np.full((H, W), 0.8, dtype=F32)
    ao = np.ones((H, W), dtype=F32)
    Nbm = N.copy()
    names = {0: "bark", 1: "endgrain", 2: "barewood", 3: "rock"}
    for k, name in names.items():
        m = kind == k
        if not np.any(m):
            continue
        ts = texsets[name]
        uv = UV[m].astype(F32)
        wrap = k != 1  # end-grain uses planar clamp
        a = ts["albedo"].sample(uv[:, 0], uv[:, 1], wrap=wrap)
        alb[m] = a
        rough[m] = ts["roughness"].sample(uv[:, 0], uv[:, 1], wrap=wrap)[:, 0]
        if ts["ao"] is not None:
            ao[m] = ts["ao"].sample(uv[:, 0], uv[:, 1], wrap=wrap)[:, 0]
        nm = ts["normal"].sample(uv[:, 0], uv[:, 1], wrap=wrap)
        n = N[m]; t = Tv[m]; b = Bv[m]
        t = t - n * np.sum(t * n, axis=1, keepdims=True)
        t = normalize(t)
        b = b - n * np.sum(b * n, axis=1, keepdims=True)
        b = b - t * np.sum(b * t, axis=1, keepdims=True)
        b = normalize(b)
        nb = n * nm[:, 2:3] + t * nm[:, 0:1] + b * nm[:, 1:2]
        Nbm[m] = normalize(nb)

    # Ground gets soot/dust darkening and a radial vignette (kept procedural + rock scan detail)
    gm = kind == 3
    if np.any(gm):
        Pg = P[gm]
        rr = np.sqrt(Pg[:, 0] ** 2 + (Pg[:, 2] * 1.25) ** 2)
        vig = 1.0 - np.clip((rr - 0.28) / 0.42, 0.0, 0.72)
        grain = lb.fbm3(Pg * np.asarray((11.0, 9.0, 11.0), dtype=F32) + 4.2, seed + 131)
        alb[gm] = alb[gm] * (0.17 + 0.14 * grain[:, None]) * vig[:, None]
        rough[gm] = np.clip(rough[gm] + 0.05, 0.5, 0.99)
    return {"albedo": alb, "roughness": rough, "ao": ao, "normal": Nbm, "base_normal": Nbm.copy()}


# ---------------------------------------------------------------------------
# Soft shadows on the ground + optional analytic contact darkening
# ---------------------------------------------------------------------------
def ground_shadow_and_ao(gb, Lkey):
    """Soft capsule shadow / contact AO for ground pixels."""
    W, H = gb["W"], gb["H"]
    P = gb["P"]; gm = gb["mask_ground"]
    shadow = np.ones((H, W), dtype=F32)
    if not np.any(gm):
        return shadow
    p = P[gm]
    # march along Lkey toward the log, accumulate coverage of an approximate cylinder
    R = 0.0805
    Lh = 0.216
    occ = np.zeros(p.shape[0], dtype=F32)
    for t in np.linspace(0.02, 0.52, 14):
        q = p + Lkey[None, :].astype(F32) * F32(t)
        inside_z = q[:, 1] ** 2 + q[:, 2] ** 2
        rad = np.sqrt(inside_z)
        cover = (1.0 - np.clip((rad - R * 0.86) / (R * 0.22), 0.0, 1.0)) * \
                (1.0 - np.clip((np.abs(q[:, 0]) - (Lh * 0.86)) / (Lh * 0.20), 0.0, 1.0))
        occ += cover
    shadow[gm] = np.exp(-occ * 0.75).astype(F32)
    # ambient contact occlusion: darken ground right under the log
    d = np.sqrt(np.maximum(np.abs(p[:, 0]) - Lh, 0.0) ** 2 + (p[:, 1] - 0.0) ** 2 + p[:, 2] ** 2)
    # closest distance to the log axis segment
    cx = np.clip(p[:, 0], -Lh, Lh)
    dax = np.sqrt((p[:, 0] - cx) ** 2 + p[:, 1] ** 2 + p[:, 2] ** 2)
    ao_g = 0.55 + 0.45 * np.clip((dax - R) / 0.055, 0.0, 1.0)
    shadow[gm] = shadow[gm] * ao_g.astype(F32)
    return shadow


# ---------------------------------------------------------------------------
# PBR-ish shading
# ---------------------------------------------------------------------------
def ggx_spec(N, V, L, rough):
    Hh = normalize(L + V)
    ndl = np.clip(np.sum(N * L, axis=-1), 0.0, 1.0)
    ndv = np.clip(np.sum(N * V, axis=-1), 1e-4, 1.0)
    ndh = np.clip(np.sum(N * Hh, axis=-1), 0.0, 1.0)
    vdh = np.clip(np.sum(V * Hh, axis=-1), 0.0, 1.0)
    a = np.maximum(rough * rough, 0.03)
    a2 = a * a
    denom = ndh * ndh * (a2 - 1.0) + 1.0
    D = a2 / (math.pi * denom * denom + 1e-7)
    k = (rough + 1.0) ** 2 / 8.0
    Gv = ndv / (ndv * (1 - k) + k)
    Gl = ndl / (ndl * (1 - k) + k)
    F = 0.04 + 0.96 * (1.0 - vdh) ** 5
    spec = D * F * Gv * Gl / np.maximum(4.0 * ndv, 1e-4)
    return np.clip(spec, 0.0, 40.0).astype(F32), ndl


def shade_complete(gb, mat, burn_out, progress, time_s, frame_extra=None):
    """Combine base material + burn result and shade a full frame to sRGB uint8."""
    W, H = gb["W"], gb["H"]
    kind = gb["kind"]; logm = gb["mask_log"]; gm = gb["mask_ground"]; valid = kind >= 0
    P = gb["P"]; N = mat["normal"].copy(); alb = mat["albedo"].copy(); rough = mat["roughness"].copy(); ao = mat["ao"].copy()
    emis = np.zeros((H, W, 3), dtype=F32)

    if burn_out is not None:
        b_albedo = burn_out["albedo"]; b_rough = burn_out["roughness"]; b_emis = burn_out["emission"]; b_relief = burn_out["relief"]
        alb[logm] = b_albedo
        rough[logm] = b_rough
        emis[logm] = b_emis
        # convert relief height buffer to a normal perturbation via screen-space gradient
        Hr = np.zeros((H, W), dtype=F32)
        Hr[logm] = b_relief
        gy, gx = np.gradient(Hr)
        Px = (np.roll(P, -1, axis=1) - np.roll(P, 1, axis=1)) * 0.5
        Py = (np.roll(P, -1, axis=0) - np.roll(P, 1, axis=0)) * 0.5
        vx = logm & np.roll(logm, -1, axis=1) & np.roll(logm, 1, axis=1)
        vy = logm & np.roll(logm, -1, axis=0) & np.roll(logm, 1, axis=0)
        gx = np.where(vx, gx, 0.0); gy = np.where(vy, gy, 0.0)
        dT = -(gx[..., None] * Px + gy[..., None] * Py)
        dT = dT - N * np.sum(dT * N, axis=-1, keepdims=True)
        N = normalize(N + dT * F32(0.0011))
    N = normalize(N)

    V = normalize(gb["eye"][None, None, :] - P)
    lights = [
        (normalize(np.asarray((-0.42, 0.78, 0.55), dtype=F32)), np.asarray((1.0, 0.88, 0.74), dtype=F32), 2.15),
        (normalize(np.asarray((0.70, 0.15, 0.55), dtype=F32)), np.asarray((0.50, 0.62, 0.90), dtype=F32), 0.26),
        (normalize(np.asarray((0.20, 0.50, -0.85), dtype=F32)), np.asarray((1.0, 0.55, 0.28), dtype=F32), 0.85),
    ]
    fireI = 1.9 * float(lb.smoothstep(0.10, 0.55, np.float32(progress))) * (0.88 + 0.12 * math.sin(time_s * 2.7))
    if fireI > 0.001:
        lights.append((normalize(np.asarray((0.05, -0.86, 0.50), dtype=F32)), np.asarray((1.0, 0.34, 0.075), dtype=F32), fireI))

    shadow = ground_shadow_and_ao(gb, lights[0][0])
    # ambient hemisphere
    sky_amb = np.asarray((0.30, 0.35, 0.45), dtype=F32) * 0.26
    gnd_amb = np.asarray((0.26, 0.18, 0.12), dtype=F32) * 0.22
    hemi = gnd_amb[None, None, :] + (sky_amb - gnd_amb)[None, None, :] * (0.5 + 0.5 * N[..., 1:2])
    color = alb * (hemi + gnd_amb[None, None, :] * 0.30) * ao[..., None]
    # extra contact darkening on ground already folded into shadow; apply to ambient for ground
    color[gm] *= (0.55 + 0.45 * shadow[gm])[:, None]

    for li, (L, lc, inten) in enumerate(lights):
        spec, ndl = ggx_spec(N, V, L[None, None, :], rough)
        ndl3 = ndl[..., None]
        direct = alb * ndl3 * (1.0 / math.pi) * 2.2 + spec[..., None] * (ndl3 > 0) * 0.24
        contrib = direct * (lc * inten)[None, None, :]
        if li == 0:
            contrib = contrib * np.where(gm, (0.15 + 0.85 * shadow), 1.0)[..., None]
        elif li == 2:
            contrib = contrib * np.where(gm, 0.5, 1.0)[..., None]
        color += contrib.astype(F32)

    # fake warm glow on the hearth around the log once the fire is established
    if gm.any() and progress > 0.05:
        Pg = P[gm]
        rr = np.sqrt((Pg[:, 0] * 0.9) ** 2 + (Pg[:, 2] * 1.8) ** 2)
        glowd = np.exp(-(rr / 0.22) ** 2) * float(lb.smoothstep(0.08, 0.55, np.float32(progress)))
        flick = 0.78 + 0.22 * np.sin(time_s * 3.1 + Pg[:, 0] * 35.0)
        color[gm] += (np.asarray((1.0, 0.28, 0.055), dtype=F32)[None, :] * (glowd * flick * 0.16)[:, None]).astype(F32)

    color = color + emis

    # sky / background gradient (ray direction based)
    sky = ~valid
    if sky.any():
        yN = np.clip((gb["dirs"][..., 1] + 0.25) / 0.8, 0.0, 1.0)
        top = np.asarray((0.018, 0.021, 0.027), dtype=F32)
        bot = np.asarray((0.055, 0.047, 0.040), dtype=F32)
        color[sky] = (bot[None, :] + (top - bot)[None, :] * yN[sky, None]).astype(F32)

    # bloom from emission only (deterministic gaussian)
    if burn_out is not None and float(np.max(emis)) > 1e-5:
        from scipy.ndimage import gaussian_filter
        E = emis
        bloom = (0.38 * gaussian_filter(E, sigma=(4.5, 4.5, 0), mode="nearest")
                 + 0.22 * gaussian_filter(E, sigma=(14.0, 14.0, 0), mode="nearest")
                 + 0.10 * gaussian_filter(E, sigma=(34.0, 34.0, 0), mode="nearest"))
        color = color + bloom.astype(F32)

    # exposure, filmic tonemap (ACES fit), sRGB gamma
    exposure = 0.98 if frame_extra is None else float(frame_extra.get("exposure", 0.98))
    x = np.maximum(color * F32(exposure), 0.0)
    x = (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)
    x = np.clip(x, 0.0, 1.0) ** (1.0 / 2.2)
    # subtle vignette
    yy, xx = np.mgrid[0:H, 0:W].astype(F32)
    vx = (xx / (W - 1) - 0.5) * 2.0; vy = (yy / (H - 1) - 0.5) * 2.0
    vig = 1.0 - 0.20 * np.clip((vx * vx + vy * vy) * 0.55, 0.0, 1.0)
    x = x * vig[..., None]
    return np.clip(x * 255.0 + 0.5, 0, 255).astype(np.uint8)


# ---------------------------------------------------------------------------
# Burn palette for the log pixels
# ---------------------------------------------------------------------------
def prepare_burn(gb, mat, texsets, progress_time=1.4, seed=7):
    logm = gb["mask_log"]
    P = gb["P"][logm].astype(F32)
    N = mat["normal"][logm].astype(F32)
    kind = gb["kind"][logm].astype(np.int32)
    alb = mat["albedo"][logm].astype(F32)
    rough = mat["roughness"][logm].astype(F32)
    t0 = time.time()
    bf = lb.BurnField(P, N, kind, seed)
    # texture-driven char / ash palette, sampled in object space (deterministic)
    x = P[:, 0]; th = np.arctan2(P[:, 2], P[:, 1])
    u_char = (x * 2.2 + 0.13).astype(F32); v_char = (th / (2 * math.pi) * 1.4 + 0.37 + x * 0.8).astype(F32)
    char_t = texsets["char_tex"].sample(u_char, v_char, wrap=True)
    char_col = char_t * F32(1.60) * (F32(0.78) + F32(0.5) * bf.grain)[:, None]
    u_ash = (x * 2.4 + 0.21).astype(F32); v_ash = (th / (2 * math.pi) * 1.1 + 0.31).astype(F32)
    ash_t = texsets["ash_tex"].sample(u_ash, v_ash, wrap=True)
    ash_luma = (ash_t[..., 0] * 0.2126 + ash_t[..., 1] * 0.7152 + ash_t[..., 2] * 0.0722)
    ash_col = (ash_luma[:, None] + (ash_t - ash_luma[:, None]) * F32(0.46)) * F32(2.10) + F32(0.012)
    ash_col = ash_col * np.asarray((1.0, 0.965, 0.90), dtype=F32)[None, :]
    ash_col = ash_col * (F32(0.86) + F32(0.24) * (bf.ash_fine - F32(0.5)))[:, None]
    bf.set_base(alb, rough)
    print(f"  BurnField: {len(P)} log pixels, {time.time()-t0:.2f}s")
    return {"bf": bf, "char_col": char_col.astype(F32), "ash_col": ash_col.astype(F32), "logm": logm}


def evaluate_burn_frame(gb, mat, prep, texsets, progress, time_s=1.4, ember_intensity=1.0):
    t0 = time.time()
    logm = prep["logm"]
    ev = prep["bf"].evaluate(progress, time_s, ember_intensity, prep["char_col"], prep["ash_col"])
    out = {"albedo": ev["albedo"], "roughness": ev["roughness"], "emission": ev["emission"], "relief": ev["relief"],
           "internal": ev}
    img = shade_complete(gb, mat, out, progress, time_s)
    return img.astype(np.uint8), ev, round(time.time() - t0, 2)


# ---------------------------------------------------------------------------
# Image composition helpers
# ---------------------------------------------------------------------------
def get_font(size):
    for p in (r"C:\Windows\Fonts\segoeui.ttf", r"C:\Windows\Fonts\arial.ttf"):
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, size)
            except Exception:  # noqa: BLE001
                pass
    return ImageFont.load_default()


def label_bar(width, height, title, sub="", bg=(13, 14, 16), fg=(236, 232, 226), subfg=(165, 165, 162)):
    bar = Image.new("RGB", (width, height), bg)
    d = ImageDraw.Draw(bar)
    d.text((14, 8), title, fill=fg, font=get_font(max(15, int(height * 0.36))))
    if sub:
        d.text((14, int(height * 0.52)), sub, fill=subfg, font=get_font(max(12, int(height * 0.27))))
    return bar


def make_sheet(images, labels, cols, path, title=None, panel_bar=58, top_bar=0, sublabels=None):
    n = len(images)
    rows = (n + cols - 1) // cols
    w, h = images[0].size
    sheet = Image.new("RGB", (cols * w, rows * (h + panel_bar) + top_bar), (10, 11, 13))
    d = ImageDraw.Draw(sheet)
    if top_bar and title:
        d.text((20, 14), title, fill=(242, 238, 230), font=get_font(30))
    for i, (im, lab) in enumerate(zip(images, labels)):
        c = i % cols; r = i // cols
        x = c * w; y = top_bar + r * (h + panel_bar)
        sheet.paste(im, (x, y))
        bar = label_bar(w, panel_bar, lab, sublabels[i] if sublabels else "")
        sheet.paste(bar, (x, y + h))
        d.rectangle([x, y + h, x + w - 1, y + h + panel_bar - 1], outline=(38, 40, 45))
    sheet.save(path, optimize=True)
    return sheet


def make_stage_card(W, H):
    """Reading-guide card for the 6th cell of the quarter-stage sheet (fits 640x440)."""
    card = Image.new("RGB", (W, H), (14, 15, 18))
    cd = ImageDraw.Draw(card)
    cd.text((32, 24), "Как читать стадии", fill=(240, 235, 225), font=get_font(26))
    y0 = 86
    if H < 430:  # small fallback for odd preview sizes
        y0 = 62
    lines = [
        "progress 0..1 — глобальный параметр; b(P) — локальная",
        "доля выгорания. Фронт идёт от контакта: низ полена,",
        "нижние кромки торцов, пятна (маска contact, 3D).",
        "",
        "0.00  свежая кора / торец / скол",
        "0.25  потемнение, первые трещины на контакте",
        "0.50  угольные пластины, оранжевые ядра трещин",
        "0.75  зола пятнами, тление в глубине швов",
        "1.00  пепел + остывающие тлеющие трещины",
        "",
        "CPU-референс, numpy G-buffer 640x440; не фотореализм.",
        "time=1.4 c, seed=7, exposure=0.98, emberIntensity=1.0.",
    ]
    cd.multiline_text((32, y0), "\n".join(lines), fill=(208, 203, 194), font=get_font(16), spacing=7)
    return card


def colorize(field, stops):
    """Map [0,1] field through blackbody-like color stops (linear sRGB interpolation)."""
    stops = sorted(stops)
    xs = np.array([s[0] for s in stops], dtype=F32)
    cs = np.array([s[1] for s in stops], dtype=F32) / 255.0
    f = np.clip(np.asarray(field, dtype=F32), 0.0, 1.0)
    out = np.zeros(f.shape + (3,), dtype=F32)
    for c in range(3):
        out[..., c] = np.interp(f, xs, cs[:, c])
    return np.clip(out * 255.0 + 0.5, 0, 255).astype(np.uint8)


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:  # noqa: BLE001
        pass
    ap = argparse.ArgumentParser()
    ap.add_argument("--fast", action="store_true")
    ap.add_argument("--panel-w", type=int, default=640)
    ap.add_argument("--panel-h", type=int, default=440)
    args = ap.parse_args()
    os.makedirs(FRAMES, exist_ok=True)
    mesh = np.load(os.path.join(GEN, "log_mesh_log.npz"))
    texsets = load_assets()
    print("assets loaded")

    # ---------------- main stage camera G-buffer -----------------------------
    W, H = args.panel_w, args.panel_h
    cam = camera(52.0, 17.0, 0.76, target=(-0.004, 0.002, 0.0), fov_deg=26.5)
    gb = build_gbuffer(mesh, cam, W, H)
    print("gbuffer", gb["stats"])
    mat = sample_base_material(gb, texsets)
    prep = prepare_burn(gb, mat, texsets)
    time_s = 1.4
    stats = {"gbuffer": gb["stats"], "stages": {}}

    # fresh preview at panel res
    img_fresh, ev0, _ = evaluate_burn_frame(gb, mat, prep, texsets, 0.0, time_s)
    Image.fromarray(img_fresh).save(os.path.join(FRAMES, "stage_000.png"))

    stages6 = [0.0, 0.2, 0.4, 0.6, 0.8, 1.0]
    stages5 = [0.0, 0.25, 0.5, 0.75, 1.0]
    frames = {}
    for p in sorted(set(stages6 + stages5 + [0.6])):
        if p == 0.0:
            frames[p] = img_fresh
            ev = ev0
        else:
            frames[p], ev, sec = evaluate_burn_frame(gb, mat, prep, texsets, p, time_s)
            print(f"  stage {p:.2f} rendered ({sec}s)")
        stats["stages"][f"{p:.2f}"] = {
            "burn_min": float(ev["burn"].min()), "burn_max": float(ev["burn"].max()), "burn_mean": float(ev["burn"].mean()),
            "ash_mean": float(ev["ash"].mean()), "crack_mean": float(ev["crack_core"].mean()),
            "ember_mean": float(ev["ember"].mean()), "ember_max": float(ev["ember"].max()),
            "emission_max": float(ev["emission"].max()), "temperatureK_mean": float(ev["temperatureK"].mean()),
            "temperatureK_max": float(ev["temperatureK"].max()),
        }
        Image.fromarray(frames[p]).save(os.path.join(FRAMES, f"stage_{int(round(p*100)):03d}.png"))

    # 6-stage main sheet
    sheet6 = make_sheet([Image.fromarray(frames[p]) for p in stages6],
                        [f"burn progress {p:.2f}" for p in stages6], 3,
                        os.path.join(REP, "burn_stages.png"), panel_bar=52,
                        sublabels=[
                            "свежая древесина: кора, скол, торцевые кольца",
                            "низ и торцы: потемнение, первые трещины",
                            "фронт пиролиза поднимается, тлеющие швы",
                            "глубокий обугленный слой, зола пятнами",
                            "зола/уголь, свечение в ядрах трещин",
                            "пепел и остывающие тлеющие трещины",
                        ])
    # 6th cell = compact reading guide (keeps the 3x2 grid complete)
    card = make_stage_card(W, H)
    sheet5 = make_sheet([Image.fromarray(frames[p]) for p in stages5] + [card],
                        [f"burn progress {p:.2f}" for p in stages5] + ["пояснение к шкале"], 3,
                        os.path.join(REP, "burn_stages_quarters.png"), panel_bar=44)
    print("stage sheets written")

    # ---------------- diagnostic field sheet at 0.6 -------------------------
    ev6 = prep["bf"].evaluate(0.6, time_s, 1.0, prep["char_col"], prep["ash_col"])
    logm = gb["mask_log"]
    Hb, Wb = gb["H"], gb["W"]
    fields = {}
    bmap = np.zeros((Hb, Wb), dtype=F32); bmap[logm] = ev6["burn"]
    cmap = np.zeros((Hb, Wb), dtype=F32); cmap[logm] = ev6["crack_core"]
    emap = np.zeros((Hb, Wb), dtype=F32); emap[logm] = ev6["ember"]
    tmap = np.zeros((Hb, Wb), dtype=F32); tmap[logm] = np.clip((ev6["temperatureK"] - 300.0) / 1150.0, 0.0, 1.0)
    amap = np.zeros((Hb, Wb), dtype=F32); amap[logm] = ev6["ash"]
    fields["burn"] = colorize(bmap, [(0.0, (9, 12, 18)), (0.25, (34, 42, 60)), (0.5, (160, 82, 38)), (0.75, (239, 160, 53)), (1.0, (255, 245, 200))])
    fields["crack"] = colorize(cmap, [(0.0, (8, 9, 11)), (0.3, (40, 66, 86)), (0.7, (130, 190, 220)), (1.0, (245, 250, 255))])
    fields["ember"] = colorize(emap, [(0.0, (6, 5, 5)), (0.18, (58, 14, 8)), (0.45, (200, 54, 8)), (0.75, (255, 140, 24)), (1.0, (255, 242, 170))])
    fields["temp"] = colorize(tmap, [(0.0, (10, 12, 20)), (0.22, (20, 58, 92)), (0.45, (150, 40, 62)), (0.7, (247, 160, 40)), (1.0, (255, 250, 220))])
    fpath = os.path.join(REP, "burn_fields_progress_0.60.png")
    make_sheet([Image.fromarray(fields[k]) for k in ("burn", "crack", "ember", "temp")],
               ["burn b(P)  [0..1]", "crack_core  (швы)", "ember / glow", "T_local, K  (300..1450 → 0..1)"], 2, fpath, panel_bar=46)
    # raw field stats for report
    stats["fields_at_0.60"] = {k: [float(ev6[k].min()), float(ev6[k].mean()), float(ev6[k].max())] for k in ("burn", "ash", "crack_core", "crack_halo", "ember", "temperatureK", "roughness", "relief")}
    stats["nonfinite"] = {k: int(np.sum(~np.isfinite(np.asarray(ev6[k], dtype=np.float64)))) for k in ("burn", "ash", "crack_core", "ember", "temperatureK", "roughness")}

    if args.fast:
        json.dump(stats, open(os.path.join(REP, "render_stats.json"), "w", encoding="utf-8"), indent=2)
        print("fast mode: skipped hero/turnaround")
        return

    # ---------------- hero preview, larger res ------------------------------
    hw, hh = 1280, 860
    gbh = build_gbuffer(mesh, cam, hw, hh)
    math_ = sample_base_material(gbh, texsets)
    preph = prepare_burn(gbh, math_, texsets)
    hero, evh, _ = evaluate_burn_frame(gbh, math_, preph, texsets, 0.0, time_s)
    Image.fromarray(hero).save(os.path.join(REP, "preview_fresh.png"), optimize=True)
    print("hero preview written", gbh["stats"])

    # ---------------- 4-view turnaround (fresh) -----------------------------
    views = [(32.0, 18.0, 0.86), (122.0, 18.0, 0.86), (212.0, 20.0, 0.86), (302.0, 18.0, 0.86)]
    tW, tH = 600, 420
    timgs = []
    for k, (az, el, dist) in enumerate(views):
        c = camera(az, el, dist, target=(0.0, 0.004, 0.0), fov_deg=27.0)
        gbt = build_gbuffer(mesh, c, tW, tH)
        matt = sample_base_material(gbt, texsets)
        prept = prepare_burn(gbt, matt, texsets)
        imt, _, _ = evaluate_burn_frame(gbt, matt, prept, texsets, 0.0, time_s)
        timgs.append(Image.fromarray(imt))
        print("  turnaround view", k, gbt["stats"])
    make_sheet(timgs, [f"вид {k+1}: азимут {v[0]:.0f}°, элевация {v[1]:.0f}°" for k, v in enumerate(views)], 2,
               os.path.join(REP, "preview_turnaround.png"), panel_bar=40)

    stats["timing_note"] = "CPU numpy rasterizer; panel 640x440 hero 1280x860; not a real-time benchmark"
    with open(os.path.join(REP, "render_stats.json"), "w", encoding="utf-8") as f:
        json.dump(stats, f, ensure_ascii=False, indent=2)
    print("done")


if __name__ == "__main__":
    main()
