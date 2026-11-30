// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Blocking adapter over a Bus for task-based hosts: one I/O task calls run_step() in a loop, other threads call
// send/xact/read/write and wait for the outcome. Every Bus call happens under one mutex.
#include <condition_variable>
#include <functional>
#include <mutex>
#include "bust4/transport/bus.h"

namespace bust4::transport {

// The wire, owned by the host. now() is called from every thread that uses the adapter.
class Port {
 public:
  virtual ~Port() = default;
  // Received bytes (breaks as 00), waiting up to wait_ms for the first one. 0 if none.
  virtual int read(uint8_t *b, size_t max, uint32_t wait_ms) = 0;
  // Break, then the frame; returns once the last byte has left.
  virtual void write(const uint8_t *f, size_t n) = 0;
  virtual uint32_t now() = 0;
};

class Blocking {
 public:
  Blocking(Bus &bus, Port &port) : bus_(bus), port_(port) {}
  // The I/O task: waits for bytes, feeds them, transmits what is due. The read waits at most wait_ms, the time to the
  // bus's next deadline, and MAX_READ_MS: a Stop submitted meanwhile goes out at most that much later.
  static constexpr uint32_t MAX_READ_MS = 5;
  // before_tx, if set, runs on the I/O task right before the bus picks the next frame, under the adapter's lock: it may
  // call the Bus directly (a Stop submitted there goes out first), never this adapter.
  void run_step(uint32_t wait_ms, const std::function<void(uint32_t now)> &before_tx = nullptr);
  // Other threads. Each returns once the request is DONE or FAILED, which needs run_step() to keep running.
  Result run(Request r, const Policy &p);
  const char *send(const Bytes &frame, const Policy &p);  // nullptr once sent
  Result xact(const Bytes &frame, const Match &m, const Policy &p, uint32_t wait_ms = REPLY_MS, int retries = 0,
              bool collect = false);
  Result read(Addr to, uint8_t dev, uint8_t reg, const Policy &p, uint8_t op = proto::OP_GET, Bytes data = {},
              size_t echo = 0);
  Result write(Addr to, uint8_t dev, uint8_t reg, Bytes value, const Policy &p);
  // Fails everything pending. Returns only after a frame being written has left; no frame chosen before it is
  // written after it.
  void reset();
  Counters counters();

 private:
  Bus &bus_;
  Port &port_;
  std::mutex mu_;
  std::condition_variable cv_;
  bool writing_{false};  // the I/O task holds a frame it has not finished writing
};

}  // namespace bust4::transport
