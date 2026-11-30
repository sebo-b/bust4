# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""gate_console configurations accepted or refused: `esphome config` on one YAML per case.

    python3 tests/e2e/console_config.py <esphome executable>
"""

from pathlib import Path
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parents[2]
BASE = f"""esphome:
  name: console-config
esp32:
  board: esp32dev
  framework:
    type: esp-idf
external_components:
  - source:
      type: local
      path: {REPO / "components"}
bust4:
  tx_pin: GPIO21
  rx_pin: GPIO18
"""
STA = "wifi:\n  ssid: placeholder\n  password: placeholder-password\n"
AP = STA + "  ap:\n    password: placeholder-ap\n"
WEB = "web_server:\n"
WEB_AUTH = "web_server:\n  auth:\n    username: u\n    password: p\n    type: digest\n"
AUTH = "  auth:\n    username: u\n    password: p\n"

esphome = sys.argv[1] if len(sys.argv) > 1 else "esphome"
version = subprocess.run([esphome, "version"], capture_output=True, text=True).stdout.split()[-1]

PLAIN = STA + "gate_console:\n  manage_network: false\n"
NO_REBOOT = "  reboot_timeout: 0s\n"

# YAML after BASE -> (expected exit, texts the output must contain: a tuple of alternatives, "!text" for one it must
# not)
CASES = {
    # guest: web_server's login, one source of truth
    STA + WEB_AUTH + "gate_console:\n": (0, ["console-link.js"]),
    STA + WEB_AUTH + "gate_console:\n" + AUTH: (1, ["one login for both"]),
    STA + WEB + "gate_console:\n" + AUTH: (1, ["one login for both"]),
    STA + WEB + "gate_console:\n": (0, ["web_server has no auth: anyone on the network can use the console"]),
    STA + WEB_AUTH + "  js_include: own.js\ngate_console:\n": (0, ["own.js", "!console-link.js"]),
    STA + WEB_AUTH + "  local: true\ngate_console:\n": (0, ["serves its page locally", "!console-link.js"]),
    AP + WEB_AUTH + "gate_console:\n  manage_network: true\n" + AUTH: (1, ["one login for both"]),
    AP + NO_REBOOT + WEB_AUTH + "gate_console:\n  manage_network: true\n": (0, ["!served on the access point only"]),
    # web_server's login is the LAN login of a console that owns the network: the console's limits apply to it
    AP + NO_REBOOT + WEB_AUTH.replace("password: p", "password: " + "p" * 254) + "gate_console:\n  manage_network: true\n": (
        1, ["is the console's LAN login here", "together at most 254 bytes"]),
    # web_server without a login would be open on the LAN next to the console: refused
    AP + NO_REBOOT + WEB + "gate_console:\n  manage_network: true\n": (1, ["needs web_server: auth:"]),
    # wifi's CONFIG lines carry the AP password: limited to INFO unless the YAML says otherwise (then a warning)
    AP + NO_REBOOT + "logger:\n  logs:\n    wifi: DEBUG\ngate_console:\n": (0, ["logs the access point's password"]),
    # plain
    PLAIN + AUTH + "    type: digest\n": (0, ["!defaults to type: basic"]),
    PLAIN + AUTH: (0, ["defaults to type: basic"]),
    PLAIN: (0, ["gate_console has no auth: anyone on the network"]),
    PLAIN + AUTH.replace("password: p", "password: " + "p" * 254): (1, ["together at most 254 bytes"]),
    # 127 two-byte characters fit as characters, not as bytes
    PLAIN + AUTH.replace("password: p", "password: " + "\u00e9" * 127): (1, ["together at most 254 bytes"]),
    PLAIN + AUTH.replace("password: p", 'password: "p\\0q"'): (1, ["cannot contain a NUL character"]),
    # standalone
    AP + NO_REBOOT + "gate_console:\n": (0, ["manage_network: true", "!restarts when it has no network",
                                            "!neither captive_portal"]),
    AP + "gate_console:\n": (0, ["reboot_timeout is 15min", "set reboot_timeout: 0s"]),
    STA + "gate_console:\n": (1, ["needs wifi: ap:; for the console without its own network"]),
    STA + "  ap:\ngate_console:\n": (1, ["needs a password on the access point"]),
    STA + "  ap:\n    password: ''\ngate_console:\n": (1, ["needs a password on the access point"]),
    AP + "    ap_mode: WISP\ngate_console:\n": (1, [("not ap_mode: WISP", "[ap_mode] is an invalid option")]),
    AP.replace("ap:", "post_connect_roaming: false\n  ap:") + "    ap_mode: ALWAYS_ON\ngate_console:\n": (
        1,
        [("not ap_mode: ALWAYS_ON", "[ap_mode] is an invalid option")],
    ),
    BASE.replace("type: esp-idf", "type: esp-idf\n    sdkconfig_options:\n      CONFIG_LWIP_IP_FORWARD: y")
    + AP
    + "gate_console:\n": (1, ["refuses CONFIG_LWIP_IP_FORWARD"]),
    BASE.replace("type: esp-idf", "type: esp-idf\n    sdkconfig_options:\n      CONFIG_LWIP_IPV6_FORWARD: y")
    + AP
    + "gate_console:\n": (1, ["refuses CONFIG_LWIP_IPV6_FORWARD"]),
    # safe mode would run captive_portal without the console: off (generate check), refused when the YAML asks for it
    AP + NO_REBOOT + "safe_mode:\ngate_console:\n": (1, ["refuses safe_mode"]),
    AP + NO_REBOOT + "safe_mode:\n  disabled: true\ngate_console:\n": (0, []),
    PLAIN + "safe_mode:\n": (0, []),
    # OTA rollback needs safe_mode to mark an update valid: refused when asked for, otherwise off (generate check)
    BASE.replace("type: esp-idf", "type: esp-idf\n    advanced:\n      enable_ota_rollback: true")
    + AP + NO_REBOOT + "gate_console:\n": (1, ["refuses esp32: framework: advanced: enable_ota_rollback: true"]),
    BASE.replace("type: esp-idf", "type: esp-idf\n    advanced:\n      enable_ota_rollback: false")
    + AP + NO_REBOOT + "gate_console:\n": (0, []),
    # provisioning would close the first-boot access point after its window
    AP + NO_REBOOT + "provisioning:\n  timeout: 5min\ngate_console:\n": (1, ["refuses provisioning"]),
    # the console's handler order: no setup_priority overrides
    AP + NO_REBOOT + "gate_console:\n  setup_priority: 100\n": (1, ["refuses gate_console: setup_priority"]),
    AP + NO_REBOOT + "captive_portal:\n  setup_priority: 100\ngate_console:\n": (1, ["refuses captive_portal: setup_priority"]),
    AP + NO_REBOOT + "web_server_base:\n  setup_priority: 100\ngate_console:\n": (
        1, [("refuses web_server_base: setup_priority", "[setup_priority] is an invalid option")]),
    # the bench endpoints are gone: the Device tab replaced them
    AP + NO_REBOOT + "gate_console:\n  bench_endpoints: true\n": (1, ["[bench_endpoints] is an invalid option"]),
    # the button and the status LED: a pin or an output, manage_network only
    AP + NO_REBOOT + "gate_console:\n  button:\n    number: GPIO0\n    inverted: true\n  status_led: GPIO2\n": (0, []),
    AP + NO_REBOOT + "gate_console:\n  status_led:\n    number: GPIO2\n    inverted: true\n": (0, []),
    AP + NO_REBOOT
    + "output:\n  - platform: gpio\n    pin: GPIO4\n    id: led\n"
    + "gate_console:\n  status_led: led\n": (0, []),
    PLAIN + "  button:\n    number: GPIO0\n": (1, ["button: needs manage_network: true"]),
    PLAIN + "  status_led: GPIO2\n": (1, ["status_led: needs manage_network: true"]),
    # options
    PLAIN + "  raw_send: on\n": (0, ["raw_send: on lets the console send any valid frame"]),
    PLAIN + "  languages: [en, pl]\n": (0, []),
    PLAIN + "  languages: [en, de]\n": (2, ["Unknown value 'de'"]),
    PLAIN + "  languages: [en]\n": (0, []),
    PLAIN + "  languages: [en, en]\n": (1, ["each language once"]),
    PLAIN + "  languages: [de]\n": (1, ["Unknown value 'de'"]),
    PLAIN.replace("false", "maybe"): (1, ["Unknown value 'maybe', valid options are 'auto', 'true', 'false'"]),
    # the hub
    PLAIN.replace("gate_console:", "gate_console:\n  bust4_id: nope"): (1, ["Couldn't find ID 'nope'"]),
    BASE.replace("bust4:\n  tx_pin: GPIO21\n  rx_pin: GPIO18\n", "") + PLAIN: (1, [("bust4", "Component gate_console requires component bust4")]),
}

failed = 0
with tempfile.TemporaryDirectory() as tmp:
    (Path(tmp) / "own.js").write_text("", encoding="utf-8")
    for case, (code, texts) in CASES.items():
        yaml = Path(tmp) / "console-config.yaml"
        yaml.write_text(case if case.startswith("esphome:") else BASE + case, encoding="utf-8")
        r = subprocess.run([esphome, "config", str(yaml)], capture_output=True, text=True)
        out = r.stdout + r.stderr
        good = (r.returncode == 0) == (code == 0) and all(
            t[1:] not in out if isinstance(t, str) and t.startswith("!")
            else any(a in out for a in (t if isinstance(t, tuple) else (t,)))
            for t in texts
        )
        if not good:
            failed += 1
            last = case.strip().splitlines()[-1]
            print(f"FAIL {last!r}: exit {r.returncode}, expected {code} {texts}\n{out[-1500:]}")
assert not failed, f"{failed} console config cases wrong"
print(f"console config ({version}): {len(CASES)} cases passed")
