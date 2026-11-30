# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""BusT4 hub: the port, the bus task, the control-unit emulator, the receiver features and the control-unit client."""

import functools
import importlib.util
from pathlib import Path
import re

from esphome import automation, pins
from esphome.components import select
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import (
    CONF_COMMAND,
    CONF_DURATION,
    CONF_ID,
    CONF_INDEX,
    CONF_PIN,
    CONF_RX_PIN,
    CONF_STATE,
    CONF_TRIGGER_ID,
    CONF_TX_PIN,
    CONF_VALUE,
    __version__ as ESPHOME_VERSION,
)
from esphome.core import CORE
import esphome.final_validate as fv

CODEOWNERS = []
MULTI_CONF = True

CONF_BUST4_ID = "bust4_id"
CONF_ROLE = "role"
CONF_AUTOMATION_TYPE = "automation_type"
CONF_SIMULATOR = "simulator"
CONF_RECEIVER_ADDRESS = "receiver_address"
CONF_UART_NUM = "uart_num"
CONF_ON_KEY = "on_key"
CONF_ON_REMOTES = "on_remotes"
CONF_ON_LEARNED = "on_learned"
CONF_ON_MESSAGE = "on_message"
CONF_ON_REFUSED = "on_refused"
CONF_MODE1 = "mode1"
CONF_SLOT = "slot"
CONF_REMOTE = "remote"
CONF_ENABLED = "enabled"
CONF_MODE2 = "mode2"
CONF_HOLD_MS = "hold_ms"
CONF_SERIAL = "serial"
CONF_CONTROL_UNIT = "control_unit"
CONF_PRESENT = "present"
CONF_AFTER_STATUS = "after_status"
CONF_TX_IDLE_AT_BOOT = "tx_idle_at_boot"
CONF_REFUSE_CONFIG_WRITES = "refuse_config_writes"
CONF_APPLY_REFUSED = "apply_refused"
CONF_SILENT_MS = "silent_ms"
CONF_SET_BUDGET = "set_budget"
CONF_REGISTER = "register"
CONF_DEVICE = "device"

# Fully qualified: the library's own namespace is ::bust4
bust4_ns = cg.global_ns.namespace("esphome").namespace("bust4")
Bust4 = bust4_ns.class_("Bust4", cg.Component)
RemoteSlot = bust4_ns.struct("RemoteSlot")
Simulator = bust4_ns.enum("Simulator", is_class=True)
Fit = bust4_ns.enum("Fit", is_class=True)
RemotesSelect = bust4_ns.class_("RemotesSelect", select.Select, cg.Component)

ReadRemotesAction = bust4_ns.class_("ReadRemotesAction", automation.Action)
LearnAction = bust4_ns.class_("LearnAction", automation.Action)
LearnStopAction = bust4_ns.class_("LearnStopAction", automation.Action)
RemoveRemoteAction = bust4_ns.class_("RemoveRemoteAction", automation.Action)
SetRemoteEnabledAction = bust4_ns.class_("SetRemoteEnabledAction", automation.Action)
SetStateAction = bust4_ns.class_("SetStateAction", automation.Action)
SimulateKeyAction = bust4_ns.class_("SimulateKeyAction", automation.Action)
SimulateRemoteAction = bust4_ns.class_("SimulateRemoteAction", automation.Action)
SimulateControlUnitAction = bust4_ns.class_("SimulateControlUnitAction", automation.Action)
SimulateReceiverAction = bust4_ns.class_("SimulateReceiverAction", automation.Action)
ReadParametersAction = bust4_ns.class_("ReadParametersAction", automation.Action)

# The library lives in this repository: components/bust4/ -> ../../lib; the simulator (test support) in ../../sim
REPO = Path(__file__).resolve().parent.parent.parent

SIMULATORS = {
    False: Simulator.OFF,
    True: Simulator.RECEIVER,
    "with_control_unit": Simulator.WITH_CONTROL_UNIT,
    # role tool: a control unit of this kind next to the receiver
    "swing": Simulator.SWING,
    "sliding": Simulator.SLIDING,
    "barrier": Simulator.BARRIER,
}
CU_FIXTURES = ("swing", "sliding", "barrier")


