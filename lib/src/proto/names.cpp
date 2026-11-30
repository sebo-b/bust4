// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/proto/names.h"
#include <cstddef>

namespace bust4::proto {
namespace detail {

struct CodeName {
  uint8_t code;
  const char *name;
};
struct RegRow {
  uint8_t dev, reg;
  bool danger;
  const char *name;
};
struct ListRef {
  uint8_t unit;
  const CodeName *items;
  size_t n;
};

#include "tables.inc"

template<size_t N> static const char *find(const CodeName (&t)[N], uint8_t c) {
  for (const auto &e : t)
    if (e.code == c) return e.name;
  return nullptr;
}

static const RegRow *find_reg(uint8_t dev, uint8_t reg) {
  for (const auto &r : REGS)
    if (r.dev == dev && r.reg == reg) return &r;
  return nullptr;
}

bool spec_danger(uint8_t dev, uint8_t reg) {
  const RegRow *r = find_reg(dev, reg);
  return r && r->danger;
}

}  // namespace detail

using namespace detail;

const char *reg_name(uint8_t dev, uint8_t reg) {
  const RegRow *r = find_reg(dev, reg);
  return r ? r->name : nullptr;
}
const char *command_name(uint8_t c) { return find(COMMANDS, c); }
const char *state_name(uint8_t s) { return find(STATES, s); }
const char *cause_name(uint8_t c) { return find(CAUSES, c); }
const char *flash_name(uint8_t c) { return find(FLASH, c); }
const char *advanced_name(uint8_t c) { return find(ADVANCED, c); }
const char *unit_label(uint8_t u) { return find(UNITS, u); }
const char *config_bit_name(uint8_t b) { return find(CONFIG_BITS, b); }

const char *automation_type_name(uint8_t t) {
  // spec 5.2, 04/00: prose in the register's description, not a table
  static const char *const N[] = {nullptr, "Sliding", "Sectional", "Swing", "Barrier", "Up-and-over"};
  return t < sizeof N / sizeof *N ? N[t] : nullptr;
}

const char *list_label(uint8_t unit, uint8_t c) {
  if (unit == 0x01) return c == 0 ? "Off" : c == 1 ? "On" : nullptr;  // spec 4.5 unit 01 On/off
  for (const auto &l : LISTS)
    if (l.unit == unit)
      for (size_t i = 0; i < l.n; i++)
        if (l.items[i].code == c) return l.items[i].name;
  return nullptr;
}

}  // namespace bust4::proto
