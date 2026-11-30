# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""The console examples through code generation (`esphome compile --only-generate`): the defines and setup calls each
build gets. No toolchain needed.

    python3 tests/e2e/console_generate.py <esphome executable>
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parents[2]
SECRETS = (
    "wifi_ssid: ci\nwifi_password: ci-placeholder\nweb_username: ci\nweb_password: ci-placeholder\n"
    "console_username: ci\nconsole_password: ci-placeholder\n"
)
MANAGE = [
    "USE_GATE_CONSOLE_MANAGE_NETWORK",
    "USE_WEBSERVER_OTA_DISABLED",
    "USE_CAPTIVE_PORTAL",
    "GATE_CONSOLE_IN_FLIGHT 4",
    "!USE_OTA_ROLLBACK",
]

# Every console build: on the hub's bus, the page in flash, English (the generic firmware adds Polish), raw send only
# where the YAML says so
COMMON = (["USE_GATE_CONSOLE_LANG_EN"],
          ["set_bus_user(", "gate_console_page[] PROGMEM = {", "set_page(gate_console_page, ", "add_language(\"en\")"])
NO_RAW = ["!USE_GATE_CONSOLE_RAW_SEND"]

# example -> (texts defines.h must contain, texts main.cpp must contain); "!text" for one it must not. A console that
# owns the network has no safe mode: it would run captive_portal without the console
EXAMPLES = {
    "console-guest": (
        ["USE_WEBSERVER\n", "USE_WEBSERVER_JS_INCLUDE", "USE_WEBSERVER_AUTH_DIGEST", "GATE_CONSOLE_IN_FLIGHT 3",
         "!USE_GATE_CONSOLE_MANAGE_NETWORK", "!USE_GATE_CONSOLE_LANG_PL"] + NO_RAW,
        ["gate_console::GateConsole"],
    ),
    "console-plain": (
        ["USE_WEBSERVER_AUTH_DIGEST", "GATE_CONSOLE_IN_FLIGHT 4", "!USE_WEBSERVER\n",
         "!USE_GATE_CONSOLE_MANAGE_NETWORK", "USE_GATE_CONSOLE_RAW_SEND", "!USE_GATE_CONSOLE_LANG_PL"],
        ["set_auth_username", "set_auth_password"],
    ),
    "console-plain-noauth": (
        ["!USE_WEBSERVER_AUTH", "!USE_GATE_CONSOLE_MANAGE_NETWORK", "!USE_GATE_CONSOLE_LANG_PL"] + NO_RAW,
        ["gate_console::GateConsole", "!set_auth_username", "set_control_unit(true)"],
    ),
    "console-standalone": (
        MANAGE + ["!USE_WEBSERVER\n", "USE_LOGGER_RUNTIME_TAG_LEVELS", "!USE_GATE_CONSOLE_LANG_PL"] + NO_RAW,
        ["!set_lan_login", "set_fallback_timeout(90000)", 'set_log_level("wifi", ESPHOME_LOG_LEVEL_INFO)', "!should_enter_safe_mode"],
    ),
    # next to web_server: its login is the console's LAN login
    "console-standalone-webserver": (
        MANAGE[:3] + ["!USE_OTA_ROLLBACK", "GATE_CONSOLE_IN_FLIGHT 3", "USE_WEBSERVER\n", "USE_WEBSERVER_AUTH_DIGEST", "!USE_GATE_CONSOLE_LANG_PL"] + NO_RAW,
        ["set_lan_login(", "set_fallback_timeout(90000)", "!should_enter_safe_mode"],
    ),
    # the generic firmware: no login compiled in, both languages, a button and a status LED pin
    "gate-console-bidiwifi": (
        MANAGE + ["USE_GATE_CONSOLE_LANG_PL"] + NO_RAW,
        ["set_button(", "set_status_pin(", "set_fallback_timeout(90000)", 'add_language("pl")', "!set_lan_login", "!should_enter_safe_mode"],
    ),
    "gate-console-devkit": (
        MANAGE + ["USE_GATE_CONSOLE_LANG_PL"] + NO_RAW,
        ["set_button(", "set_status_pin(", "set_fallback_timeout(90000)", 'add_language("pl")', "!set_lan_login", "!should_enter_safe_mode"],
    ),
}
for defines, main in EXAMPLES.values():
    defines += COMMON[0]
    main += COMMON[1]

esphome = sys.argv[1] if len(sys.argv) > 1 else "esphome"
version = subprocess.run([esphome, "version"], capture_output=True, text=True).stdout.split()[-1]
failed = 0
with tempfile.TemporaryDirectory() as tmp:
    (Path(tmp) / "components").symlink_to(REPO / "components")
    examples = Path(tmp) / "examples"
    examples.mkdir()
    (examples / "secrets.yaml").write_text(SECRETS, encoding="utf-8")
    env = dict(os.environ, ESPHOME_DATA_DIR=str(Path(tmp) / "data"))
    for name, (defines, main) in EXAMPLES.items():
        yaml = examples / f"{name}.yaml"
        shutil.copy(REPO / "examples" / yaml.name, yaml)
        r = subprocess.run([esphome, "compile", "--only-generate", str(yaml)], capture_output=True, text=True, env=env)
        out = r.stdout + r.stderr
        if r.returncode != 0:
            failed += 1
            print(f"FAIL {name}: exit {r.returncode}\n{out[-1500:]}")
            continue
        src = next((Path(tmp) / "data" / "build").glob("*/src/esphome/core/defines.h")).parents[2]
        files = {"defines.h": src / "esphome/core/defines.h", "main.cpp": src / "main.cpp"}
        for texts, path in zip((defines, main), files.values()):
            text = path.read_text()
            for t in texts:
                if (t[1:] in text) if t.startswith("!") else (t not in text):
                    failed += 1
                    print(f"FAIL {name}: {t!r} in {path.name}")
        # no rollback in the bootloader either: nothing would mark an update valid
        if "!USE_OTA_ROLLBACK" in defines:
            sdkconfig = (src.parent / f"sdkconfig.{src.parent.name}").read_text()
            # the option's name before ESP-IDF 6.2 and from it on
            if m := re.search(r"^CONFIG_BOOTLOADER_APP_ROLLBACK(_ENABLE)?=y$", sdkconfig, re.M):
                failed += 1
                print(f"FAIL {name}: {m[0]} in sdkconfig")
        shutil.rmtree(Path(tmp) / "data" / "build")
assert not failed, f"{failed} console generate checks wrong"
print(f"console generate ({version}): {len(EXAMPLES)} examples passed")
