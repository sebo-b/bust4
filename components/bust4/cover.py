# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""cover platform bust4: open, close and stop through run commands 03, 04, 02 (spec 3.1, 3.2), and a target position
through 04/0F where the unit has it (spec 5.2; untested on hardware). Role tool."""

import esphome.codegen as cg
from esphome.components import cover
import esphome.config_validation as cv

from . import CONF_BUST4_ID, Bust4, bust4_ns, cu_entity_final_validate

DEPENDENCIES = ["bust4"]
Bust4Cover = bust4_ns.class_("Bust4Cover", cover.Cover, cg.Component)

CONFIG_SCHEMA = (
    cover.cover_schema(Bust4Cover)
    .extend({cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4)})
    .extend(cv.COMPONENT_SCHEMA)
)
FINAL_VALIDATE_SCHEMA = cu_entity_final_validate


async def to_code(config):
    var = await cover.new_cover(config)
    await cg.register_component(var, config)
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    cg.add(var.set_parent(hub))
    for cmd in (0x03, 0x04, 0x02):  # open, close, stop
        cg.add(hub.allow_command(cmd))
    cg.add(var.hook())
