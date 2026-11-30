# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""number platform bust4: a control-unit register with a range (spec 4.5): range, step and scale from its descriptor,
read from the unit. Role tool."""

import esphome.codegen as cg
from esphome.components import number
import esphome.config_validation as cv

from . import TUNING_SCHEMA, bust4_ns, cu_entity_final_validate, hook_register, written_register

DEPENDENCIES = ["bust4"]
Bust4Number = bust4_ns.class_("Bust4Number", number.Number)

CONFIG_SCHEMA = cv.All(number.number_schema(Bust4Number).extend(TUNING_SCHEMA), written_register)
FINAL_VALIDATE_SCHEMA = cu_entity_final_validate


async def to_code(config):
    # 0..0 until the descriptor is read: nothing can be set before then
    var = await number.new_number(config, min_value=0, max_value=0, step=1)
    await hook_register(var, config, "NUMBER")
