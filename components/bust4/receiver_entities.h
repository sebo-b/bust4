// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Receiver entities (both roles): remote keys as an event, bits of the configuration word as switches. They only
// follow what the hub reports on the main loop; the event sends nothing on the bus.
#include <cstdint>
#include <string>
#include "esphome/core/defines.h"
#include "bust4.h"
#ifdef USE_EVENT
#include "esphome/components/event/event.h"
#endif
#ifdef USE_SWITCH
#include "esphome/components/switch/switch.h"
#endif

namespace esphome::bust4 {

#ifdef USE_EVENT
// One event per key action (spec 3.6), type "<press|hold|release>_<mask|cmd>_<n>": n is the Mode I key mask or the
// Mode II command number (spec 6.7), in decimal. A key outside the event's types (its keys: filter) is not reported.
inline void key_event(Bust4 *hub, event::Event *e) {
  hub->add_key_listener([e](const ::bust4::roles::KeyAction &a) {
    using K = ::bust4::roles::KeyAction;
    const char *kind = a.kind == K::PRESS ? "press" : a.kind == K::HOLD ? "hold" : "release";
    const std::string type = std::string(kind) + (a.mode2 ? "_cmd_" : "_mask_") + std::to_string(a.value);
    for (const char *t : e->get_event_types())
      if (type == t) return e->trigger(t);
  });
}
#endif

#ifdef USE_SWITCH
// One bit of the configuration word (spec 6.6), active low: on = the bit cleared. Shows only what was read from the
// receiver: no restore, nothing assumed, nothing written at boot.
class Bust4ConfigSwitch : public switch_::Switch, public Parented<Bust4> {
 public:
  void hook(uint8_t bit) {
    bit_ = bit;
    this->parent_->add_config_listener(bit, [this](uint16_t word) { this->publish_state(!(word & (1u << bit_))); });
  }

 protected:
  void write_state(bool state) override { this->parent_->set_config_bit(bit_, state); }
  uint8_t bit_{0};
};
#endif

}  // namespace esphome::bust4
