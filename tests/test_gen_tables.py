#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""Generator rules: grouped rows split only when the names match the codes, otherwise an error."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
from gen_tables import SpecError, names  # noqa: E402

assert names("Loop 1, 2", 2, False) == ["Loop 1", "Loop 2"]
assert names("Limit switch, NO, NC", 2, False) == ["Limit switch, NO", "Limit switch, NC"]
assert names("Edge sensor A, B, C, with halt", 3, True)[1] == "Edge sensor B, with halt"
assert names("Open phototest failure", 4, True) == ["Open phototest failure"] * 4
for cell, n, rng in [("Loop 1, 2, 3", 2, False), ("Input 1–4", 3, True), ("Opened by photocell", 2, False),
                     ("Master/slave states, UNKNOWN detail", 9, True), ("Loop 1, B", 2, False)]:
    try:
        names(cell, n, rng)
    except SpecError:
        continue
    sys.exit(f"no error for {cell!r} over {n} codes")
print("test_gen_tables: ok")
