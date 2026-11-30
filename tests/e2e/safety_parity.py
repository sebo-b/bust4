# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""The config side's safety classes (components/bust4 reg_flags) equal the library's (proto::reg_flags) for every
register of devices 00, 04, 0A and 11.

    python3 tests/e2e/safety_parity.py <test_proto executable>   (run with the Python of ESPHome's venv)
"""

from pathlib import Path
import subprocess
import sys

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "components"))
import bust4  # noqa: E402

cpp = {}
out = subprocess.run([sys.argv[1], "--reg-flags"], check=True, capture_output=True, text=True).stdout
for line in out.splitlines():
    d, r, *names = line.split()
    cpp[(int(d, 16), int(r, 16))] = set(names)
assert cpp, "no rows from the library"
wrong = [(d, r) for d in (0x00, 0x04, 0x0A, 0x11) for r in range(256) if bust4.reg_flags(d, r) != cpp.get((d, r), set())]
assert not wrong, f"safety classes differ: {[(f'{d:02X}/{r:02X}', bust4.reg_flags(d, r), cpp.get((d, r))) for d, r in wrong]}"
print(f"safety parity: {len(cpp)} flagged registers, 1024 checked")

# Fails closed: a row the parser cannot read, or a class it does not know, refuses every register entity.
read_text = Path.read_text
for good, bad in (("{0x04, 0x0C, NEVER_READ}", "{4, 0x0C, NEVER_READ}"), ("{0x04, 0x0C, NEVER_READ}", "{0x04, 0x0C, NEVR_READ}")):
    Path.read_text = lambda self, *a, **k: read_text(self, *a, **k).replace(good, bad) if self.name == "safety.cpp" else read_text(self, *a, **k)
    bust4.flag_table.cache_clear()
    try:
        bust4.reg_flags(4, 0x81)
    except bust4.cv.Invalid as e:
        assert "does not parse" in str(e), e
    else:
        raise AssertionError(f"{bad}: accepted")
Path.read_text = read_text
print("safety parity: a row that does not parse is refused")
