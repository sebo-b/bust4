# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""The button's command: as ESPHome's YAML loader reads it, by name or as two hex digits; never a YAML number or boolean.

    python3 tests/e2e/command_codes.py   (run with the Python of an ESPHome venv)
"""

import importlib.util
import io
from pathlib import Path

from esphome import yaml_util
import esphome.config_validation as cv

REPO = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("bust4_component", REPO / "components" / "bust4" / "__init__.py")
component = importlib.util.module_from_spec(spec)
spec.loader.exec_module(component)

# YAML text after "command: " -> run command (spec 3.2), or None: refused.
CASES = {
    "true": None,  # a boolean, not 01
    "15": None,  # a YAML number: decimal 15 or hex 15?
    "0x0B": None,  # a YAML number too, the same as 11
    '"15"': 0x15,
    "0B": 0x0B,
    '"0x0B"': 0x0B,
    "1A": 0x1A,
    "1B": None,  # not an ordinary run command
    "C1": None,  # hold-to-run
    "0x1": None,
    "partial_open_1": 0x05,
    "stop": 0x02,
}

failed = 0
for text, want in CASES.items():
    value = yaml_util.parse_yaml("case", io.StringIO(f"command: {text}\n"))["command"]
    try:
        got = component.ordinary_command(value)
    except cv.Invalid:
        got = None
    if got != want:
        failed += 1
        print(f"FAIL command: {text} -> {got!r}, expected {want!r}")
assert not failed, f"{failed} command codes wrong"
print(f"command codes: {len(CASES)} cases passed")
