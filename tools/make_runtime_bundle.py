"""Write the Stage VI-final runtime bundle inventory with SHA-256 hashes.

Run: py -3.10 experiments/stage6-final/tools/make_runtime_bundle.py
Outputs reports/stage6-final/artifacts/runtime-bundle.json and runtime-bundle.txt.

The inventory follows ResolvePaths()/FinalRenderer::init in the merged source and the
resources actually loaded in logs/captures/final/final-bt5.0-1600x900.log:
  * one /MT game exe (Jolt statically linked; no bundled third-party DLLs),
  * the six HLSL files compiled at startup (firelight_render includes four of them),
  * stage6-final's splitwood models/MTL/maps,
  * the root assets/log_model files read by the log/rack materials, char/ash palettes
    and the 18 environment maps.
"""
from __future__ import annotations

import hashlib
import json
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WS = ROOT.parents[1]
OUTDIR = WS / "reports" / "stage6-final" / "artifacts"

items: list[tuple[str, str, str]] = []


def add(group: str, path: str, role: str) -> None:
    items.append((group, path, role))


add("game_exe", "experiments/stage6-final/bin/FirelightStage6Final.exe", "merged Stage VI final executable; /MT, no bundled DLLs")
for name, role in [
    ("firelight_render.hlsl", "main vertex/pixel shader; includes the next four HLSL files"),
    ("log_burn_char.hlsl", "pyrolysis / char-burn lighting include"),
    ("legacy_fire.hlsl", "legacy fire volume include (compiled; inactive while CF_MODE=1/contact path is selected)"),
    ("contact_fire.hlsl", "contact-rooted tongue + subtle smoke include"),
    ("env_render.hlsl", "firebox / hearth environment + contact-bounce shading include"),
    ("hud_overlay.hlsl", "cached GDI+ HUD overlay shader"),
]:
    add("shaders", f"experiments/stage6-final/src/{name}", role)

split = "experiments/stage6-final/assets/splitwood/models"
add("splitwood_assets", f"{split}/splitwood.mtl", "materials for the four split-log variants")
for name in ("split_quarter_oak.obj", "split_quarter_ash.obj", "split_half_birch.obj", "split_kindling_birch.obj"):
    add("splitwood_assets", f"{split}/{name}", "real split-log mesh (rendered + convex-hull collision)")
for rel in ("textures/bark_pine/pine_bark_diff_2k.jpg", "textures/bark_pine/pine_bark_nor_dx_2k.jpg",
            "textures/bark_pine/pine_bark_rough_2k.jpg", "textures/bark_pine/pine_bark_ao_2k.jpg",
            "textures/cleaved_hardwood/cleft_albedo.png", "textures/cleaved_hardwood/cleft_normal_dx.png",
            "textures/cleaved_hardwood/cleft_roughness.png", "textures/cleaved_hardwood/cleft_ao.png",
            "textures/cleaved_hardwood/endgrain_atlas_albedo.png", "textures/cleaved_hardwood/endgrain_atlas_normal_dx.png",
            "textures/cleaved_hardwood/endgrain_atlas_roughness.png", "textures/cleaved_hardwood/endgrain_atlas_ao.png"):
    add("splitwood_assets", f"{split}/{rel}", "splitwood PBR map requested by splitwood.mtl")
add("root_log_assets", "assets/log_model/log.obj", "round-log/rack-shelf source mesh (environment material root)")
add("root_log_assets", "assets/log_model/log.mtl", "round-log materials; resolves the root bark/generated maps")
for rel in ("bark_pine/pine_bark_diff_2k.jpg", "bark_pine/pine_bark_nor_dx_2k.jpg",
            "bark_pine/pine_bark_rough_2k.jpg", "bark_pine/pine_bark_ao_2k.jpg"):
    add("root_log_assets", f"assets/log_model/textures/{rel}", "round-log/rack bark PBR map")
