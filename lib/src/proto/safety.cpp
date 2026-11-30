// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/proto/safety.h"
#include <cstring>
#include "bust4/proto/dmp.h"
#include "bust4/proto/names.h"

namespace bust4::proto {

static constexpr uint8_t STOP_MSG[] = {0x01, 0x82, 0x02, 0x64};  // tool sender, run command, Stop, validity 64

bool is_stop(const uint8_t *f, size_t n) {
  if (!link::frame_ok(f, n)) return false;
  View v{f, n};
  return v.proto() == link::DEP && v.msg_len() == sizeof STOP_MSG && !memcmp(v.msg(), STOP_MSG, sizeof STOP_MSG);
}

const char *never_send(const uint8_t *f, size_t n, bool lift_protected) {
  if (!n || n > link::MAX_FRAME) return "bad frame length";
  if (f[0] == 0xF0) return "bootloader frame: never sent (spec 10)";
  if (!link::frame_ok(f, n)) return "not a valid frame";
  View v{f, n};
  if ((f[6] & 0x0F) != link::DMP) return nullptr;  // dmp_like, with the length checked below
  if (v.msg_len() < 5) return "DMP message shorter than 5 bytes";
  // spec 4.2: a request's fifth byte is the length of the data that follows
  if (is_request(v) && status(v) != data_len(v)) return "DMP request length byte does not match its data";
  if (dev(v) == 0x00 && reg(v) == 0xF0) return "00/F0 reboots the CU into its bootloader: never sent";
  if (lift_protected) return nullptr;
  // spec 5.2: on current HO7124 firmware a SET does not set the closed position, it wipes the learned open limit.
  if (dev(v) == 0x04 && reg(v) == 0x13 && (op(v) & F_SET)) return "04/13 SET wipes the learned open limit: never sent";
  // spec 5.2: on older HO7124 firmware a SET overwrites the live position reference. No tool has a reason to.
  if (dev(v) == 0x04 && reg(v) == 0x11 && (op(v) & F_SET)) return "04/11 SET overwrites the live position: never sent";
  return nullptr;
}

namespace {
struct Row {
  uint8_t dev, reg, flags;
};
// Tool policy, not protocol fact: each entry says which spec section motivates it.
const Row HAND[] = {
    {0x00, 0x01, DANGER},      // 5.1: device address; a SET moves the device to another address
    {0x00, 0x02, DANGER},      // 5.1: device endpoint, as 01
    {0x00, 0x10, NO_SWEEP},    // 4.6: menu, paged and needs a data byte
    {0x00, 0x13, SECRET},      // 5.1: installer password
    {0x00, 0x14, SECRET},      // 5.1: user password
    {0x00, 0xF0, NEVER_READ},  // 10.1: bootloader entry
    {0x04, 0x01, VOLATILE},    // 8.1: automation status
    {0x04, 0x04, DANGER},      // B.3, not in 5.2: modular board version; Appendix B entries "may not be safe to send"
    {0x04, 0x05, NEVER_READ},  // 5.2: search devices, trigger
    {0x04, 0x0A, NEVER_READ},  // 5.2, 9.1: search BlueBus devices, trigger
    {0x04, 0x0B, NEVER_READ},  // 5.2, 9.1: search positions, trigger, the gate moves
    {0x04, 0x0C, NEVER_READ},  // 5.2, 9.1: delete parameters
    {0x04, 0x0F, DANGER},      // 5.2: go to position, a SET commands a position
    {0x04, 0x11, VOLATILE},    // 5.2: current position
    {0x04, 0x27, DANGER | NEVER_READ},  // B.3, not in 5.2: delete intermediate deceleration, possible trigger
    {0x04, 0x2F, DANGER | NEVER_READ},  // B.3, not in 5.2: reset encoder, possible trigger
    {0x04, 0x3F, DANGER | NEVER_READ},  // B.3, not in 5.2: delete maps, possible trigger
    {0x04, 0xB2, VOLATILE},    // 5.2: maintenance counter
    {0x04, 0xB3, VOLATILE},    // 5.2: total manoeuvre counter
    {0x04, 0xB4, DANGER | NEVER_READ},  // 5.2: delete maintenance counter, trigger
    {0x04, 0xD0, VOLATILE},    // 8.3: BlueBus device diagnostics
    {0x04, 0xD1, VOLATILE},    // 8.4: input/output diagnostics
    {0x04, 0xD2, VOLATILE},    // 8.5: hardware diagnostics
    {0x04, 0xDA, VOLATILE},    // 8.2: manoeuvre log
    {0x04, 0xDE, VOLATILE},    // 5.2: self-test result; a SET starts the test
    {0x04, 0xF0, NEVER_READ},  // 5.2: menu heading, holds no value
    {0x0A, 0x09, NEVER_READ},  // B.4, not in 6.2: send command to output, possibly newer receivers
    {0x0A, 0x10, DANGER | SECRET},      // 6.5: PIN
    {0x0A, 0x20, NEVER_READ},  // 6.2: delete memory
    {0x0A, 0x25, NO_SWEEP},    // 6.3: needs the slot number; slots are read one by one
    {0x0A, 0x26, NEVER_READ},  // 6.4: learn mode
    {0x0A, 0x30, NEVER_READ},  // B.4, not in 6.2: memory access
    {0x0A, 0x31, SECRET | NEVER_SHOWN},  // 6.5: certificates
    {0x0A, 0x32, SECRET | NEVER_SHOWN},  // 6.5: Altera key
    {0x0A, 0x33, SECRET | NEVER_SHOWN},  // 6.5: distributor key
    {0x0A, 0x34, SECRET | NEVER_SHOWN},  // 6.5: installer key
    {0x0A, 0x35, SECRET | NEVER_SHOWN},  // 6.5: installation key
    {0x0A, 0x50, NEVER_READ},  // 6.2: send radio code
    {0x0A, 0x51, NEVER_READ},  // 6.2: purpose unknown, listed next to 50
    {0x0A, 0x6F, NEVER_READ},  // B.4, not in 6.2: session challenge
    {0x11, 0x08, NEVER_READ},  // 5.3: reset counters, trigger
};
}  // namespace

uint8_t reg_flags(uint8_t dev, uint8_t reg) {
  uint8_t f = detail::spec_danger(dev, reg) ? DANGER : 0;
  for (const auto &r : HAND)
    if (r.dev == dev && r.reg == reg) f |= r.flags;
  return f;
}

}  // namespace bust4::proto
