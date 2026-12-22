#!/usr/bin/env python3
"""Validate the Firelight log-model asset: OBJ/MTL structure, manifoldness, maps.

Output: reports/log-model/validation.json.  Read-only on assets.
Run: py -3.10 assets/log_model/scripts/validate_asset.py
"""
from __future__ import annotations

import hashlib
import io
import json
import os
import sys

import numpy as np
from PIL import Image

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
OUT = os.path.join(ROOT, "assets", "log_model")
GEN = os.path.join(OUT, "generated")
REP = os.path.join(ROOT, "reports", "log-model")


def parse_obj(path):
    vertices, uvs, normals = [], [], []
    faces = []  # (mat, [(vi,ti,ni),...])
    mtllib = None
    cur_mat = None
    obj_names, groups = [], []
    with open(path, "r", encoding="ascii") as f:
        for ln, line in enumerate(f, 1):
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            p = s.split()
            tag = p[0]
            if tag == "v":
                vertices.append([float(x) for x in p[1:4]])
            elif tag == "vt":
                uvs.append([float(x) for x in p[1:3]])
            elif tag == "vn":
                normals.append([float(x) for x in p[1:4]])
            elif tag == "f":
                corners = []
                for c in p[1:]:
                    a = c.split("/")
                    vi = int(a[0]); ti = int(a[1]) if len(a) > 1 and a[1] else None; ni = int(a[2]) if len(a) > 2 and a[2] else None
                    corners.append((vi, ti, ni))
                faces.append((cur_mat, corners, ln))
            elif tag == "mtllib":
                mtllib = p[1]
            elif tag == "usemtl":
                cur_mat = p[1]
            elif tag == "o":
                obj_names.append(" ".join(p[1:]))
            elif tag == "g":
                groups.append(" ".join(p[1:]))
    return {"v": np.asarray(vertices, float), "vt": np.asarray(uvs, float), "vn": np.asarray(normals, float),
            "faces": faces, "mtllib": mtllib, "groups": groups, "objects": obj_names}


