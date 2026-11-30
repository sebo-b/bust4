# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""select platform bust4: type remotes, the receiver's remote list (one row per record); or register:, a control-unit
register with a list (spec 4.5), the options its descriptor's list (role tool)."""

import esphome.codegen as cg
from esphome.components import select
import esphome.config_validation as cv
from esphome.const import CONF_TYPE

from . import (
    CONF_BUST4_ID,
    CONF_MODE1,
    TUNING_SCHEMA,
    Bust4,
    RemotesSelect,
    bust4_ns,
    by_register,
    hook_register,
    register_final_validate,
    written_register,
)

DEPENDENCIES = ["bust4"]
CONF_FUNCTION_NAMES = "function_names"
Bust4ParamSelect = bust4_ns.class_("Bust4ParamSelect", select.Select)


def _function_names(value):
    """Mode II command number (spec 6.7) -> name."""
    if not isinstance(value, dict):
        raise cv.Invalid("expected a mapping: command number: name")
    return {cv.int_range(min=1, max=15)(k): cv.string_strict(v) for k, v in value.items()}


CONFIG_SCHEMA = by_register(
    select.select_schema(RemotesSelect)
    .extend(
        {
            cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4),
            cv.Required(CONF_TYPE): cv.one_of("remotes", lower=True),
            cv.Optional(CONF_FUNCTION_NAMES, default={}): _function_names,
            cv.Optional(CONF_MODE1, default="Mode I"): cv.string_strict,
        }
    )
    .extend(cv.COMPONENT_SCHEMA),
    cv.All(select.select_schema(Bust4ParamSelect).extend(TUNING_SCHEMA), written_register),
)
FINAL_VALIDATE_SCHEMA = register_final_validate


async def to_code(config):
    if "register" in config:
        # the descriptor's list replaces it once read
        var = await select.new_select(config, options=["unknown"])
        return await hook_register(var, config, "SELECT")
    var = await select.new_select(config, options=["none"])
    await cg.register_component(var, config)
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    cg.add(var.set_parent(hub))
    cg.add(hub.set_read_at_boot())
    for cmd, name in config[CONF_FUNCTION_NAMES].items():
        cg.add(var.add_function_name(cmd, name))
    cg.add(var.set_mode1_name(config[CONF_MODE1]))
    cg.add(var.hook())  # before App.setup(): the hub's first list or learn may come during setup
