# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""event platform bust4: remote keys (spec 3.6), one event per press, hold and release. Both roles."""

import esphome.codegen as cg
from esphome.components import event
import esphome.config_validation as cv

from . import CONF_BUST4_ID, Bust4, bust4_ns

DEPENDENCIES = ["bust4"]
CONF_KEYS = "keys"
MASKS = (1, 2, 4)  # Mode I key masks (spec 3.6)
COMMANDS = range(1, 16)  # Mode II command numbers (spec 6.7)


def key(value):
    """A key number, not a boolean: YAML true would match key 1."""
    if isinstance(value, bool):
        raise cv.Invalid(f"keys: {value!r} is not a key number")
    return cv.int_range(min=1, max=15)(value)


CONFIG_SCHEMA = event.event_schema().extend(
    {
        cv.GenerateID(CONF_BUST4_ID): cv.use_id(Bust4),
        # only these: a Mode I mask or a Mode II command number, whichever form the key arrives in
        cv.Optional(CONF_KEYS): cv.ensure_list(key),
    }
)


def event_types(keys=None):
    """press_mask_1 ... release_cmd_15: event, form, key."""
    return [
        f"{kind}_{form}_{n}"
        for kind in ("press", "hold", "release")
        for form, values in (("mask", MASKS), ("cmd", COMMANDS))
        for n in values
        if keys is None or n in keys
    ]


async def to_code(config):
    var = await event.new_event(config, event_types=event_types(config.get(CONF_KEYS)))
    hub = await cg.get_variable(config[CONF_BUST4_ID])
    cg.add(bust4_ns.key_event(hub, var))
