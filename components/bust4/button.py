# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""button platform bust4: one ordinary run command (spec 3.2), by name or hex code. Role tool."""

import esphome.codegen as cg
from esphome.components import button
import esphome.config_validation as cv
from esphome.const import CONF_COMMAND

from . import CONF_BUST4_ID, Bust4, bust4_ns, cu_entity_final_validate, ordinary_command

DEPENDENCIES = ["bust4"]
Bust4Button = bust4_ns.class_("Bust4Button", button.Button)

CONFIG_SCHEMA = button.button_schema(Bust4Button).extend(
    {
        cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4),
        cv.Required(CONF_COMMAND): ordinary_command,
    }
)
FINAL_VALIDATE_SCHEMA = cu_entity_final_validate


async def to_code(config):
    var = await button.new_button(config)
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    cg.add(var.set_parent(hub))
    cg.add(var.set_command(config[CONF_COMMAND]))
    cg.add(hub.allow_command(config[CONF_COMMAND]))
