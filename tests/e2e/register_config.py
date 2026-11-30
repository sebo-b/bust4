# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""Register entities refused at config time: `esphome config` on a YAML with one bad entity each.

    python3 tests/e2e/register_config.py <esphome executable>
"""

from pathlib import Path
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parents[2]
BASE = f"""esphome:
  name: register-config
host:
external_components:
  - source:
      type: local
      path: {REPO / "components"}
bust4:
  role: {{role}}
  simulator: {{sim}}
"""

# entity YAML -> the error expected, or None: accepted. The hub is role tool on the swing simulator unless noted.
CASES = {
    "number:\n  - platform: bust4\n    name: x\n    register: 0x81\n": None,
    "number:\n  - platform: bust4\n    name: x\n    register: 0x1B\n    index: 1\n": None,
    "number:\n  - platform: bust4\n    name: x\n    register: 0x0C\n": "04/0C: DANGER (spec 9.1)",
    "select:\n  - platform: bust4\n    name: x\n    register: 0x0B\n": "04/0B: DANGER (spec 9.1)",
    "sensor:\n  - platform: bust4\n    name: x\n    register: 0x11\n": "04/11: a protected register (spec 9.1)",
    "number:\n  - platform: bust4\n    name: x\n    register: 0x13\n": "04/13: a protected register (spec 9.1)",
    "number:\n  - platform: bust4\n    name: x\n    register: 0xDE\n": "04/DE: a SET starts the self-test (spec 5.2)",
    "switch:\n  - platform: bust4\n    name: x\n    register: 0xDE\n": "04/DE: a SET starts the self-test (spec 5.2)",
    "sensor:\n  - platform: bust4\n    name: x\n    register: 0xDE\n": None,
    "switch:\n  - platform: bust4\n    name: x\n    device: 0x0A\n    register: 0x40\n": "0A/40: device 0A is the receiver",
    "sensor:\n  - platform: bust4\n    name: x\n    device: 0x00\n    register: 0x13\n": "00/13: device 04 only",
    "sensor:\n  - platform: bust4\n    name: x\n    device: 0x00\n    register: 0x22\n": "00/22: device 04 only",
    "sensor:\n  - platform: bust4\n    name: x\n    register: 0xF1\n": "04/F1: a menu heading",
    "number:\n  - platform: bust4\n    name: x\n    register: 0x40\n": "04/40: a menu heading",
    "sensor:\n  - platform: bust4\n    name: x\n    register: true\n": "a number, not a boolean",
    "sensor:\n  - platform: bust4\n    name: x\n    device: yes\n    register: 0x81\n": "a number, not a boolean",
    "number:\n  - platform: bust4\n    name: x\n    register: 0x1B\n    index: true\n": "a number, not a boolean",
    "sensor:\n  - platform: bust4\n    name: x\n    register: 0x05\n": "04/05: never read",
    "sensor:\n  - platform: bust4\n    name: x\n    device: 0x00\n    register: 0x10\n": "00/10: device 04 only",
    "number:\n  - platform: bust4\n    name: x\n    register: 0x81\n    unit_of_measurement: s\n": "unit is the descriptor's",
    "switch:\n  - platform: bust4\n    name: x\n    register: 0x80\n    restore_mode: RESTORE_DEFAULT_OFF\n":
        "no restore or initial state",
    ("control_unit", "true", "number:\n  - platform: bust4\n    name: x\n    register: 0x81\n"): "role: tool",
}

esphome = sys.argv[1] if len(sys.argv) > 1 else "esphome"
failed = 0
with tempfile.TemporaryDirectory() as tmp:
    for case, want in CASES.items():
        role, sim, entity = case if isinstance(case, tuple) else ("tool", "swing", case)
        yaml = Path(tmp) / "register-config.yaml"
        yaml.write_text(BASE.format(role=role, sim=sim) + entity, encoding="utf-8")
        r = subprocess.run([esphome, "config", str(yaml)], capture_output=True, text=True)
        out = r.stdout + r.stderr
        good = r.returncode == 0 if want is None else r.returncode != 0 and want in out
        if not good:
            failed += 1
            print(f"FAIL {entity.splitlines()[0]} {entity.splitlines()[-1].strip()}: exit {r.returncode}, expected "
                  f"{want!r}\n{out[-1500:]}")

# The hub itself: ESP32 (its UART) or the host (the simulator) only; uart_num within the chip's hardware UARTs
CHIP = f"""esphome:
  name: register-config
{{chip}}
external_components:
  - source:
      type: local
      path: {REPO / "components"}
bust4:
  pin: GPIO4
  uart_num: {{uart}}
"""
ESP32 = "esp32:\n  board: esp32dev\n  framework:\n    type: esp-idf"
C3 = "esp32:\n  board: esp32-c3-devkitm-1\n  framework:\n    type: esp-idf"
HUB_CASES = {
    (ESP32, 2): None,
    (C3, 1): None,
    (C3, 2): "uart_num: this chip has UART0-1",
    ("esp8266:\n  board: d1_mini", 1): "only available on",
}
with tempfile.TemporaryDirectory() as tmp:
    for (chip, uart), want in HUB_CASES.items():
        yaml = Path(tmp) / "register-config.yaml"
        yaml.write_text(CHIP.format(chip=chip, uart=uart), encoding="utf-8")
        r = subprocess.run([esphome, "config", str(yaml)], capture_output=True, text=True)
        out = r.stdout + r.stderr
        good = r.returncode == 0 if want is None else r.returncode != 0 and want in out
        if not good:
            failed += 1
            print(f"FAIL hub {chip.splitlines()[1].strip()} uart_num {uart}: exit {r.returncode}, expected {want!r}\n{out[-1500:]}")
# Two hubs: on separate UARTs, or refused on the same one
TWO = f"""esphome:
  name: register-config
{ESP32}
external_components:
  - source:
      type: local
      path: {REPO / "components"}
bust4:
  - id: a
    pin: GPIO4
    uart_num: 1
  - id: b
    pin: GPIO5
    uart_num: {{uart}}
"""
TWO_CASES = {2: None, 1: "another bust4 hub uses this UART"}
with tempfile.TemporaryDirectory() as tmp:
    for uart, want in TWO_CASES.items():
        yaml = Path(tmp) / "register-config.yaml"
        yaml.write_text(TWO.format(uart=uart), encoding="utf-8")
        r = subprocess.run([esphome, "config", str(yaml)], capture_output=True, text=True)
        out = r.stdout + r.stderr
        good = r.returncode == 0 if want is None else r.returncode != 0 and want in out
        if not good:
            failed += 1
            print(f"FAIL two hubs uart_num 1 and {uart}: exit {r.returncode}, expected {want!r}\n{out[-1500:]}")
assert not failed, f"{failed} register config cases wrong"
print(f"register config: {len(CASES) + len(HUB_CASES) + len(TWO_CASES)} cases passed")
