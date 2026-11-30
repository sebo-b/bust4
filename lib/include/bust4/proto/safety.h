// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// The never-send floor and per-register safety classes. Policy (who may send what) belongs to the caller.
#include <cstddef>
#include <cstdint>

namespace bust4::proto {

// Why this frame must never go out, or nullptr. Two classes (spec 9.1):
// - absolute, lifted by nothing: bootloader frames and 00/F0, invalid frames, and DMP messages shorter than 5 bytes or
//   whose request length byte does not match the data (spec 4.2);
// - protected: 04/13 SET and 04/11 SET, refused unless lift_protected (a policy that lifts the class, transport::Policy).
// Everything else is up to the caller's policy.
const char *never_send(const uint8_t *f, size_t n, bool lift_protected = false);
// What the floor and the Stop's purge take a valid frame for, stricter than View::proto: a PROTO spec 2.2 does not
// define is read by its low nibble, 1 as DEP and 8 as DMP. dmp_set_like: a DMP request with the SET flag, of dev/reg.
inline bool dep_like(const uint8_t *f) { return (f[6] & 0x0F) == 0x01; }
inline bool dmp_like(const uint8_t *f, size_t n) { return (f[6] & 0x0F) == 0x08 && n >= 16; }
inline bool dmp_set_like(const uint8_t *f, size_t n, uint8_t dev, uint8_t reg) {
  return dmp_like(f, n) && (f[11] & 0x80) && (f[11] & 0x20) && f[9] == dev && f[10] == reg;
}
// Exactly the tool's Stop, 01 82 02 64. The same bytes from another sender mean something else: 0A 82 02 is a
// receiver's Mode II command 2.
bool is_stop(const uint8_t *f, size_t n);

enum RegFlag : uint8_t {
  DANGER = 1,      // the spec tags it DANGER: moves the automation, loses configuration or bricks a device
  NEVER_READ = 2,  // a read has side effects or carries nothing (triggers, deletes, learn): never read
  VOLATILE = 4,    // changes without any setting changing: kept apart in dumps so diffs stay clean
  SECRET = 8,      // a password, PIN, key or certificate (spec 5.1, 6.5)
  NO_SWEEP = 16,   // not a plain value (it needs request data): skipped by sweeps and dumps, a normal read is fine
  NEVER_SHOWN = 32,  // a key or certificate (spec 6.5): its value is never decoded, logged, dumped or reported
};
// Sweeps and dumps skip NEVER_READ, SECRET and NO_SWEEP registers. A read the user asks for explicitly may read a SECRET
// one, only through a call made for it (roles::OxiClient::read_config's PIN) and a policy that lists it
// (transport::AllowList's secret_gets); roles::CuClient::read_param never does.
uint8_t reg_flags(uint8_t dev, uint8_t reg);

}  // namespace bust4::proto
