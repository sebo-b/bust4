# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""switch platform bust4: one bit of the receiver's configuration word 0A/40 (spec 6.6), on = enabled, both roles; or
register:, a control-unit register whose descriptor allows exactly two values (spec 4.5), role tool."""

import esphome.codegen as cg
from esphome.components import switch
import esphome.config_validation as cv
from esphome.const import CONF_RESTORE_MODE

from . import (
    CONF_BUST4_ID,
    TUNING_SCHEMA,
    Bust4,
    bust4_ns,
    by_register,
    hook_register,
    register_final_validate,
    snake,
    spec_table,
    written_register,
)

DEPENDENCIES = ["bust4"]
CONF_RECEIVER_CONFIG = "receiver_config"
Bust4ConfigSwitch = bust4_ns.class_("Bust4ConfigSwitch", switch.Switch)
Bust4ParamSwitch = bust4_ns.class_("Bust4ParamSwitch", switch.Switch)


def receiver_config(value):
    """A bit of the spec 6.6 table, by snake_case name or number. Not bit 8: PIN management goes with the PIN (6.5)."""
    bits = {b: n for b, n in spec_table("6-radio-receiver.md", "6.6", "Bit", "Feature").items() if b != 8}
    by_name = {snake(n): b for b, n in bits.items()}
    if isinstance(value, int) and not isinstance(value, bool) and value in bits:
        return value
    if isinstance(value, str) and value in by_name:
        return by_name[value]
    raise cv.Invalid(f"receiver_config {value!r}: a bit number or one of: {', '.join(sorted(by_name))} (spec 6.6)")


def _no_restore(config):
    """The switch shows what the device holds: nothing restored, assumed or written at boot."""
    if str(config.get(CONF_RESTORE_MODE, "DISABLED")) != "DISABLED" or "restore_state" in config or "initial_state" in config:
        raise cv.Invalid("bust4 switches show the device's value: no restore or initial state")
    return config


CONFIG_SCHEMA = by_register(
    cv.All(
        switch.switch_schema(Bust4ConfigSwitch, block_inverted=True, default_restore_mode="DISABLED").extend(
            {
                cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4),
                cv.Required(CONF_RECEIVER_CONFIG): receiver_config,
            }
        ),
        _no_restore,
    ),
    cv.All(
        switch.switch_schema(Bust4ParamSwitch, block_inverted=True, default_restore_mode="DISABLED").extend(
            TUNING_SCHEMA
        ),
        _no_restore,
        written_register,
    ),
)
FINAL_VALIDATE_SCHEMA = register_final_validate


async def to_code(config):
    var = await switch.new_switch(config)
    if "register" in config:
        return await hook_register(var, config, "SWITCH")
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    cg.add(var.set_parent(hub))
    cg.add(var.hook(config[CONF_RECEIVER_CONFIG]))
