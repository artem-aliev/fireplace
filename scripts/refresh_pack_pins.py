#!/usr/bin/env python3
"""Re-pin the four modified runtime HLSL files in pack_assets.py.

The asset packer verifies every runtime file against the inventory
(artifacts/runtime-bundle.json; v0.2 hashes after comment-only cleanup) and
pins size/SHA-256 of the four feature-modified shaders: firelight_render.hlsl,
log_burn_char.hlsl, contact_fire.hlsl and env_render.hlsl.  After a deliberate
shader edit this helper rewrites EXPECTED_MODIFIED and the derived
EXPECTED_SNAPSHOT_PAYLOAD_BYTES (the other 50 runtime files' payload plus the
four new sizes).  Update the inventory entries and EXPECTED_INVENTORY_* too if
you intend a new inventory baseline.
It is for deliberate re-pins only; the packer itself stays strict.
Idempotent; prints the new pins.
"""
import hashlib
import re
import sys
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[1]
PACK = PROJECT / "scripts" / "pack_assets.py"
# bytes of the other 50 runtime files (unchanged by shader-only edits):
# v0.2 inventory total 94,635,140 B minus the current sizes of the four
# modifiable shaders.
OTHER_PAYLOAD = 94444615
NAMES = ["src/firelight_render.hlsl", "src/log_burn_char.hlsl", "src/contact_fire.hlsl", "src/env_render.hlsl"]
PAT = re.compile(r'"(src/[a-z_]+\.hlsl)": \(([\d_]+), "([0-9a-f]{64})"\)')


def main() -> int:
    text = PACK.read_text(encoding="utf-8")
    old = {m[0]: (int(m[1].replace("_", "")), m[2]) for m in PAT.findall(text)}
    if len(old) != len(NAMES):
        print("unexpected EXPECTED_MODIFIED block", list(old), file=sys.stderr)
        return 1
    new = {}
    for rel in NAMES:
        data = (PROJECT / rel).read_bytes()
        new[rel] = (len(data), hashlib.sha256(data).hexdigest())
    payload = OTHER_PAYLOAD + sum(v[0] for v in new.values())
    block = ["EXPECTED_MODIFIED = {"]
    for rel in NAMES:
        b, h = new[rel]
        block.append(f'    "{rel}": ({b}, "{h}"),')
    block.append("}")
    text = re.sub(r"EXPECTED_MODIFIED = \{.*?\n\}", "\n".join(block), text, count=1, flags=re.S)
    text = re.sub(r"EXPECTED_SNAPSHOT_PAYLOAD_BYTES = [\d_]+",
                  f"EXPECTED_SNAPSHOT_PAYLOAD_BYTES = {payload}", text, count=1)
    PACK.write_text(text, encoding="utf-8")
    print("pinned:", new, "payload", payload)
    return 0


if __name__ == "__main__":
    sys.exit(main())
