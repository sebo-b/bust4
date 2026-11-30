// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Names for registers, commands and enumerations, worded as the spec words them. nullptr when the spec has no name.
#include <cstdint>

namespace bust4::proto {

const char *reg_name(uint8_t dev, uint8_t reg);   // spec 5.1-5.3, 6.2
const char *command_name(uint8_t cmd);            // spec 3.2
const char *state_name(uint8_t state);            // spec 7.1
const char *cause_name(uint8_t cause);            // spec 7.2
const char *flash_name(uint8_t code);             // spec 7.3
const char *advanced_name(uint8_t code);          // spec 7.4
const char *automation_type_name(uint8_t type);   // spec 5.2, 04/00
const char *list_label(uint8_t unit, uint8_t code);  // value of a list unit (spec 4.5)
const char *unit_label(uint8_t unit);             // spec 4.5
const char *config_bit_name(uint8_t bit);         // spec 6.6, receiver configuration word 0A/40

// Opening or closing (spec 7.1). 129 and up are events, not states.
inline bool state_moving(uint8_t s) { return s == 2 || s == 3; }
// A state the automation is stopped in (spec 7.1): stopped, open, closed, paused before automatic close, a search
// finished or failed, stopped in a partial position. Not pre-flashing, a search running, 112-120 or an unknown value.
inline bool state_stopped(uint8_t s) { return s == 1 || s == 4 || s == 5 || s == 7 || (s >= 10 && s <= 13) || (s >= 16 && s <= 18); }
// Search failures and the error and warning events from 145 up (spec 7.1).
inline bool state_diagnostic(uint8_t s) { return s == 12 || s == 13 || s > 144; }

namespace detail {
bool spec_danger(uint8_t dev, uint8_t reg);  // the register's spec row carries DANGER
}

}  // namespace bust4::proto
