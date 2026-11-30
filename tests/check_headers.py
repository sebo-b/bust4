#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""Fail on a tracked source file without the SPDX licence line and the copyright line in its first lines."""
import subprocess
import sys
from pathlib import Path

SOURCE = {".cpp", ".h", ".inc", ".js", ".css", ".py", ".sh", ".yaml", ".yml", ".html"}
top = Path(__file__).resolve().parent.parent
files = subprocess.run(["git", "ls-files"], cwd=top, capture_output=True, text=True, check=True).stdout.splitlines()
bad = []
for f in files:
    p = top / f
    if not p.is_file() or (p.suffix not in SOURCE and p.name != "CMakeLists.txt"):
        continue
    head = "\n".join(p.read_text(encoding="utf-8").splitlines()[:4])
    if "SPDX-License-Identifier: Apache-2.0" not in head or "Copyright The bust4 Authors" not in head:
        bad.append(f)
for f in bad:
    print(f"{f}: no SPDX-License-Identifier / Copyright header", file=sys.stderr)
sys.exit(1 if bad else 0)
