# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""Gate Console: the technician's web UI and REST API under /console/, on a bust4 hub's bus.

Who owns the network and the login (manage_network) decides how its handler is registered:
- guest (web_server in the YAML): through web_server_base's add_handler(), so web_server's auth: applies;
- plain (no web_server, manage_network false): the same, with gate_console's auth: set on web_server_base;
- standalone (manage_network true): its own check, no login on the access point, the LAN login otherwise; the Device
  tab owns the Wi-Fi network, the access point's password and fallback, the LAN login (web_server's when the YAML has
  web_server) and the language. Needs an access point with a password.
"""

import gzip
import importlib.util
import logging
from pathlib import Path

from esphome import pins
import esphome.codegen as cg
from esphome.components import output, web_server_base
from esphome.components.bust4 import CONF_BUST4_ID, Bust4, esphome_2026_11
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
import esphome.config_validation as cv
from esphome.const import (
    CONF_AP,
    CONF_AUTH,
    CONF_FRAMEWORK,
    CONF_ID,
    CONF_JS_INCLUDE,
    CONF_PASSWORD,
    CONF_REBOOT_TIMEOUT,
    CONF_TYPE,
    CONF_USERNAME,
    CONF_WEB_SERVER,
    CONF_WIFI,
)
from esphome.core import CORE, ID
import esphome.final_validate as fv

_LOGGER = logging.getLogger(__name__)

CODEOWNERS = []
DEPENDENCIES = ["network", "bust4"]

CONF_MANAGE_NETWORK = "manage_network"
CONF_RAW_SEND = "raw_send"
CONF_LANGUAGES = "languages"
CONF_AP_TIMEOUT = "ap_timeout"
CONF_BUTTON = "button"
CONF_STATUS_LED = "status_led"


def AUTO_LOAD(config=None):
    load = ["web_server_base", "socket"]
    # The console's own network: captive_portal gives the access point its DNS (a joining phone opens the console)
    # and the network scan while the AP runs alone. No config = a probe for the largest set.
    manage = (config or {}).get(CONF_MANAGE_NETWORK, True)
    if manage is True or (manage == "auto" and CONF_WEB_SERVER not in (CORE.raw_config or {})):
        load.append("captive_portal")
    return load


# Requests the console keeps in flight at once (each holds an HTTP socket); with web_server one less, which leaves
# room for its event stream and a Stop.
IN_FLIGHT_STANDALONE = 4
IN_FLIGHT_GUEST = 3

# Without a login a web page opened anywhere on the network could reach the console under a name of its own (DNS
# rebinding): the console then answers only requests addressed to an IP address or <name>.local.
NO_LOGIN_HOST = (
    "Without a login the console answers only requests addressed to its IP address or <name>.local, so open it by "
    "one of those (not through a reverse proxy or another DNS name)."
)

LANGUAGES = ["en", "pl"]
LINK_JS = Path(__file__).resolve().parent / "console-link.js"
# The page's sources: components/gate_console/ -> ../../web, built by ../../tools/embed_web.py
REPO = Path(__file__).resolve().parent.parent.parent

gate_console_ns = cg.esphome_ns.namespace("gate_console")
GateConsole = gate_console_ns.class_("GateConsole", cg.Component)


def _guest():
    return CONF_WEB_SERVER in (CORE.raw_config or {})


def _http_clients(config):
    count = IN_FLIGHT_GUEST if _guest() else IN_FLIGHT_STANDALONE
    # The shared HTTP server grows by what its users register
    web_server_base.add_httpd_clients(count, "gate_console")
    return config


def _languages(value):
    if len(set(value)) != len(value):
        raise cv.Invalid("each language once")
    for lang in value:
        if not (REPO / "web" / "i18n" / f"{lang}.js").exists():
            raise cv.Invalid(f"{lang}: this version has no UI table for it yet")
    return value


def _manage_network(value):
    if isinstance(value, str) and value.lower() == "auto":
        return "auto"
    try:
        return cv.boolean(value)
    except cv.Invalid:
        raise cv.Invalid(f"Unknown value '{value}', valid options are 'auto', 'true', 'false'") from None


def _login_fits(auth):
    # The server refuses a login whose username:password does not fit 255 bytes
    user, password = auth[CONF_USERNAME], auth[CONF_PASSWORD]
    if "\0" in user + password:
        raise cv.Invalid("username and password cannot contain a NUL character")
    if len(user.encode()) + len(password.encode()) > 254:
        raise cv.Invalid("username and password together at most 254 bytes (UTF-8)")


def _auth(auth):
    _login_fits(auth)
    # As web_server's auth: (the same schema), whose default changes to digest
    if CONF_TYPE not in auth:
        _LOGGER.warning(
            "gate_console: auth: currently defaults to type: basic, which sends the password over the network in an "
            "easily reversible form; the default changes to digest together with web_server's (ESPHome 2027.1.0). "
            "Set type: basic explicitly to keep it, or type: digest now."
        )
    return auth


AUTH_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.Required(CONF_USERNAME): cv.All(cv.string_strict, cv.Length(min=1)),
            cv.Required(CONF_PASSWORD): cv.sensitive(cv.All(cv.string_strict, cv.Length(min=1))),
            cv.Optional(CONF_TYPE): cv.one_of("basic", "digest", lower=True),
        }
    ),
    _auth,
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(GateConsole),
            cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(web_server_base.WebServerBase),
            cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4),
            cv.Optional(CONF_MANAGE_NETWORK, default="auto"): _manage_network,
            cv.Optional(CONF_AUTH): AUTH_SCHEMA,
            cv.Optional(CONF_RAW_SEND, default=False): cv.boolean,
            cv.Optional(CONF_LANGUAGES, default=["en"]): cv.All(
                cv.ensure_list(cv.one_of(*LANGUAGES, lower=True)), cv.Length(min=1), _languages
            ),
            # Held: 5 s opens the temporary access point, 10 s resets; the LED shows the phase. A pin, or any
            # ESPHome output for the LED; inverted: as the board needs it.
            cv.Optional(CONF_BUTTON): pins.gpio_input_pin_schema,
            cv.Optional(CONF_STATUS_LED): cv.Any(pins.gpio_output_pin_schema, cv.use_id(output.BinaryOutput)),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    esphome_2026_11,
    cv.only_on_esp32,
    cv.only_with_framework("esp-idf"),
    _http_clients,
)


def _final_validate(config):
    full = fv.full_config.get()
    web = full.get(CONF_WEB_SERVER)
    if config[CONF_MANAGE_NETWORK] == "auto":
        config[CONF_MANAGE_NETWORK] = web is None
    manage = config[CONF_MANAGE_NETWORK]
    if not manage:
        # They follow the access point and the factory reset, both of which only the console's own network has
        for key in (CONF_BUTTON, CONF_STATUS_LED):
            if key in config:
                raise cv.Invalid(f"{key}: needs manage_network: true", path=[key])
    if web is not None and CONF_AUTH in config:
        raise cv.Invalid(
            "auth: with web_server in the configuration the console uses web_server's auth:, one login for both; "
            "remove gate_console: auth:",
            path=[CONF_AUTH],
        )
    if manage:
        _validate_manage(full, web, config)
    elif web is None and CONF_AUTH not in config:
        _LOGGER.warning("gate_console has no auth: anyone on the network can use the console. %s", NO_LOGIN_HOST)
    elif web is not None and CONF_AUTH not in web:
        _LOGGER.warning("web_server has no auth: anyone on the network can use the console. %s", NO_LOGIN_HOST)
    if config[CONF_RAW_SEND]:
        _LOGGER.warning(
            "gate_console: raw_send: on lets the console send any valid frame, protected registers included, "
            "in service mode"
        )
    # The stock page's only hook is one js_include: the console link, unless the YAML brings its own. Its embedded
    # (local) page never loads a js_include.
    if web is not None and CONF_JS_INCLUDE not in web:
        from esphome.components import web_server

        local = web_server.serve_local(web, full.get(CONF_WIFI))
        if local:
            _LOGGER.info("gate_console: web_server serves its page locally, which has no room for the console link")
        else:
            web[CONF_JS_INCLUDE] = str(LINK_JS)


def _validate_manage(full, web, config):
    def refuse(text):
        raise cv.Invalid(f"manage_network: true (the default without web_server) {text}", path=[CONF_MANAGE_NETWORK])

    # The console registers its handlers and starts the access point in a set order against these components
    for name in ("gate_console", "captive_portal", "web_server_base"):  # wifi has no setup_priority option
        conf = config if name == "gate_console" else full.get(name)
        if name in (CORE.raw_config or {}) and isinstance(conf, dict) and "setup_priority" in conf:
            refuse(f"refuses {name}: setup_priority: the console's handler order depends on the defaults")
    # Safe mode returns from setup before the console exists, with wifi and captive_portal running: the YAML's access
    # point and captive_portal's network form with no login. Nothing in it can update the firmware (the OTA handler
    # comes after it), so it is switched off; recovery is the console's button and its own update page.
    if (safe := full.get("safe_mode")) is not None and not safe.get("disabled"):
        if "safe_mode" in (CORE.raw_config or {}):
            refuse("refuses safe_mode (set safe_mode: disabled: true): it runs captive_portal without the console")
        safe["disabled"] = True
        safe.pop(CONF_ID, None)
    # OTA rollback leaves marking a new image valid to safe_mode: without it every update would boot once and be
    # rolled back at the next reset. esp32's own check may have run while safe_mode was still on, so it is set here.
    raw_advanced = (CORE.raw_config or {}).get("esp32", {}).get(CONF_FRAMEWORK, {}).get("advanced", {})
    if cv.boolean(raw_advanced.get("enable_ota_rollback", False)):
        refuse("refuses esp32: framework: advanced: enable_ota_rollback: true: rollback needs safe_mode, which the "
               "console switches off")
    if (advanced := full.get("esp32", {}).get(CONF_FRAMEWORK, {}).get("advanced")) is not None:
        advanced["enable_ota_rollback"] = False
    # provisioning: closes the access point after its window; the console keeps the first-boot one until it joins
    if "provisioning" in full:
        refuse("refuses provisioning: the console keeps the first-boot access point until a network is joined")

    if web is not None and CONF_AUTH not in web:
        # Its page would be open on the LAN (with the log stream), next to a console that is not
        refuse("with web_server needs web_server: auth:, which is the LAN login for both pages")
    if web is not None:
        # web_server's login is the console's LAN login: the console's limits apply to it
        try:
            _login_fits(web[CONF_AUTH])
        except cv.Invalid as e:
            raise cv.Invalid(f"web_server: auth: is the console's LAN login here: {e.msg}", path=[CONF_MANAGE_NETWORK]) from e
    wifi = full.get(CONF_WIFI)
    if wifi is None or CONF_AP not in wifi:
        refuse("needs wifi: ap:; for the console without its own network set manage_network: false")
    # On the access point its password is the console's login
    if not wifi[CONF_AP].get(CONF_PASSWORD):
        refuse("needs a password on the access point (wifi: ap: password:): there it is the console's login")
    # WISP routes between the AP and the network, ALWAYS_ON keeps the AP up
    if (mode := wifi[CONF_AP].get("ap_mode", "FALLBACK")) != "FALLBACK":
        refuse(f"needs the AP in its default mode, not ap_mode: {mode}: AP clients must reach only this device")
    options = full.get("esp32", {}).get(CONF_FRAMEWORK, {}).get("sdkconfig_options", {})
    for key in ("CONFIG_LWIP_IP_FORWARD", "CONFIG_LWIP_IPV4_NAPT", "CONFIG_LWIP_IPV6_FORWARD"):
        if str(options.get(key, "n")).lower() in ("y", "true", "1"):
            refuse(f"refuses {key}: AP clients must reach only this device")
    _quiet_wifi_log(full)
    if (timeout := wifi.get(CONF_REBOOT_TIMEOUT)) is not None and timeout.total_milliseconds != 0:
        _LOGGER.warning(
            "manage_network: true: wifi: reboot_timeout is %s, so the device restarts when it has no network for "
            "that long and nobody is on the access point; set reboot_timeout: 0s to keep it running",
            timeout,
        )


def _quiet_wifi_log(full):
    """wifi logs the access point's password at CONFIG level each time it sets the AP up (setup_ap_config_), and the
    console starts and restarts the AP at runtime: its tag is limited to INFO, so the line is never emitted (serial,
    web_server's log stream, the API). Unless the YAML sets a level for wifi itself, or the global level is already
    INFO or less (then CONFIG lines are compiled out anyway)."""
    logger = full.get("logger")
    if logger is None:
        return
    levels = ["NONE", "ERROR", "WARN", "INFO", "CONFIG", "DEBUG", "VERBOSE", "VERY_VERBOSE"]
    if levels.index(logger.get("level", "DEBUG")) <= levels.index("INFO"):
        return
    logs = logger.setdefault("logs", {})
    if CONF_WIFI in logs:
        if levels.index(logs[CONF_WIFI]) > levels.index("INFO"):
            _LOGGER.warning(
                "manage_network: true: logger: logs: wifi: %s logs the access point's password whenever the console "
                "starts the access point",
                logs[CONF_WIFI],
            )
        return
    logs[CONF_WIFI] = "INFO"


FINAL_VALIDATE_SCHEMA = _final_validate


def page(languages):
    """The console page with the listed languages' tables, gzipped (tools/embed_web.py)."""
    spec = importlib.util.spec_from_file_location("bust4_embed_web", REPO / "tools" / "embed_web.py")
    embed = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(embed)
    return gzip.compress(embed.build_page(languages).encode(), 9, mtime=0)


async def to_code(config):
    base = await cg.get_variable(config[CONF_WEB_SERVER_BASE_ID])
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    var = cg.new_Pvariable(config[CONF_ID], base, hub)
    await cg.register_component(var, config)
    cg.add(hub.set_bus_user(var))
    gz = page(config[CONF_LANGUAGES])
    arr = cg.progmem_array(ID("gate_console_page", is_declaration=True, type=cg.uint8), list(gz))
    cg.add(var.set_page(arr, len(gz)))
    web = CORE.config.get(CONF_WEB_SERVER)
    cg.add_define("GATE_CONSOLE_IN_FLIGHT", IN_FLIGHT_GUEST if web is not None else IN_FLIGHT_STANDALONE)
    auth = config.get(CONF_AUTH)
    if config[CONF_MANAGE_NETWORK]:
        cg.add_define("USE_GATE_CONSOLE_MANAGE_NETWORK")
        # The LAN login can be set at runtime: the request's own check is compiled in either way
        cg.add_define("USE_WEBSERVER_AUTH")
        # web_server's /update (captive_portal loads it) only while the portal runs; the console refuses it anyway
        cg.add_define("USE_WEBSERVER_OTA_DISABLED")
        if web is not None:
            auth = web.get(CONF_AUTH)
        if auth is not None:
            # The initial LAN login; the console checks it itself, so web_server_base keeps its own
            cg.add(var.set_lan_login(auth[CONF_USERNAME], auth[CONF_PASSWORD]))
        # How long the network is missing before the fallback access point comes up (when the Device tab turns it on)
        cg.add(var.set_fallback_timeout(CORE.config[CONF_WIFI][CONF_AP][CONF_AP_TIMEOUT].total_milliseconds))
        if (pin := config.get(CONF_BUTTON)) is not None:
            cg.add(var.set_button(await cg.gpio_pin_expression(pin)))
        if (led := config.get(CONF_STATUS_LED)) is not None:
            if isinstance(led, dict):
                cg.add(var.set_status_pin(await cg.gpio_pin_expression(led)))
            else:
                cg.add(var.set_status_output(await cg.get_variable(led)))
    elif auth is not None:
        # Set before setup(): web_server_base's middleware checks it on every request
        cg.add(base.set_auth_username(auth[CONF_USERNAME]))
        cg.add(base.set_auth_password(auth[CONF_PASSWORD]))
    if auth is not None:
        cg.add_define("USE_WEBSERVER_AUTH")
        if auth.get(CONF_TYPE) == "digest":
            cg.add_define("USE_WEBSERVER_AUTH_DIGEST")
    if config[CONF_RAW_SEND]:
        cg.add_define("USE_GATE_CONSOLE_RAW_SEND")
    for lang in config[CONF_LANGUAGES]:
        cg.add_define(f"USE_GATE_CONSOLE_LANG_{lang.upper()}")
        cg.add(var.add_language(lang))
