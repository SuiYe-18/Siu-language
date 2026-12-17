#!/usr/bin/env python3
"""Audit the native ELF backend against the Linux standard-library registry.

The VM ships one function registry (``siu -stdlib --json``). The native backend
has its own dispatch in ``src/nativegen.c``. A function can therefore exist in
the registry and still fail with SIU-E0405 when compiled with ``--pc=elf``.

This script compares the two statically and prints a per-module table. It is
deliberately conservative: it only reports functions that are *not even named*
in the backend, so it never claims coverage from a coincidental string. Run it
after changing either the registry or the dispatcher:

    ./scripts/native-stdlib-audit.py
    ./scripts/native-stdlib-audit.py --write docs/native-coverage.md
"""

import argparse
import json
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
NATIVE = ROOT / "src" / "nativegen.c"


def registry():
    out = subprocess.check_output(
        [str(ROOT / "bin" / "siu"), "-stdlib", "--json"], cwd=ROOT
    )
    return json.loads(out)


def dispatch_names(src: str):
    """Return {module: {names}} for the module dispatcher and the globals."""
    start = src.index("static void c_mod_call")
    end = src.index("static void c_stmt", start)
    block = src[start:end]
    mods = {}
    for m in re.finditer(r'!strcmp\(mmod,"(\w+)"\)', block):
        name = m.group(1)
        pos = m.end()
        nxt = re.search(r'(?:else )?if\(!strcmp\(mmod,"', block[pos:])
        seg = block[pos : pos + (nxt.start() if nxt else len(block) - pos)]
        mods[name] = set(re.findall(r'!strcmp\(fn,"(\w+)"\)', seg))

    # Globals are dispatched in the N_CALL arm of c_expr, before c_mod_call.
    call_start = src.index("case N_CALL")
    call_end = src.index("static void c_mod_call", call_start)
    globals_seg = src[call_start:call_end]
    mods["global"] = set(re.findall(r'strcmp\(e->a->name,"(\w+)"\)', globals_seg))
    return mods


def audit():
    reg = registry()
    src = NATIVE.read_text(encoding="utf-8")
    names = dispatch_names(src)
    by_mod = defaultdict(set)
    for fn in reg["functions"]:
        by_mod[fn["module"]].add(fn["name"])

    rows = []
    missing_total = 0
    for mod in sorted(by_mod):
        listed = by_mod[mod]
        covered = names.get(mod, set())
        missing = sorted(listed - covered)
        missing_total += len(missing)
        rows.append((mod, len(listed), listed & covered, missing))
    return reg, rows, missing_total


def render(reg, rows, missing_total):
    lines = [
        "# Native ELF standard-library coverage",
        "",
        f"Registry: Siu {reg['version']}, {reg['count']} functions, "
        f"{len(reg['constants'])} constants.",
        "",
        "A function is **named** when the native dispatcher has a branch for it. "
        "Named is not the same as verified: examples and acceptance tests are the "
        "behavioural gate. Anything not named fails with `SIU-E0405` under "
        "`--pc=elf`.",
        "",
        "| Module | Listed | Named | Missing |",
        "| --- | ---: | ---: | --- |",
    ]
    for mod, listed, covered, missing in rows:
        miss = ", ".join(f"`{m}`" for m in missing) if missing else "—"
        lines.append(f"| `{mod}` | {listed} | {len(covered)} | {miss} |")
    lines += [
        "",
        f"Total missing: **{missing_total}**.",
        "",
        "Regenerate with `./scripts/native-stdlib-audit.py --write docs/native-coverage.md`.",
        "",
    ]
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", metavar="PATH", help="write Markdown to PATH")
    ap.add_argument(
        "--strict",
        action="store_true",
        help="exit 1 when any listed function is not named by the backend",
    )
    args = ap.parse_args()

    reg, rows, missing_total = audit()
    text = render(reg, rows, missing_total)
    print(text)
    if args.write:
        Path(args.write).write_text(text, encoding="utf-8")
    if args.strict and missing_total:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
