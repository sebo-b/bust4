# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""text_sensor platform bust4: type state (spec 3.4, 7.1) or last_manoeuvre (04/01 byte 2, spec 8.1). Role tool."""

import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import CONF_TYPE

from . import CONF_BUST4_ID, Bust4, bust4_ns, cu_entity_final_validate

DEPENDENCIES = ["bust4"]

CONFIG_SCHEMA = text_sensor.text_sensor_schema().extend(
    {
        cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4),
        cv.Required(CONF_TYPE): cv.one_of("state", "last_manoeuvre", lower=True),
    }
)
FINAL_VALIDATE_SCHEMA = cu_entity_final_validate


async def to_code(config):
    var = await text_sensor.new_text_sensor(config)
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    cg.add(bust4_ns.cu_text_sensor(hub, var, config[CONF_TYPE] == "last_manoeuvre"))