def validate_obj(path):
    o = parse_obj(path)
    V, VT, VN, faces = o["v"], o["vt"], o["vn"], o["faces"]
    nv, nt, nn = len(V), len(VT), len(VN)
    info = {"file": os.path.relpath(path, ROOT).replace("\\", "/"), "vertices": nv, "uvs": nt, "normals": nn,
            "triangles": 0, "quads_or_ngons": 0, "objects": o["objects"], "groups": o["groups"], "mtllib": o["mtllib"]}
    ok = True
    bad_idx = 0
    tris = []
    mats = []
    for mat, corners, ln in faces:
        if len(corners) != 3:
            info["quads_or_ngons"] += 1
            ok = False
            continue
        vi = []
        good = True
        for (a, b, c) in corners:
            if a is None or b is None or c is None:
                good = False; break
            if not (1 <= a <= nv and 1 <= b <= nt and 1 <= c <= nn):
                good = False; break
            vi.append((a - 1, b - 1, c - 1))
        if not good:
            bad_idx += 1
            ok = False
            continue
        tris.append([x[0] for x in vi]); mats.append(mat)
    info["triangles"] = len(tris)
    info["bad_index_faces"] = bad_idx
    info["finite_vertices"] = bool(np.isfinite(V).all())
    info["finite_uvs"] = bool(np.isfinite(VT).all())
    info["finite_normals"] = bool(np.isfinite(VN).all())
    nlen = np.linalg.norm(VN, axis=1)
    info["normal_length_min_max"] = [float(nlen.min()), float(nlen.max())]
    info["normals_unit_within_2e-3"] = bool(np.all(np.abs(nlen - 1.0) < 2e-3))
    info["uv_min"] = VT.min(axis=0).round(6).tolist(); info["uv_max"] = VT.max(axis=0).round(6).tolist()
    info["bbox_min"] = V.min(axis=0).round(5).tolist(); info["bbox_max"] = V.max(axis=0).round(5).tolist()
    info["extent_m"] = (V.max(axis=0) - V.min(axis=0)).round(5).tolist()
    tris = np.asarray(tris, dtype=np.int64)
    info["material_triangle_counts"] = {str(k): int(v) for k, v in zip(*np.unique(np.asarray(mats, dtype=object), return_counts=True))}
    info["uses_materials"] = sorted(set(str(m) for m in mats))

    # geometric face normals / degenerate / winding
    p0, p1, p2 = V[tris[:, 0]], V[tris[:, 1]], V[tris[:, 2]]
    cr = np.cross(p1 - p0, p2 - p0)
    a2 = np.linalg.norm(cr, axis=1)
    info["degenerate_triangles_area_lt_1e-12"] = int(np.sum(a2 < 1e-12))
    fn = cr / np.maximum(a2[:, None], 1e-30)
    # compare with vertex normals referenced by each face
    vn_ref = VN[np.asarray([[c[2] - 1 for c in cs] for _, cs, _ in faces if len(cs) == 3])]
    info["mean_vertex_vs_face_normal_dot"] = float(np.mean(np.einsum("ij,ij->i", fn, vn_ref.mean(axis=1))))
    # outward check for outer shell via axis radial direction
    cen = (p0 + p1 + p2) / 3.0
    # Log is star-shaped around its centre: both side faces (radial) and cut caps
    # (+-X) have a positive dot product of the geometric normal with the centroid.
    info["outward_geometric_normal_fraction"] = float(np.mean(np.einsum("ij,ij->i", fn, cen) > 0.0))
    info["cap_candidate_triangles"] = int(np.sum(np.abs(fn[:, 0]) > 0.7))
    info["signed_volume_m3"] = float(np.sum(np.einsum("ij,ij->i", p0, np.cross(p1, p2))) / 6.0)
    info["all_finite"] = info["finite_vertices"] and info["finite_uvs"] and info["finite_normals"]

    # --- manifold topology on position-welded vertices --------------------------
    q = np.round(V * 1e5).astype(np.int64)
    _, first, inv = np.unique(q, axis=0, return_index=True, return_inverse=True)
    info["welded_vertices"] = int(len(first))
    info["uv_seam_duplicate_vertices"] = int(nv - len(first))
    wt = inv[tris]  # (M,3)
    edges = {}
    bad_edges = 0
    for tri in wt:
        for a, b in ((tri[0], tri[1]), (tri[1], tri[2]), (tri[2], tri[0])):
            if a == b:
                bad_edges += 1
                continue
            key = (int(min(a, b)), int(max(a, b)))
            edges.setdefault(key, []).append((int(a), int(b)))
    manifold = True
    boundary_edges = 0
    nonmanifold_edges = 0
    inconsistent_edges = 0
    for key, lst in edges.items():
        if len(lst) == 1:
            boundary_edges += 1; manifold = False
        elif len(lst) != 2:
            nonmanifold_edges += 1; manifold = False
        elif lst[0] == lst[1]:
            inconsistent_edges += 1; manifold = False
    info["welded_edges"] = len(edges)
    info["boundary_edges"] = boundary_edges
    info["nonmanifold_edges"] = nonmanifold_edges
    info["inconsistent_winding_edges"] = inconsistent_edges
    info["closed_manifold"] = bool(boundary_edges == 0 and nonmanifold_edges == 0 and inconsistent_edges == 0)
    info["euler_characteristic"] = int(len(first) - len(edges) + len(tris))
    info["euler_is_sphere_2"] = bool(info["euler_characteristic"] == 2)
    # connected components via union-find on welded vertices
    parent = list(range(len(first)))

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    for a, b in edges:
        ra, rb = find(a), find(b)
        if ra != rb:
            parent[ra] = rb
    info["connected_components"] = len({find(i) for i in range(len(first))})

    info["ok"] = bool(info["closed_manifold"] and info["euler_is_sphere_2"] and info["connected_components"] == 1
                      and info["degenerate_triangles_area_lt_1e-12"] == 0 and bad_idx == 0 and info["all_finite"]
                      and info["normals_unit_within_2e-3"] and info["outward_geometric_normal_fraction"] > 0.999
                      and info["signed_volume_m3"] > 0.003 and info["mean_vertex_vs_face_normal_dot"] > 0.90)
    ok = bool(info["ok"])  # return the computed verdict, not the initial flag
    return info, ok


def parse_mtl(path):
    mats = {}
    cur = None
    with open(path, "r", encoding="ascii") as f:
        for line in f:
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            p = s.split(None, 1)
            if p[0] == "newmtl":
                cur = p[1]; mats[cur] = {}
            elif cur is not None:
                mats[cur].setdefault(p[0], []).append(p[1] if len(p) > 1 else "")
    return mats


