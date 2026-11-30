// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/roles/keys.h"
#include <algorithm>

namespace bust4::roles {

KeyAction KeyTracker::press_() const {
  KeyAction a;
  a.mode2 = mode2_;
  a.value = value_;
  return a;
}

KeyAction KeyTracker::feed(const proto::KeyEvent &e, uint32_t now, KeyAction *ended) {
  KeyAction a = press_();
  if (e.released) {
    if (!pressed_) return {};  // a release with no press seen: nothing to report
    if (e.has_id && has_id_ && e.code != code_) return {};  // another remote's release (the long form names it, spec 3.6)
    pressed_ = false;
    a.kind = KeyAction::RELEASE;
    a.duration = now - press_ms_;
    return a;
  }
  // Another key, or the same key of another remote (the long form names it, spec 3.6): the held one's release was lost
  const bool other = pressed_ && (e.mode2 != mode2_ || e.value != value_ || (e.has_id && has_id_ && e.code != code_));
  const bool repeat = pressed_ && !other && now - last_ms_ < repeat_ms_;
  last_ms_ = now;
  if (repeat) return {};
  if (pressed_ && ended) {  // another key, or the same after a gap: the held press's release was lost
    *ended = a;
    ended->kind = KeyAction::RELEASE;
    ended->duration = now - press_ms_;
  }
  pressed_ = true;
  held_ = false;
  press_ms_ = now;
  mode2_ = e.mode2;
  value_ = e.value;
  has_id_ = e.has_id;
  code_ = e.code;
  a = press_();
  a.kind = KeyAction::PRESS;
  return a;
}

// A lost release of a tap also reads as a hold.
KeyAction KeyTracker::tick(uint32_t now) {
  if (!pressed_ || held_ || now - press_ms_ < hold_ms_) return {};
  held_ = true;
  KeyAction a = press_();
  a.kind = KeyAction::HOLD;
  a.duration = now - press_ms_;
  return a;
}

uint32_t KeyTracker::next_deadline(uint32_t now) const {
  if (!pressed_ || held_) return now + 60000;
  return now + uint32_t(std::max<int32_t>(0, int32_t(press_ms_ + hold_ms_ - now)));
}

}  // namespace bust4::roles
