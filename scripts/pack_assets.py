#!/usr/bin/env python3
"""Pack Firelight's runtime shaders/models/textures into one embedded RCDATA archive.

The runtime inventory is artifacts/runtime-bundle.json (the public repo's
repo-relative copy of the stage6-final snapshot: 54 data files: 6 HLSL sources,
17 splitwood files, 31 log_model files).  Every file is hashed and checked
against that inventory.  Exactly the four shaders intentionally changed by
Stage VIII / Stage IX (firelight_render.hlsl, log_burn_char.hlsl,
contact_fire.hlsl, env_render.hlsl) may differ from the stage6-final inventory,
and their new size + SHA-256 are pinned in EXPECTED_MODIFIED below.
Any other drift is a hard error so stale/missing runtime assets can never
silently ship.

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
# stage6-final inventory payload is 94,587,028 bytes.  The stage7-gameplay/visual
# shader edits grow firelight_render.hlsl (+11,643 B), log_burn_char.hlsl
# (+1,283 B) and contact_fire.hlsl (+2,708 B) -> the stage7-final snapshot
# payload is 94,602,662 bytes.
EXPECTED_INVENTORY_PAYLOAD_BYTES = 94_597_933
# [stage9-final] Three independent Stage IX branches were three-way merged on
# top of this inventory. Their intentional runtime-shader changes grow the pack:
#   env_render.hlsl      42,596 -> 49,100 B  (+6,504; stage9-facade masonry + rack lighting)
#   firelight_render.hlsl 62,394 -> 69,368 B (+6,974; stage9-facade rack + stage9-char contact heat)
#   log_burn_char.hlsl   29,716 -> 32,744 B  (+3,028; stage9-char contact-rooted char front)
# This is an explicit, independently pinned change, NOT the temporary
# "experiment shader" exemption used while the facade branch was iterating.
EXPECTED_SNAPSHOT_PAYLOAD_BYTES = 94614439
EXPECTED_GROUPS = {"shaders": 6, "splitwood_assets": 17, "root_log_assets": 31}
# [stage9-final] The four runtime HLSL files that intentionally differ from the
# stage6-final inventory are pinned by exact size and SHA-256.  contact_fire.hlsl
# is inherited from stage8 unchanged; env_render.hlsl is new here.
# Every other runtime file must be byte-identical to artifacts/runtime-bundle.json.
EXPECTED_MODIFIED = {
    "src/firelight_render.hlsl": (69368, "2aa91d5566d524adc0765c86553e8c992cd5e3a1ab2c988b11841e2b776f369b"),
    "src/log_burn_char.hlsl": (32744, "4e027db42f3294d7b3f0d0e72474e5f5206e48b07645fd530a0862400cd3ef83"),
    "src/contact_fire.hlsl": (18560, "11ea604b9012e1697a23cfa0b0c91ed3d84700ff8af9fec2b1e2e19cbb3daa85"),
    "src/env_render.hlsl": (49100, "6668ef0d285cd3666979ae5612aadb5ead522bc44ef03684e417708b4250288e"),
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
            problems.append(f"unexpected drift vs stage6-final inventory: {rel} ({len(data)} B {digest[:16]} != {f['bytes']} B {f['sha256'][:16]})")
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
        "generated_by": "experiments/stage9-final/scripts/pack_assets.py",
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
            "All 54 files are verified SHA-256 against the runtime inventory. Only src/firelight_render.hlsl, src/log_burn_char.hlsl, src/contact_fire.hlsl and src/env_render.hlsl differ from stage6-final: pinned by size and SHA-256 in scripts/pack_assets.py (stage9-final pins the merged Stage IX shaders).",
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
