"""Write reports/throw/throw.patch: unified diff of earlier snapshot
source/test/tool changes versus experiments/final (no git required).

Run: py -3.12 experiments/throw/tools/make_stage6_patch.py
"""
from __future__ import annotations

import difflib
from pathlib import Path

WS = Path(__file__).resolve().parents[3]
OLD = WS / "experiments" / "final"
NEW = WS / "experiments" / "throw"
OUT = WS / "reports" / "throw" / "throw.patch"
DIRS = ("src", "tests", "tools")


def main() -> None:
    chunks = ["# earlier throw-fall: unified diff of experiments/throw/{src,tests,tools} versus experiments/final.\n"
              "# (vendor, assets, lib, bin, obj are unchanged inputs or build outputs.)\n"]
    for d in DIRS:
        old_dir, new_dir = OLD / d, NEW / d
        names = sorted({p.name for p in old_dir.glob("*") if p.is_file()} | {p.name for p in new_dir.glob("*") if p.is_file()})
        for name in names:
            a, b = old_dir / name, new_dir / name
            try:
                at = a.read_text(encoding="utf-8").splitlines(keepends=True) if a.exists() else []
                bt = b.read_text(encoding="utf-8").splitlines(keepends=True) if b.exists() else []
            except UnicodeDecodeError:
                continue
            if at == bt:
                continue
            rel_a = f"a/experiments/final/{d}/{name}"
            rel_b = f"b/experiments/throw/{d}/{name}"
            diff = list(difflib.unified_diff(at, bt, fromfile=rel_a if a.exists() else "/dev/null",
                                             tofile=rel_b if b.exists() else "/dev/null", n=3))
            chunks.append(f"diff --git {rel_a} {rel_b}\n" + "".join(diff) + ("" if diff and diff[-1].endswith("\n") else "\n"))
    OUT.write_text("\n".join(chunks), encoding="utf-8", newline="\n")
    print("wrote", OUT, OUT.stat().st_size, "bytes")


if __name__ == "__main__":
    main()