def esphome_2026_11(config):
    """Both components need ESPHome 2026.11.0 or later (web_server_base.add_httpd_clients, web_server.serve_local)."""
    if cv.Version.parse(ESPHOME_VERSION) < cv.Version(2026, 11, 0):
        raise cv.Invalid(f"needs ESPHome 2026.11.0 or later (this is {ESPHOME_VERSION})")
    return config


def _simulator(value):
    if isinstance(value, str) and value.lower() in ("with_control_unit", *CU_FIXTURES):
        return value.lower()
    return cv.boolean(value)


def _one_device(value):
    """Not a broadcast (address FF) or wildcard (endpoint 7F) destination (spec 2.3)."""
    value = cv.hex_uint16_t(value)
    if value >> 8 == 0xFF or value & 0x7F == 0x7F:
        raise cv.Invalid("one device, not a broadcast or wildcard address (spec 2.3)")
    return value


def _gen():
    spec = importlib.util.spec_from_file_location("bust4_gen_tables", REPO / "tools" / "gen_tables.py")
    gen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gen)
    return gen


def spec_table(file, num, first, name_col):
    """code -> name from a table of the spec, through the table generator."""
    gen = _gen()
    return gen.entries(gen.pick(gen.section(REPO / "spec", file, num), first), name_col)


FLAG_NAMES = {"DANGER", "NEVER_READ", "VOLATILE", "SECRET", "NO_SWEEP", "NEVER_SHOWN"}  # proto::RegFlag


@functools.cache
def flag_table():
    """(dev, reg) -> the library's safety classes (proto::reg_flags): the spec's DANGER tags through the table
    generator, and the tool-policy rows of lib/src/proto/safety.cpp read from that file, so there is one list. Fails
    closed: a row of that table that does not parse is an error, not a register without flags."""
    gen, spec = _gen(), REPO / "spec"
    tables = (("5-registers.md", "5.1", 0x00), ("5-registers.md", "5.2", 0x04), ("5-registers.md", "5.3", 0x11),
              ("6-radio-receiver.md", "6.2", 0x0A))
    flags = {}
    for file, num, d in tables:
        for rd, r, danger, _ in gen.registers(spec, file, num, d):
            if danger:
                flags.setdefault((rd, r), set()).add("DANGER")
    text = (REPO / "lib" / "src" / "proto" / "safety.cpp").read_text(encoding="utf-8")
    body = re.search(r"const Row HAND\[\] = \{\n(.*?)\n\};", text, re.S)
    lines = [line for line in body.group(1).splitlines() if not line.strip().startswith("//")] if body else []
    if not lines:
        raise cv.Invalid("lib/src/proto/safety.cpp: no HAND table found; register entities refused")
    for line in lines:
        m = re.fullmatch(r"\s*\{0x([0-9A-F]{2}), 0x([0-9A-F]{2}), ([A-Z_ |]+)\},(\s*//.*)?", line)
        names = {x.strip() for x in m.group(3).split("|")} if m else set()
        if not m or not names <= FLAG_NAMES:
            raise cv.Invalid(f"lib/src/proto/safety.cpp: a HAND row does not parse: {line.strip()!r}; register entities refused")
        flags.setdefault((int(m.group(1), 16), int(m.group(2), 16)), set()).update(names)
    return flags


def reg_flags(dev, reg):
    return set(flag_table().get((dev, reg), ()))


@functools.cache
def menu_headings():
    """Device 04 registers spec 5.2 calls menu headings: they hold no value."""
    gen = _gen()
    rows = gen.chunks(gen.pick(gen.section(REPO / "spec", "5-registers.md", "5.2"), "Reg"), "Name")
    return {gen.codes(key)[0] for key, _, part in rows if "Holds no value" in " ".join(part)}


def snake(name):
    return re.sub(r"[^a-z0-9]+", "_", name.lower()).strip("_")


