// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Remote key frames to press, hold and release. Pure: no bus, the caller passes parsed key events and the time.
// A held key repeats its frame about every 1.05 s and ends with one release (spec 3.6).
#include <cstdint>
#include "bust4/proto/dep.h"

namespace bust4::roles {

struct KeyAction {
  enum Kind : uint8_t { NONE, PRESS, HOLD, RELEASE };
  Kind kind{NONE};
  bool mode2{false};    // the press's form: Mode II command or Mode I key mask
  uint8_t value{0};     // the mask or command number
  uint32_t duration{0}; // RELEASE: ms since the press
};

class KeyTracker {
 public:
  // hold_ms: no release this long after the first frame is a hold; a tap's release comes earlier.
  // repeat_ms: key frames closer than this belong to the same press; a longer gap is a new press (its release was lost).
  explicit KeyTracker(uint32_t hold_ms = 1600, uint32_t repeat_ms = 3000) : hold_ms_(hold_ms), repeat_ms_(repeat_ms) {}
  // One RELEASE per press: a repeated release frame, or one with no press before it, gives NONE. A frame of another key
  // (mode or value) while one is held, or of the same key after repeat_ms, is a new press; ended, if set, then gets the
  // held press's RELEASE, to report first.
  KeyAction feed(const proto::KeyEvent &e, uint32_t now, KeyAction *ended = nullptr);
  KeyAction tick(uint32_t now);  // raises HOLD
  uint32_t next_deadline(uint32_t now) const;

 private:
  KeyAction press_() const;
  uint32_t hold_ms_, repeat_ms_;
  bool pressed_{false}, held_{false}, mode2_{false};
  uint8_t value_{0};
  bool has_id_{false};  // the held press came in the long form (spec 3.6): code_ is its remote
  uint32_t code_{0};
  uint32_t press_ms_{0}, last_ms_{0};
};

}  // namespace bust4::roles