def main():
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except Exception:  # noqa: BLE001
        pass
    report = {"generated_at": __import__("datetime").datetime.now(__import__("datetime").timezone.utc).replace(microsecond=0).isoformat(),
              "obj": {}, "mtl": {}, "sources": {}, "baked": {}, "all_ok": True}
    for name in ("log.obj", "log_lod1.obj"):
        info, ok = validate_obj(os.path.join(OUT, name))
        report["obj"][name] = info
        report["all_ok"] &= ok
        print(name, "ok=", ok, "closed=", info["closed_manifold"], "euler=", info["euler_characteristic"],
              "vol=", round(info["signed_volume_m3"], 6), "tris=", info["triangles"], "verts=", info["vertices"])

    # ---- MTL and referenced maps ------------------------------------------------
    mtl_path = os.path.join(OUT, "log.mtl")
    mats = parse_mtl(mtl_path)
    mi = {}
    for mat, keys in mats.items():
        item = {"keys": sorted(keys.keys()), "textures": {}}
        for k in ("map_Kd", "norm", "map_Bump", "map_Pr", "map_ao"):
            if k in keys:
                ref = keys[k][-1].split()[-1]
                ab = os.path.normpath(os.path.join(OUT, ref)).replace("\\", "/")
                ex = os.path.isfile(ab)
                rec = {"path": ref, "exists": ex}
                if ex:
                    try:
                        with Image.open(ab) as im:
                            im.verify()
                        with Image.open(ab) as im:
                            im.load()
                            rec.update({"size": list(im.size), "mode": im.mode, "format": im.format})
                        rec["ok"] = True
                    except Exception as e:  # noqa: BLE001
                        rec["ok"] = False; rec["error"] = repr(e)
                item["textures"][k] = rec
        mi[mat] = item
        ok = all(r.get("ok", False) for r in item["textures"].values()) and len(item["textures"]) >= 4
        report["mtl"][mat] = {"item": item, "ok": bool(ok)}
        report["all_ok"] &= bool(ok)
    print("mtl materials:", list(mats.keys()))

    # ---- manifest maps (source hashes + Pillow) ----------------------------------
    man = json.load(open(os.path.join(OUT, "sources.json"), encoding="utf-8"))
    src = {"materials": len(man["materials"]), "maps": 0, "ok_maps": 0, "bytes": 0, "hash_ok": 0, "md5_ok": 0,
           "license": man["providers"][0]["license"], "license_url": man["providers"][0]["license_url"],
           "license_evidence": bool(man["providers"][0].get("license_status", {}).get("http") == 200)}
    problems = []
    for m in man["materials"]:
        for rec in m["maps"]:
            ab = os.path.join(OUT, rec["local"])
            src["maps"] += 1
            try:
                with open(ab, "rb") as f:
                    data = f.read()
                h = hashlib.sha256(data).hexdigest()
                md5 = hashlib.md5(data).hexdigest()
                if h == rec["sha256"]:
                    src["hash_ok"] += 1
                else:
                    problems.append(rec["local"] + ": sha256 mismatch")
                if md5 == rec.get("md5_expected_from_provider"):
                    src["md5_ok"] += 1
                with Image.open(io.BytesIO(data)) as im:
                    im.load()
                    size = list(im.size); mode = im.mode; fmt = im.format
                src["bytes"] += len(data)
                if size == [rec["width"], rec["height"]] and rec.get("valid_pillow"):
                    src["ok_maps"] += 1
                else:
                    problems.append(rec["local"] + ": pillow dims mismatch")
            except Exception as e:  # noqa: BLE001
                problems.append(rec["local"] + ": " + repr(e))
    src["problems"] = problems
    src["ok"] = bool(src["ok_maps"] == src["maps"] == src["hash_ok"] and src["md5_ok"] == src["maps"] and src["license_evidence"])
    report["sources"] = src
    report["all_ok"] &= src["ok"]
    print("sources:", {k: src[k] for k in ("materials", "maps", "ok_maps", "hash_ok", "md5_ok", "bytes", "ok")})

    # ---- baked generator outputs ---------------------------------------------------
    for name in ("endgrain_albedo.png", "endgrain_normal_dx.png", "endgrain_height.png", "endgrain_roughness.png",
                 "barewood_albedo.png", "barewood_normal_dx.png", "barewood_height.png", "barewood_roughness.png"):
        p = os.path.join(GEN, name)
        with Image.open(p) as im:
            im.load()
            report["baked"][name] = {"size": list(im.size), "mode": im.mode, "bytes": os.path.getsize(p), "ok": True}
    report["all_ok"] &= all(v["ok"] for v in report["baked"].values())

    os.makedirs(REP, exist_ok=True)
    with open(os.path.join(REP, "validation.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, ensure_ascii=False, indent=2)
    print("ALL_OK", report["all_ok"])
    return 0 if report["all_ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