def ordinary_command(value):
    """A run command any remote could send: 00-07 or 0B-1A (spec 3.2), by snake_case name or as two hex digits, "0B" or
    "0x0B". A YAML number is refused: 15 would be read as decimal, 0x0B cannot be told from 11, true from 01."""
    names = spec_table("3-dep.md", "3.2", "Code", "Command")  # run commands (spec 3.2)
    ordinary = {c: n for c, n in names.items() if c <= 0x07 or 0x0B <= c <= 0x1A}
    if not isinstance(value, str):
        raise cv.Invalid(f"command {value!r}: a name, or two hex digits as a string, for example \"0B\" (spec 3.2)")
    hex_code = re.fullmatch(r"(?:0[xX])?([0-9a-fA-F]{2})", value)
    if not hex_code:
        by_name = {snake(n): c for c, n in ordinary.items()}
        if value not in by_name:
            raise cv.Invalid(f"unknown run command {value!r}; one of: {', '.join(sorted(by_name))}")
        return by_name[value]
    code = int(hex_code.group(1), 16)
    if code not in ordinary:
        raise cv.Invalid(f"command 0x{code:02X}: only 00-07 and 0B-1A (spec 3.2)")
    return code


def cu_entity_final_validate(config):
    """Control-unit entities need the hub in role tool."""
    full = fv.full_config.get()
    hub = full.get_config_for_path(full.get_path_for_id(config[CONF_BUST4_ID])[:-1])
    if hub[CONF_ROLE] != "tool":
        raise cv.Invalid("control-unit entities need the bust4 hub in role: tool")
    return config


def tuning_register(config, writable=False):
    """A control-unit register as an entity (role tool): device 04 only, whose registers have descriptors (spec 4.5).
    Refused here: the receiver's device 0A (its own entities), other devices, the protected 04/11 and 04/13 (spec 9.1),
    menu headings (spec 5.2), and what the safety classes keep from entities (proto::reg_flags). Size, range, unit and
    list come from the descriptor read from the unit (spec 4.5), so the YAML gives no unit."""
    dev, reg = config[CONF_DEVICE], config[CONF_REGISTER]
    name = f"{dev:02X}/{reg:02X}"
    if dev == 0x0A:
        raise cv.Invalid(f"{name}: device 0A is the receiver; its settings have their own entities (spec 6.2)")
    if dev != 0x04:
        raise cv.Invalid(f"{name}: device 04 only, the control unit's registers with descriptors (spec 4.5)")
    if reg in menu_headings():
        raise cv.Invalid(f"{name}: a menu heading, it holds no value (spec 5.2)")
    if dev == 0x04 and reg in (0x11, 0x13):
        raise cv.Invalid(f"{name}: a protected register (spec 9.1), not an entity; 04/11 is shown by type: position")
    if writable and dev == 0x04 and reg == 0xDE:
        raise cv.Invalid(f"{name}: a SET starts the self-test (spec 5.2), which needs the owner's approval; a sensor may read it")
    why = {
        "DANGER": "DANGER (spec 9.1): it moves the automation, loses configuration or bricks a device",
        "NEVER_READ": "never read: a read has side effects or carries nothing",
        "SECRET": "a password, PIN or key",
        "NO_SWEEP": "not a plain value: a read needs request data",
    }
    for flag in why:
        if flag in reg_flags(dev, reg):
            raise cv.Invalid(f"{name}: {why[flag]}; not an entity")
    if "unit_of_measurement" in config:
        raise cv.Invalid(f"{name}: the unit is the descriptor's (spec 4.5), not the YAML's")
    return config


def written_register(config):
    """tuning_register for the platforms that write (number, select, switch): also refuses 04/DE, whose SET starts the
    self-test (spec 5.2). 11/11 (spec 5.3) is refused already: device 04 only."""
    return tuning_register(config, writable=True)


def _no_bool(validator):
    """A number, not a YAML boolean (true would be 1)."""

    def validate(value):
        if isinstance(value, bool):
            raise cv.Invalid(f"{value!r}: a number, not a boolean")
        return validator(value)

    return validate


