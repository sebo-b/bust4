// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/transport/blocking.h"
#include <algorithm>

namespace bust4::transport {

void Blocking::run_step(uint32_t wait_ms, const std::function<void(uint32_t)> &before_tx) {
  uint32_t wait;
  {
    std::lock_guard<std::mutex> l(mu_);
    const uint32_t now = port_.now();
    wait = std::min({wait_ms, bus_.next_deadline(now) - now, MAX_READ_MS});
  }
  uint8_t b[128];
  const int n = port_.read(b, sizeof b, wait);
  Bytes f;
  {
    std::lock_guard<std::mutex> l(mu_);
    const uint32_t now = port_.now();
    if (n > 0) bus_.feed(b, size_t(n), now);
    else bus_.tick(now);
    if (before_tx) before_tx(now);
    if (!bus_.poll_tx(now, f)) return;
    writing_ = true;  // from here reset() waits for us
  }
  port_.write(f.data(), f.size());
  std::lock_guard<std::mutex> l(mu_);
  writing_ = false;
  // The frame did leave: the bus learns it before any reset that waited, so the gap after it holds.
  bus_.sent(port_.now());
  cv_.notify_all();  // a reset() may be waiting
}

Result Blocking::run(Request r, const Policy &p) {
  bool done = false;
  Result out;
  std::unique_lock<std::mutex> l(mu_);
  // The callback runs inside a Bus call, so under mu_.
  bus_.submit(
      std::move(r), p,
      [&](const Result &x) {
        if (x.event != Result::DONE && x.event != Result::FAILED) return;
        out = x;
        done = true;
        cv_.notify_all();
      },
      port_.now());
  cv_.wait(l, [&] { return done; });
  return out;
}

const char *Blocking::send(const Bytes &frame, const Policy &p) { return run(Request::send(frame), p).error; }

Result Blocking::xact(const Bytes &frame, const Match &m, const Policy &p, uint32_t wait_ms, int retries, bool collect) {
  return run(Request::exchange(frame, m, wait_ms, retries, collect), p);
}

Result Blocking::read(Addr to, uint8_t dev, uint8_t reg, const Policy &p, uint8_t op, Bytes data, size_t echo) {
  return run(Request::read(to, dev, reg, op, std::move(data), echo), p);
}

Result Blocking::write(Addr to, uint8_t dev, uint8_t reg, Bytes value, const Policy &p) {
  return run(Request::write(to, dev, reg, std::move(value)), p);
}

void Blocking::reset() {
  std::unique_lock<std::mutex> l(mu_);
  cv_.wait(l, [&] { return !writing_; });
  bus_.reset(port_.now());
}

Counters Blocking::counters() {
  std::lock_guard<std::mutex> l(mu_);
  return bus_.counters();
}

}  // namespace bust4::transport