for rel in ("endgrain_albedo.png", "endgrain_normal_dx.png", "endgrain_roughness.png",
            "barewood_albedo.png", "barewood_normal_dx.png", "barewood_roughness.png"):
    add("root_log_assets", f"assets/log_model/generated/{rel}", "round-log generated endgrain/barewood map")
add("root_log_assets", "assets/log_model/textures/charred_wood/japanese_wooden_wall_diff_2k.jpg", "char palette")
for rel in ("ash_burned_ground/burned_ground_01_diff_2k.jpg", "ash_burned_ground/burned_ground_01_nor_dx_2k.jpg",
            "ash_burned_ground/burned_ground_01_rough_2k.jpg", "ash_burned_ground/burned_ground_01_disp_2k.jpg"):
    add("root_log_assets", f"assets/log_model/textures/{rel}", "ash palette / environment ash map")
for rel in ("brick_fired_clay/medieval_red_brick_diff_2k.jpg", "brick_fired_clay/medieval_red_brick_nor_dx_2k.jpg",
            "brick_fired_clay/medieval_red_brick_rough_2k.jpg", "brick_fired_clay/medieval_red_brick_disp_2k.jpg",
            "brick_fired_clay/medieval_red_brick_ao_2k.jpg", "rock_surface/rock_surface_diff_1k.jpg",
            "rock_surface/rock_surface_nor_dx_1k.jpg", "rock_surface/rock_surface_rough_1k.jpg",
            "rock_surface/rock_surface_disp_1k.jpg", "rock_surface/rock_surface_ao_1k.jpg",
            "sand_01/sand_01_diff_1k.jpg", "sand_01/sand_01_nor_dx_1k.jpg",
            "sand_01/sand_01_rough_1k.jpg", "sand_01/sand_01_disp_1k.jpg"):
    add("root_log_assets", f"assets/log_model/textures/{rel}", "environment PBR map loaded for env_render (bound t6..t23)")


def main() -> int:
    files = []
    missing = []
    for group, rel, role in items:
        p = WS / rel
        if not p.is_file():
            missing.append(rel)
            continue
        files.append({"path": rel, "group": group, "role": role, "bytes": p.stat().st_size,
                      "sha256": hashlib.sha256(p.read_bytes()).hexdigest()})
    if missing:
        raise SystemExit("missing runtime files: " + ", ".join(missing))
    counts = Counter(f["group"] for f in files)
    by_group = {}
    for g in counts:
        fs = [f for f in files if f["group"] == g]
        by_group[g] = {"count": len(fs), "bytes": sum(f["bytes"] for f in fs)}
    result = {
        "entrypoint": "experiments/stage6-final/bin/FirelightStage6Final.exe",
        "workspace_relative_paths": True,
        "notes": [
            "Copy the listed paths preserving their workspace-relative layout. The executable resolves the shaders/splitwood assets relative to experiments/stage6-final and the root log assets by walking up to the directory containing assets/log_model/log.obj.",
            "Only system Windows/D3D11/DXGI/D3DCompiler/WIC/GDI+/shell libraries are needed; Jolt is statically linked (/MT).",
            "Not listed because the exe does not read them at runtime: src/*.cpp/.h, obj/, lib/, vendor/, tests/, tools/, scripts/, backups/, the splitwood manifest and two *_height.png maps (the renderer requests albedo/normal/roughness/ao only).",
        ],
        "summary": {"files": len(files), "bytes": sum(f["bytes"] for f in files), "groups": by_group},
        "files": files,
    }
    OUTDIR.mkdir(parents=True, exist_ok=True)
    (OUTDIR / "runtime-bundle.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    (OUTDIR / "runtime-bundle.txt").write_text("\n".join(f["path"] for f in files) + "\n", encoding="utf-8")
    print(f"wrote runtime-bundle.json: {len(files)} files, {result['summary']['bytes']} bytes")
    for g, c in counts.items():
        print(f"  {g:18s} {c:2d} files, {by_group[g]['bytes']} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