TUNING_SCHEMA = {
    cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4),
    cv.Required(CONF_REGISTER): _no_bool(cv.hex_uint8_t),
    cv.Optional(CONF_DEVICE, default=0x04): _no_bool(cv.hex_uint8_t),
    # needed for an indexed register (spec 4.4), refused for another; known only from the descriptor
    cv.Optional(CONF_INDEX): _no_bool(cv.int_range(min=0, max=255)),
}


def by_register(other, register):
    """One platform, two kinds of entity: with register: a control-unit register, else the platform's other kind."""

    def validate(value):
        return register(value) if isinstance(value, dict) and CONF_REGISTER in value else other(value)

    return validate


def register_final_validate(config):
    return cu_entity_final_validate(config) if CONF_REGISTER in config else config


async def hook_register(var, config, fit):
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    cg.add(var.set_parent(hub))
    cg.add(var.hook(config[CONF_DEVICE], config[CONF_REGISTER], config.get(CONF_INDEX, -1), getattr(Fit, fit)))


def _trigger(*args):
    return automation.validate_automation(
        {cv.GenerateID(CONF_TRIGGER_ID): cv.declare_id(automation.Trigger.template(*args))}
    )


def _hardware_uarts():
    """The ESP32 variant's hardware UARTs (ESP-IDF's SOC_UART_HP_NUM), or None where the variant is not known here."""
    from esphome.components.esp32 import get_esp32_variant

    variant = get_esp32_variant()
    return {"ESP32": 3, "ESP32S3": 3, "ESP32P4": 5, "ESP32S2": 2, "ESP32C2": 2, "ESP32C3": 2, "ESP32C5": 2,
            "ESP32C6": 2, "ESP32C61": 2, "ESP32H2": 2}.get(variant)


def _validate(config):
    sim = config[CONF_SIMULATOR]
    split = CONF_TX_PIN in config or CONF_RX_PIN in config
    if sim is not False:
        if not CORE.is_host:
            raise cv.Invalid("simulator: only on the host platform")
        if CONF_PIN in config or split:
            raise cv.Invalid("simulator: takes no pins")
    else:
        if CORE.is_host:
            raise cv.Invalid("the host platform has no BusT4 port: set simulator")
        if (uarts := _hardware_uarts()) is not None and config[CONF_UART_NUM] >= uarts:
            raise cv.Invalid(f"uart_num: this chip has UART0-{uarts - 1}", path=[CONF_UART_NUM])
        if (CONF_PIN in config) == split or (split and not (CONF_TX_PIN in config and CONF_RX_PIN in config)):
            raise cv.Invalid("set pin (single wire) or both tx_pin and rx_pin")
    if config[CONF_ROLE] != "control_unit":
        if CONF_AUTOMATION_TYPE in config or CONF_ON_REFUSED in config:
            raise cv.Invalid("automation_type and on_refused: only with role: control_unit")
    elif CONF_CONTROL_UNIT in config or sim in CU_FIXTURES:
        raise cv.Invalid("control_unit and simulator swing, sliding, barrier: only with role: tool")
    if sim is not False and config.get(CONF_TX_IDLE_AT_BOOT):
        raise cv.Invalid("tx_idle_at_boot: not with the simulator")
    config.setdefault(CONF_TX_IDLE_AT_BOOT, split)
    return config


def _final_validate(config):
    """One hub per UART: two would drive the same port."""
    if config[CONF_SIMULATOR] is False:
        same = [c for c in fv.full_config.get().get("bust4", [])
                if c[CONF_SIMULATOR] is False and c[CONF_UART_NUM] == config[CONF_UART_NUM]]
        if len(same) > 1:
            raise cv.Invalid(f"uart_num {config[CONF_UART_NUM]}: another bust4 hub uses this UART", path=[CONF_UART_NUM])
    return config


FINAL_VALIDATE_SCHEMA = _final_validate


