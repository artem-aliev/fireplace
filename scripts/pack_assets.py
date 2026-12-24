#!/usr/bin/env python3
"""Pack Firelight's runtime shaders/models/textures into one embedded RCDATA archive.

The runtime inventory is artifacts/runtime-bundle.json (the public repo's
repo-relative inventory: 54 data files: 6 HLSL sources, 17 splitwood files,
31 log_model files).  Every file is hashed and checked against that inventory.
Exactly the four shaders intentionally changed by the burn-geometry and
char/facade work (firelight_render.hlsl, log_burn_char.hlsl,
contact_fire.hlsl, env_render.hlsl) differ from the base inventory, and their
size + SHA-256 are pinned in EXPECTED_MODIFIED below.  Any other drift is a
hard error so stale/missing runtime assets can never silently ship.

Outputs (all deterministic; no timestamps):
  obj/assets.pak             archive: 32-byte header, entry table, payload
  obj/embedded_assets.rc     Windows resource script: 101 RCDATA "assets.pak"
  obj/embedded_pack_id.h     C++ header: full pack SHA-256 + counts
  artifacts/pack-manifest.json / artifacts/embedded-files.txt

Archive layout (little-endian):
  header  : char magic[8]="FLPAK1\\r\\n"; uint32 version=1; uint32 count;
            uint64 payloadSize; uint64 payloadOffset (absolute byte offset)
  entry i : uint32 pathLen; uint64 offset (relative to payload start);
            uint64 size; uint8 sha256[32]; char path[pathLen]  ('/' separated)
  payload : concatenated file bytes in ascending path order
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
WORKSPACE = PROJECT.parents[1]

MAGIC = b"FLPAK1\r\n"
VERSION = 1
RESOURCE_ID = 101
EXPECTED_COUNT = 54
# v0.2: all six runtime HLSL sources had their development-stage comments
# stripped (code bytes unchanged).  artifacts/runtime-bundle.json now records
# the actual v0.2 shader sizes/hashes and this is the payload of all 54 files.
# Historical v0.1 payload was 94,614,439 bytes.
EXPECTED_INVENTORY_PAYLOAD_BYTES = 94635140
# The four shaders carrying the facade / char / contact-fire / floor-ash work
# stay pinned by exact size and SHA-256 below; legacy_fire.hlsl and
# hud_overlay.hlsl are covered by the inventory hashes.  v0.2 changes shader
# comments only except env_render.hlsl, which carries the v0.2 floor/ash/bay
# environment pass (functional).
# [stage12-4k] +4836 B: firelight_render.hlsl carries the hi-res adaptive
# composite entry points (CompositeTrimPS / CompositeScalePS); all other
# runtime files are unchanged from v0.2.
# [stage14 wood niche] env_render.hlsl carries the arched wood niche + stone
# archivolt/corbels, firelight_render.hlsl carries the niche shelf shading and
# the recess-attenuated spare-log lighting.  Sizes/hashes are the stage14 pins.
# [v0.4 final comment cleanup] env_render.hlsl +2 B: the shelf comment now says
# "the physics header" instead of naming a source file with a dev-stage prefix;
# no code/pixel change.  Snapshot payload therefore 94,661,426 B.
EXPECTED_SNAPSHOT_PAYLOAD_BYTES = 94661426
EXPECTED_GROUPS = {"shaders": 6, "splitwood_assets": 17, "root_log_assets": 31}
# The four feature-modified runtime HLSL files are pinned by exact size and
# SHA-256.  Every other runtime file must be byte-identical to
# artifacts/runtime-bundle.json (which now carries the v0.2 comment-stripped
# shader hashes for all six HLSL files).
EXPECTED_MODIFIED = {
    "src/firelight_render.hlsl": (81673, "e23284b2a793a89f9c0f44a8f02f0850e5e1ff5217aff0e3a2484d6162253b69"),
    "src/log_burn_char.hlsl": (32694, "16db3a07ebfdfb810d97f74284c8204f2506c23309d70b9a823524ec72a2b881"),
    "src/contact_fire.hlsl": (18460, "fda7aead815609204138d8ee92be2ed886222b46d7619f0431997a0fbf1c7b7e"),
    "src/env_render.hlsl": (83984, "b23c72c00d58100eabe4f050a7dbffef16c5a68a5b679c48551cfc327029c593"),
}
ALLOWED_SNAPSHOT_DIFF = set(EXPECTED_MODIFIED)
STAGE6_EXE_PREFIX = "experiments/stage6-final/"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--inventory", default=str(PROJECT / "artifacts" / "runtime-bundle.json"))
    ap.add_argument("--out-dir", default=str(PROJECT / "obj"))
    ap.add_argument("--manifest-dir", default=str(PROJECT / "artifacts"))
    args = ap.parse_args()

    inventory_path = Path(args.inventory).resolve()
    out_dir = Path(args.out_dir).resolve()
    manifest_dir = Path(args.manifest_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    manifest_dir.mkdir(parents=True, exist_ok=True)

    inv_raw = inventory_path.read_bytes()
    inv = json.loads(inv_raw.decode("utf-8"))
    entries: list[dict] = []
    group_counts: dict[str, int] = {}
    problems: list[str] = []
    for f in inv["files"]:
        group = f["group"]
        if group == "game_exe":
            continue
        ip = f["path"]
        if ip.startswith(STAGE6_EXE_PREFIX):
            rel = ip[len(STAGE6_EXE_PREFIX):]
        elif ip.startswith("src/") or ip.startswith("assets/splitwood/"):
            # The public tree stores its own repo-relative runtime inventory.
            rel = ip
        elif ip.startswith("assets/log_model/"):
            rel = ip
        else:
            problems.append(f"inventory path outside the snapshot mapping: {ip}")
            continue
        src = PROJECT / rel
        if not src.is_file():
            problems.append(f"missing snapshot file: {rel}")
            continue
        data = src.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        inv_match = digest == f["sha256"]
        if rel in EXPECTED_MODIFIED:
            exp_bytes, exp_sha = EXPECTED_MODIFIED[rel]
            if len(data) != exp_bytes or digest != exp_sha:
                problems.append(f"pinned modified shader does not match the pinned size/SHA-256: {rel} ({len(data)} B {digest[:16]} != {exp_bytes} B {exp_sha[:16]})")
        elif len(data) != f["bytes"] or not inv_match:
            problems.append(f"unexpected drift vs the runtime inventory: {rel} ({len(data)} B {digest[:16]} != {f['bytes']} B {f['sha256'][:16]})")
        entries.append({
            "rel": rel, "group": group, "role": f.get("role", ""),
            "bytes": len(data), "sha256": digest,
            "inventory_sha256": f["sha256"], "inventory_match": inv_match,
        })
        group_counts[group] = group_counts.get(group, 0) + 1

    if len(entries) != EXPECTED_COUNT:
        problems.append(f"runtime inventory has {len(entries)} data files, expected {EXPECTED_COUNT}")
    if group_counts != EXPECTED_GROUPS:
        problems.append(f"runtime group counts {group_counts} != {EXPECTED_GROUPS}")
    total_bytes = sum(e["bytes"] for e in entries)
    if total_bytes != EXPECTED_SNAPSHOT_PAYLOAD_BYTES:
        problems.append(f"payload bytes {total_bytes} != expected {EXPECTED_SNAPSHOT_PAYLOAD_BYTES}")
    inv_total = sum(f["bytes"] for f in inv["files"] if f["group"] != "game_exe")
    if inv_total != EXPECTED_INVENTORY_PAYLOAD_BYTES:
        problems.append(f"inventory payload bytes {inv_total} != expected {EXPECTED_INVENTORY_PAYLOAD_BYTES}")
    if problems:
        for p in problems:
            print("PACK ERROR:", p, file=sys.stderr)
        return 1

    entries.sort(key=lambda e: e["rel"])
    seen: set[str] = set()
    for e in entries:
        rel = e["rel"]
        if rel in seen:
            raise SystemExit(f"duplicate runtime path {rel}")
        seen.add(rel)
        parts = rel.split("/")
        if any(p in ("", ".", "..") for p in parts) or "\\" in rel or ":" in rel or rel.startswith("/"):
            raise SystemExit(f"unsafe relative path in snapshot: {rel!r}")
        if not all(c.isalnum() or c in "._-" for p in parts for c in p):
            raise SystemExit(f"unsupported character in runtime path: {rel!r}")

    table_size = sum(4 + 8 + 8 + 32 + len(e["rel"].encode("ascii")) for e in entries)
    payload_offset = 32 + table_size
    payload_size = total_bytes
    buf = bytearray()
    buf += struct.pack("<8sIIQQ", MAGIC, VERSION, len(entries), payload_size, payload_offset)
    offset = 0
    for e in entries:
        rel_b = e["rel"].encode("ascii")
        buf += struct.pack("<IQQ", len(rel_b), offset, e["bytes"])
        buf += bytes.fromhex(e["sha256"])
        buf += rel_b
        e["offset"] = offset
        offset += e["bytes"]
    assert len(buf) == payload_offset, (len(buf), payload_offset)
    for e in entries:
        data = (PROJECT / e["rel"]).read_bytes()
        if hashlib.sha256(data).hexdigest() != e["sha256"]:
            raise SystemExit(f"snapshot changed while packing: {e['rel']}")
        buf += data
    assert len(buf) == payload_offset + payload_size
    pack_sha = hashlib.sha256(buf).hexdigest()
    pack_path = out_dir / "assets.pak"
    pack_path.write_bytes(buf)

    rc_path = out_dir / "embedded_assets.rc"
    rc_path.write_text(
        "// Generated by scripts/pack_assets.py -- do not edit.\n"
        "// One binary archive; identify in C++ with FindResourceW(hMod, MAKEINTRESOURCEW(101), RT_RCDATA).\n"
        f"{RESOURCE_ID} RCDATA \"assets.pak\"\n",
        encoding="ascii",
    )
    header_path = out_dir / "embedded_pack_id.h"
    header_path.write_text(
        "// Generated by scripts/pack_assets.py -- do not edit.\n"
        "#pragma once\n"
        f"#define FIRELIGHT_PACK_SHA256_HEX L\"{pack_sha}\"\n"
        f"#define FIRELIGHT_PACK_FILE_COUNT {len(entries)}u\n"
        f"#define FIRELIGHT_PACK_PAYLOAD_BYTES {payload_size}ull\n"
        f"#define FIRELIGHT_PACK_RESOURCE_ID {RESOURCE_ID}\n",
        encoding="ascii",
    )

    manifest = {
        "format": "FLPAK1",
        "generated_by": "scripts/pack_assets.py",
        "inventory": "artifacts/runtime-bundle.json",
        "inventory_sha256": hashlib.sha256(inv_raw).hexdigest(),
        "pack_sha256": pack_sha,
        "pack_bytes": len(buf),
        "payload_offset": payload_offset,
        "payload_bytes": payload_size,
        "file_count": len(entries),
        "group_counts": group_counts,
        "cache_key_first32": pack_sha[:32],
        "resource_id": RESOURCE_ID,
        "allowed_snapshot_diffs": sorted(ALLOWED_SNAPSHOT_DIFF),
        "expected_modified": {k: {"bytes": v[0], "sha256": v[1]} for k, v in sorted(EXPECTED_MODIFIED.items())},
        "entries": entries,
        "notes": [
            "Rel paths are relative to the unpacked asset root (projectDir): src/*.hlsl, assets/splitwood/models/**, assets/log_model/**.",
            "All 54 files are verified SHA-256 against the runtime inventory. Only src/firelight_render.hlsl, src/log_burn_char.hlsl, src/contact_fire.hlsl and src/env_render.hlsl differ from the base inventory: pinned by size and SHA-256 in scripts/pack_assets.py. The v0.2 gameplay/shell/timing work leaves this pack unchanged.",
            "MTL map_Bump/height references are not opened by the runtime (only map_Kd, norm, map_Pr, map_ao are loaded); height maps, manifests and tooling sources are therefore not runtime files.",
        ],
    }
    (manifest_dir / "pack-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    lines = [
        f"{e['rel']}  {e['bytes']}  {e['sha256']}  {'snapshot-match' if e['inventory_match'] else 'intentionally-modified'}"
        for e in entries
    ]
    (manifest_dir / "embedded-files.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")

    diff = [e for e in entries if not e["inventory_match"]]
    print(f"packed {len(entries)} files, {payload_size} payload bytes (+{payload_offset} header/table) -> {pack_path} [{len(buf)} bytes]")
    print(f"PACK_SHA256={pack_sha}")
    print(f"CACHE_KEY={pack_sha[:32]}")
    print(f"inventory_match={len(entries) - len(diff)}/{len(entries)}; expected intentional diffs={[e['rel'] for e in diff]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
