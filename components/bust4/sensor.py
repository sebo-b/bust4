# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""sensor platform bust4: type position, 04/11 as % of its descriptor's range (spec 4.5); or register:, the value of a
control-unit register, scaled as its descriptor says (spec 4.5). Role tool."""

import esphome.codegen as cg
from esphome.components import sensor
import esphome.config_validation as cv
from esphome.const import CONF_INDEX, CONF_TYPE, UNIT_PERCENT

from . import (
    CONF_BUST4_ID,
    TUNING_SCHEMA,
    Bust4,
    bust4_ns,
    by_register,
    cu_entity_final_validate,
    hook_register,
    tuning_register,
)

DEPENDENCIES = ["bust4"]

Bust4ParamSensor = bust4_ns.class_("Bust4ParamSensor", sensor.Sensor)

CONFIG_SCHEMA = by_register(
    sensor.sensor_schema(unit_of_measurement=UNIT_PERCENT, accuracy_decimals=0).extend(
        {
            cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4),
            cv.Required(CONF_TYPE): cv.one_of("position", lower=True),
            # per leaf on units with an indexed 04/11 (spec 4.4)
            cv.Optional(CONF_INDEX, default=0): cv.int_range(min=0, max=255),
        }
    ),
    cv.All(sensor.sensor_schema(Bust4ParamSensor).extend(TUNING_SCHEMA), tuning_register),
)
FINAL_VALIDATE_SCHEMA = cu_entity_final_validate


async def to_code(config):
    var = await sensor.new_sensor(config)
    if "register" in config:
        return await hook_register(var, config, "SENSOR")
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    cg.add(bust4_ns.position_sensor(hub, var, config[CONF_INDEX]))