CONFIG_SCHEMA = cv.All(
    esphome_2026_11,
    cv.only_on(["esp32", "host"]),  # the UART port (ESP-IDF) or the simulator
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(Bust4),
            cv.Optional(CONF_PIN): pins.internal_gpio_output_pin_number,
            cv.Optional(CONF_TX_PIN): pins.internal_gpio_output_pin_number,
            cv.Optional(CONF_RX_PIN): pins.internal_gpio_input_pin_number,
            cv.Optional(CONF_UART_NUM, default=1): cv.int_range(min=0, max=2),
            # TX at its idle level before setup (spec 1.1); default on with tx_pin + rx_pin
            cv.Optional(CONF_TX_IDLE_AT_BOOT): cv.boolean,
            cv.Optional(CONF_ROLE, default="tool"): cv.one_of("tool", "control_unit", lower=True),
            cv.Optional(CONF_AUTOMATION_TYPE): cv.hex_uint8_t,
            cv.Optional(CONF_RECEIVER_ADDRESS, default=0x000A): _one_device,
            cv.Optional(CONF_CONTROL_UNIT): _one_device,
            cv.Optional(CONF_SIMULATOR, default=False): _simulator,
            cv.Optional(CONF_ON_KEY): _trigger(cg.std_string, cg.bool_, cg.uint8, cg.uint32),
            cv.Optional(CONF_ON_REMOTES): _trigger(cg.std_vector.template(RemoteSlot)),
            cv.Optional(CONF_ON_LEARNED): _trigger(cg.std_vector.template(cg.uint8), cg.int_),
            cv.Optional(CONF_ON_MESSAGE): _trigger(cg.std_string),
            cv.Optional(CONF_ON_REFUSED): _trigger(),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    _validate,
)

