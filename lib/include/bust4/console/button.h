// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// The console's button and status LED, as pure functions so every host and the host tests make the same decision.
//
// Hold: under 5 s nothing (a knock must do nothing); 5 to 10 s the LED is solid and the release opens the temporary
// access point; 10 to 30 s it blinks fast and the release is a factory reset; past 30 s the LED is off and the release
// does nothing, so a stuck button cannot wipe the unit. A button already held when the unit starts is ignored until
// it is released: on the devkit its pin is GPIO0, a strap pin.
//
// At rest: off on the home network, solid while the access point is up, slow blink with neither.
#include <cstdint>

namespace bust4::console::button {

enum class Led : uint8_t { REST, OFF, SOLID, SLOW_BLINK, FAST_BLINK };
enum class Action : uint8_t { NONE, TEMPORARY_AP, FACTORY_RESET };

inline constexpr uint32_t AP_MS = 5000;
inline constexpr uint32_t RESET_MS = 10000;
inline constexpr uint32_t FORGET_MS = 30000;

struct Hold {
  Led led;         // while held; REST = the at-rest state, so a knock leaves the LED alone
  Action release;  // on release
};

inline Hold held(uint32_t ms, bool at_boot = false) {
  if (at_boot || ms < AP_MS) return {Led::REST, Action::NONE};
  if (ms < RESET_MS) return {Led::SOLID, Action::TEMPORARY_AP};
  if (ms <= FORGET_MS) return {Led::FAST_BLINK, Action::FACTORY_RESET};
  return {Led::OFF, Action::NONE};
}

// The contact, debounced: a reading counts once it held debounce_ms. A press and its release are timed at their edges
// (the reading that changed), not when a tick confirms them, so a late tick cannot move a hold across a bound.
struct Debounce {
  bool down{false};    // debounced
  bool raw{false};     // the last reading
  uint32_t raw_at{0};  // when the reading last changed
  uint32_t down_at{0};  // when the press began
  void start(bool level, uint32_t now) {
    raw = down = level;
    raw_at = down_at = now;
  }
  // True on a debounced release; held_ms: from the press's edge to the release's.
  bool feed(bool level, uint32_t now, uint32_t debounce_ms, uint32_t &held_ms) {
    if (level != raw) {
      raw = level;
      raw_at = now;
    }
    if (raw == down || now - raw_at < debounce_ms) return false;
    down = raw;
    if (down) {
      down_at = raw_at;
      return false;
    }
    held_ms = raw_at - down_at;
    return true;
  }
};

inline Led rest(bool ap_active, bool connected) {
  return ap_active ? Led::SOLID : (connected ? Led::OFF : Led::SLOW_BLINK);
}

}  // namespace bust4::console::button
