#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""Fail if a library module includes a module it may not depend on."""
import re
import sys
from pathlib import Path

# module -> modules it may include; a new module adds its row.
ALLOWED = {
    "link": set(),
    "proto": {"link"},
    "transport": {"link", "proto"},
    "roles": {"link", "proto", "transport"},
    "console": {"link", "proto", "transport", "roles"},
    "sim": {"link", "proto"},  # test support in sim/, never part of lib/
}

top = Path(__file__).resolve().parent.parent
lib = top / "lib"
bad = []
# (directory, module of its files or None when the first path part names it)
for root, fixed in ((lib / "include" / "bust4", None), (lib / "src", None), (top / "sim", "sim")):
    for f in sorted(p for p in root.rglob("*") if p.is_file()):
        m = fixed or f.relative_to(root).parts[0]
        if m not in ALLOWED or (m == "sim" and not fixed):
            bad.append(f"{f}: unknown module {m!r}")
            continue
        for n, line in enumerate(f.read_text(encoding="utf-8").splitlines(), 1):
            if re.match(r'\s*#\s*include\s*[<"][^>"]*\.\.', line):
                bad.append(f"{f}:{n}: relative include out of the directory: {line.strip()}")
            inc = re.match(r'\s*#\s*include\s*[<"]bust4/(\w+)/', line)
            if inc and inc[1] != m and inc[1] not in ALLOWED[m]:
                bad.append(f"{f}:{n}: {m} may not include bust4/{inc[1]}/")
for b in bad:
    print(b, file=sys.stderr)
sys.exit(1 if bad else 0)
