# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""binary_sensor platform bust4: type moving, opening or closing (spec 7.1). Role tool."""

import esphome.codegen as cg
from esphome.components import binary_sensor
import esphome.config_validation as cv
from esphome.const import CONF_TYPE, DEVICE_CLASS_MOVING

from . import CONF_BUST4_ID, Bust4, bust4_ns, cu_entity_final_validate

DEPENDENCIES = ["bust4"]

CONFIG_SCHEMA = binary_sensor.binary_sensor_schema(device_class=DEVICE_CLASS_MOVING).extend(
    {
        cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4),
        cv.Required(CONF_TYPE): cv.one_of("moving", lower=True),
    }
)
FINAL_VALIDATE_SCHEMA = cu_entity_final_validate


async def to_code(config):
    var = await binary_sensor.new_binary_sensor(config)
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    cg.add(bust4_ns.moving_sensor(hub, var))