TRIGGERS = (
    (CONF_ON_KEY, "add_on_key", [(cg.std_string, "event"), (cg.bool_, "mode2"), (cg.uint8, "value"), (cg.uint32, "duration_ms")]),
    (CONF_ON_REMOTES, "add_on_remotes", [(cg.std_vector.template(RemoteSlot), "remotes")]),
    (CONF_ON_LEARNED, "add_on_learned", [(cg.std_vector.template(cg.uint8), "record"), (cg.int_, "slot")]),
    (CONF_ON_MESSAGE, "add_on_message", [(cg.std_string, "message")]),
    (CONF_ON_REFUSED, "add_on_refused", []),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add_library("bust4", None, (REPO / "lib").as_uri())
    if CONF_PIN in config:
        cg.add(var.set_pins(config[CONF_PIN], config[CONF_PIN]))
    elif CONF_TX_PIN in config:
        cg.add(var.set_pins(config[CONF_TX_PIN], config[CONF_RX_PIN]))
    if config[CONF_TX_IDLE_AT_BOOT] and CORE.is_esp32:
        # A static initializer in main.cpp: runs before app_main, so before setup and safe mode.
        tx = config.get(CONF_TX_PIN, config.get(CONF_PIN))
        od = "true" if CONF_PIN in config else "false"
        cg.add_global(cg.RawStatement(f"static const bool bust4_tx_idle_{tx} = esphome::bust4::release_tx_at_boot({tx}, {od});"))
    cg.add(var.set_uart_num(config[CONF_UART_NUM]))
    if config[CONF_ROLE] == "control_unit":
        cg.add(var.set_control_unit(True))
        cg.add(var.set_automation_type(config.get(CONF_AUTOMATION_TYPE, 0x03)))
    cg.add(var.set_receiver_address(config[CONF_RECEIVER_ADDRESS]))
    if CONF_CONTROL_UNIT in config:
        cg.add(var.set_control_unit_address(config[CONF_CONTROL_UNIT]))
    sim = config[CONF_SIMULATOR]
    if sim is not False:
        cg.add(var.set_simulator(SIMULATORS[sim]))
        cg.add_define("USE_BUST4_SIM")
        cg.add_library("bust4-sim", None, (REPO / "sim").as_uri())
    for key, method, args in TRIGGERS:
        for conf in config.get(key, []):
            trigger = cg.new_Pvariable(conf[CONF_TRIGGER_ID])
            cg.add(getattr(var, method)(trigger))
            await automation.build_automation(trigger, args, conf)


# ---------------- actions

HUB_ACTION_SCHEMA = automation.maybe_simple_id({cv.GenerateID(): cv.use_id(Bust4)})


@automation.register_action("bust4.read_remotes", ReadRemotesAction, HUB_ACTION_SCHEMA, synchronous=True)
async def read_remotes_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    return var


@automation.register_action("bust4.read_parameters", ReadParametersAction, HUB_ACTION_SCHEMA, synchronous=True)
async def read_parameters_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    return var


@automation.register_action("bust4.learn_stop", LearnStopAction, HUB_ACTION_SCHEMA, synchronous=True)
async def learn_stop_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    return var


@automation.register_action(
    "bust4.learn",
    LearnAction,
    cv.All(
        cv.Schema(
            {
                cv.GenerateID(): cv.use_id(Bust4),
                # Mode II command number; 0 (or mode1: true) stores the whole remote in Mode I
                cv.Optional(CONF_COMMAND): cv.templatable(cv.int_range(min=0, max=15)),
                cv.Optional(CONF_MODE1): cv.boolean,
                cv.Optional(CONF_DURATION, default="60s"): cv.templatable(cv.positive_time_period_milliseconds),
            }
        ),
        cv.has_exactly_one_key(CONF_COMMAND, CONF_MODE1),
    ),
    synchronous=True,
)
async def learn_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    if CONF_COMMAND in config:
        cg.add(var.set_command(await cg.templatable(config[CONF_COMMAND], args, cg.int32)))
    else:
        if not config[CONF_MODE1]:
            raise cv.Invalid("mode1: false needs command:")
        cg.add(var.set_command(0))
    cg.add(var.set_duration(await cg.templatable(config[CONF_DURATION], args, cg.uint32)))
    return var


def _slot_schema(extra):
    return cv.All(
        cv.Schema(
            {
                cv.GenerateID(): cv.use_id(Bust4),
                cv.Optional(CONF_SLOT): cv.templatable(cv.int_range(min=0, max=1023)),
                cv.Optional(CONF_REMOTE): cv.use_id(RemotesSelect),
                **extra,
            }
        ),
        cv.has_exactly_one_key(CONF_SLOT, CONF_REMOTE),
    )


async def _slot_action(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    if CONF_SLOT in config:
        cg.add(var.set_slot(await cg.templatable(config[CONF_SLOT], args, cg.int_)))
    else:
        cg.add(var.set_remote(await cg.get_variable(config[CONF_REMOTE])))
    return var


@automation.register_action("bust4.remove_remote", RemoveRemoteAction, _slot_schema({}), synchronous=True)
async def remove_remote_to_code(config, action_id, template_arg, args):
    return await _slot_action(config, action_id, template_arg, args)


@automation.register_action(
    "bust4.set_remote_enabled",
    SetRemoteEnabledAction,
    # enabled: omitted toggles what the receiver holds
    _slot_schema({cv.Optional(CONF_ENABLED): cv.templatable(cv.boolean)}),
    synchronous=True,
)
async def set_remote_enabled_to_code(config, action_id, template_arg, args):
    var = await _slot_action(config, action_id, template_arg, args)
    if CONF_ENABLED in config:
        cg.add(var.set_enabled(await cg.templatable(config[CONF_ENABLED], args, cg.bool_)))
    return var


@automation.register_action(
    "bust4.set_state",
    SetStateAction,
    cv.Schema({cv.GenerateID(): cv.use_id(Bust4), cv.Required(CONF_STATE): cv.templatable(cv.hex_uint8_t)}),
    synchronous=True,
)
async def set_state_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    cg.add(var.set_state(await cg.templatable(config[CONF_STATE], args, cg.uint8)))
    return var


def _host_only(config):
    if not CORE.is_host:
        raise cv.Invalid("only with the simulator (host platform)")
    return config


@automation.register_action(
    "bust4.simulate_key",
    SimulateKeyAction,
    cv.All(
        cv.Schema(
            {
                cv.GenerateID(): cv.use_id(Bust4),
                cv.Required(CONF_VALUE): cv.templatable(cv.hex_uint8_t),
                cv.Optional(CONF_MODE2, default=False): cv.templatable(cv.boolean),
                cv.Optional(CONF_HOLD_MS, default=400): cv.templatable(cv.uint32_t),
            }
        ),
        _host_only,
    ),
    synchronous=True,
)
async def simulate_key_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    cg.add(var.set_value(await cg.templatable(config[CONF_VALUE], args, cg.uint8)))
    cg.add(var.set_mode2(await cg.templatable(config[CONF_MODE2], args, cg.bool_)))
    cg.add(var.set_hold_ms(await cg.templatable(config[CONF_HOLD_MS], args, cg.uint32)))
    return var


@automation.register_action(
    "bust4.simulate_remote",
    SimulateRemoteAction,
    cv.All(
        cv.Schema(
            {
                cv.GenerateID(): cv.use_id(Bust4),
                cv.Required(CONF_SERIAL): cv.templatable(cv.hex_uint32_t),
            }
        ),
        _host_only,
    ),
    synchronous=True,
)
async def simulate_remote_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    cg.add(var.set_serial(await cg.templatable(config[CONF_SERIAL], args, cg.uint32)))
    return var


@automation.register_action(
    "bust4.simulate_control_unit",
    SimulateControlUnitAction,
    cv.All(
        automation.maybe_simple_id(
            {
                cv.GenerateID(): cv.use_id(Bust4),
                # false: the control unit falls silent
                cv.Optional(CONF_PRESENT, default=True): cv.templatable(cv.boolean),
                # it answers the next 04/01, then falls silent
                cv.Optional(CONF_AFTER_STATUS, default=False): cv.templatable(cv.boolean),
            }
        ),
        _host_only,
    ),
    synchronous=True,
)
async def simulate_control_unit_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    cg.add(var.set_present(await cg.templatable(config[CONF_PRESENT], args, cg.bool_)))
    cg.add(var.set_after_status(await cg.templatable(config[CONF_AFTER_STATUS], args, cg.bool_)))
    return var


@automation.register_action(
    "bust4.simulate_receiver",
    SimulateReceiverAction,
    cv.All(
        cv.Schema(
            {
                cv.GenerateID(): cv.use_id(Bust4),
                # the receiver refuses SETs of its configuration word 0A/40 (status F2, spec 4.3)
                cv.Required(CONF_REFUSE_CONFIG_WRITES): cv.templatable(cv.boolean),
                # ... and still takes the new word (spec 4.3)
                cv.Optional(CONF_APPLY_REFUSED, default=False): cv.templatable(cv.boolean),
                # GETs of 0A/40 go unanswered for this long, from now
                cv.Optional(CONF_SILENT_MS, default=0): cv.templatable(cv.uint32_t),
                # it takes this many more SETs of any register, then refuses them all; -1: no limit
                cv.Optional(CONF_SET_BUDGET, default=-1): cv.templatable(cv.int_range(min=-1)),
            }
        ),
        _host_only,
    ),
    synchronous=True,
)
async def simulate_receiver_to_code(config, action_id, template_arg, args):
    var = cg.new_Pvariable(action_id, template_arg)
    await cg.register_parented(var, config[CONF_ID])
    cg.add(var.set_refuse_config_writes(await cg.templatable(config[CONF_REFUSE_CONFIG_WRITES], args, cg.bool_)))
    cg.add(var.set_apply_refused(await cg.templatable(config[CONF_APPLY_REFUSED], args, cg.bool_)))
    cg.add(var.set_silent_ms(await cg.templatable(config[CONF_SILENT_MS], args, cg.uint32)))
    cg.add(var.set_set_budget(await cg.templatable(config[CONF_SET_BUDGET], args, cg.int_)))
    return var
