// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// Radio receiver client (spec chapter 6): remote memory, learn mode, memory erase, configuration word and PIN.
// Single-threaded on a Bus; every operation reports through its callback, one operation at a time, in order, so edits
// of the configuration word never overlap. That holds per client only: use one OxiClient per receiver.
// Destroying the client withdraws its request on the bus; do not destroy it from inside one of its own callbacks.
#include <functional>
#include <vector>
#include "bust4/proto/dep.h"
#include "bust4/proto/records.h"
#include "bust4/roles/ops.h"

namespace bust4::roles {

using link::Addr;
using link::Bytes;

// Slots read on the tested receiver: 0-1023. Other models' counts are UNKNOWN (spec 6.3).
constexpr int SLOT_COUNT = 1024;
constexpr uint16_t FIRST_FREE = 0xFFFF;  // as a write target (spec 6.3)
// A remote list ends after this many empty slots in a row: deleted and zeroed slots leave gaps (spec 6.3, 9.5).
constexpr int LIST_EMPTY_RUN = 8;

// set_enabled, erase, edit: the slot no longer holds the remote the caller named.
extern const char *const CHANGED;
// store_empty: the slot holds a record now.
extern const char *const NOT_EMPTY;
// erase_memory: a value spec 6.12 does not give; nothing was sent.
extern const char *const BAD_ERASE;
// erase_memory: slot 0 still held a record when the wait ended.
extern const char *const NOT_ERASED;

// 0A/20 (spec 6.12): 01 the stored remotes, 02 the remotes and the keys, FF everything. 00 erases nothing and is not
// sent either.
inline bool erase_value_ok(uint8_t v) { return v == 0x01 || v == 0x02 || v == 0xFF; }
// How long after the SET slot 0 is first read: about 5 s after 01, about 7.5 s after FF (spec 6.12), and 02 as FF.
inline uint32_t erase_wait_ms(uint8_t v) { return v == 0x01 ? 5000 : 7500; }

// What read_config reads: the word alone, or the word, the PIN, the radio code configuration and whether the keys and
// certificates are set.
enum class ConfigRead : uint8_t { WORD, WORD_PIN };
// A key or certificate (spec 6.5) as read_config reports it: whether it is set, never its value.
enum class KeyState : uint8_t { UNKNOWN, UNSET, SET };
// unset as spec 6.5 gives it: every byte FF for a certificate entry (31) and the Altera key (32), 0000 for the keys
// 33-35. A value read is never kept: only this.
KeyState key_state(uint8_t reg, const uint8_t *v, size_t n);

struct Slot {
  const char *error{nullptr};  // no reply, or REFUSED (then status says why)
  int n{0};
  uint8_t status{0};
  Bytes record;   // 8 or 10 bytes
  bool empty{false};
  bool known_layout{false};  // an 8- or 10-byte record (spec 6.3), parsed into remote
  proto::Remote remote;
};
struct SlotScan {
  const char *error{nullptr};
  int read{0}, unread{0};  // unread: no reply, a refusal or a short record
  int stopped_at{-1};      // the receiver stopped answering: 5 slots in a row without a reply
  int last{-1};            // the last slot asked for
};
struct Written {
  const char *error{nullptr};  // NO_ACK: sent, outcome unknown
  bool sent{false};  // the SET went out: whatever the error, the receiver may have taken it
  bool acked{false};
  uint8_t status{0};
  int slot{-1};         // store: where the record is, when known (also after a refusal, read back)
  bool changed{false};  // set_enabled: a write was needed
  Bytes record;         // set_enabled: the record as written
  // A refused write (status not 00) is read back, as a refusal is no proof nothing changed (spec 4.3), and so is an
  // erase or enable that went out (acknowledged or not: an ACK is no proof it applied): the slot as it reads now, when
  // read_back.
  bool read_back{false};
  Bytes after;
};
struct Erased {
  // BAD_ERASE (nothing sent), NOT_ERASED, or the reply's or a read's error. The reply proves nothing either way
  // (spec 6.12): slot 0 is read whatever it was, and an empty slot 0 clears it.
  const char *error{nullptr};
  bool sent{false};  // the SET went out: the receiver may be erasing, whatever the error
  bool acked{false};
  uint8_t status{0};
  int checks{0};      // slot 0 reads so far
  bool empty{false};  // slot 0 read empty: the erase is complete (spec 6.12)
};
struct LearnEnd {
  const char *error{nullptr};
  bool stopped{false};  // learn mode was switched off (SET 00 acknowledged with status 00)
  bool armed{false};    // a SET 64 went out: unless stopped, the receiver may still be in learn mode
};
struct Config {
  const char *error{nullptr};  // of 0A/40; the reads after it are filled where they succeed
  uint16_t word{0xFFFF};
  bool active(int bit) const { return !(word & (1u << bit)); }  // active low (spec 6.6)
  bool has_pin{false};
  uint32_t pin{0};  // big-endian on the wire (spec 6.5)
  // WORD_PIN, where the policy allows those GETs: the certificates 0A/31 by index (a reply of 16 bytes: four entries,
  // index 0 factory-set; another length: index 0 for the whole reply) and the keys 0A/32-35 (spec 6.5)
  KeyState certs[4]{};
  KeyState keys[4]{};  // 32, 33, 34, 35
  int coding{-1};      // 0A/41 (spec 6.13), -1 not read
};
struct ConfigWritten {
  const char *error{nullptr};
  bool sent{false};  // the SET went out
  bool acked{false};
  uint8_t status{0};
  uint16_t word{0xFFFF};  // the word written
  bool match{false};      // read back equal
  int observed{-1};       // the word read back, whether it matched or not; -1 when none was read (spec 6.6)
};
struct PinWritten {
  // the step that failed; earlier steps stay done, nothing is rolled back. A refused write is read back (spec 4.3):
  // pin_written / flag_written say what the receiver took all the same.
  const char *error{nullptr};
  bool clear{false};            // PIN 0: management off first, then the PIN
  bool pin_written{false}, flag_written{false}, verified{false};
  bool sent{false};  // a SET went out
  uint16_t word{0xFFFF};
};

// Lives as long as its owner's use of the receiver (the firmware run): destroying it withdraws its requests but does not
// end a learn session already armed: no SET 0A/26 00 goes out (spec 6.4).
class OxiClient {
 public:
  // policy: what the owner allows: SETs of 0A/20, 25, 26, 40, 10 and GETs of the SECRET 0A/10, 31-35. reads: the policy
  // of every other read, read_only() or one that wraps it (an owner that may have to stop all traffic at once).
  OxiClient(transport::Bus &bus, Addr receiver, const transport::Policy &policy,
            const transport::Policy &reads = read_only());

  // GET 0A/25 <n hi> <n lo>; the reply repeats the slot number (spec 6.3).
  OpId read_slot(int n, std::function<void(const Slot &)> done, uint32_t now);
  // from..to in order, each slot to progress; stops after 5 slots in a row without a reply, and with empty_run after
  // that many slots in a row read empty or holding no 8- or 10-byte record (a slot not read does not count either way).
  OpId read_slots(int from, int to, std::function<void(const Slot &)> progress, std::function<void(const SlotScan &)> done,
                  uint32_t now, int empty_run = 0);
  // SET 0A/25 <slot> <record>. A numbered slot is read back. FIRST_FREE lets the receiver choose (spec 6.3); a Mode I
  // record can then replace the remote's other slots (spec 9.5).
  OpId store(const Bytes &record, uint16_t slot, std::function<void(const Written &)> done, uint32_t now);
  // The slot read again, then FF x its record's length, 8 or 10 (spec 6.3). serial: the remote the caller means; the
  // write happens only if the record read holds it (its top bit, the disable bit, ignored), else CHANGED. -1: the
  // caller names a slot, not a remote (a slot number given as such). An empty slot is not written.
  OpId erase(int n, int32_t serial, std::function<void(const Written &)> done, uint32_t now);
  // A fresh read (the counter moves with every press), the disable bit set or cleared, the record written back
  // (spec 9.5). No write when it already matches, or when the record's layout is not an 8- or 10-byte one. serial as
  // for erase.
  OpId set_enabled(int n, int32_t serial, bool on, std::function<void(const Written &)> done, uint32_t now);
  // A numbered slot that reads empty now: read first, then the record written only if the slot is empty and its record
  // length is the record's, then read back (spec 6.3). Else nothing is written.
  OpId store_empty(int n, const Bytes &record, std::function<void(const Written &)> done, uint32_t now);
  // A fresh read, then key, command and counter changed in the record as read (its other bits kept, the disable bit
  // too), written and read back (spec 6.3, 9.5). serial as for erase. Nothing written when nothing changes, or when
  // key and command are no pair the spec defines (remote_record).
  OpId edit(int n, int32_t serial, uint8_t key, uint8_t cmd, uint16_t counter, std::function<void(const Written &)> done,
            uint32_t now);
  // 0A/20 (spec 6.12): one SET of what (erase_value_ok, else BAD_ERASE and nothing sent), then, whatever the reply,
  // slot 0 read after erase_wait_ms and every 500 ms until it reads empty, for at most 20 s after the first read
  // (NOT_ERASED). progress gets the state after the SET and after each read. Cancel ends the wait; a SET that went out
  // is not undone. A slot 0 already empty before the erase also reads empty: the spec gives no other sign.
  OpId erase_memory(uint8_t what, std::function<void(const Erased &)> progress, std::function<void(const Erased &)> done,
                    uint32_t now);
  // Learn mode (spec 6.4): SET 0A/26 64, repeated every 10 s, for duration_ms; each report goes to on_report. Cancel
  // ends it early. Reports count only between the first acknowledged arm and the start of the end (time up, cancel).
  // It ends with SET 00, tried up to 3 times; LearnEnd says whether it got through. An arm not yet sent
  // when the session ends is withdrawn; one never sent at all needs no SET 00. With no sequence numbers (spec 4.2), a
  // late acknowledgement of an arm can be taken for the acknowledgement of a SET 00.
  OpId learn(uint32_t duration_ms, std::function<void(const proto::LearnReport &)> on_report,
             std::function<void(const LearnEnd &)> done, uint32_t now);
  // 0A/40 (spec 6.6), then with WORD_PIN the PIN 0A/10 (spec 6.5) where the policy allows that GET, 0A/41 (spec 6.13),
  // and where the policy allows them, 0A/31-35 reduced to KeyState as they come in (spec 6.5).
  OpId read_config(std::function<void(const Config &)> done, uint32_t now, ConfigRead what);
  // Read, change one bit, write, read back. Bit 8 only through set_pin; only bits the spec names. A word that is not
  // exactly 2 bytes (spec 6.6) is no base for a write: nothing is sent.
  OpId set_config_bit(int bit, bool active, std::function<void(const ConfigWritten &)> done, uint32_t now);
  // PIN (spec 6.5): 0A/10 big-endian and bit 8 of 0A/40 (PIN management, spec 6.6) cleared, or for PIN 0 bit 8
  // set and the PIN cleared; then both read back. Ordered so that a failure part way never leaves PIN management on
  // without the PIN asked for: a set stores the PIN first, a clear turns management off first, and the first write must
  // read back as written before the second goes out. A set PIN locks out the receiver's button and tools (spec 6.5):
  // any change needs confirmed.
  OpId set_pin(uint32_t pin, bool confirmed, std::function<void(const PinWritten &)> done, uint32_t now);
  void cancel(OpId id);

  // Feed every frame the bus taps: learn reports from the receiver arrive this way.
  void tap(char dir, const uint8_t *f, size_t n, uint32_t now);
  void tick(uint32_t now);
  uint32_t next_deadline(uint32_t now) const;

  Addr receiver() const { return rx_; }
  // No operation running or waiting.
  bool idle() const { return ops_.idle(); }

 private:
  struct Learn;
  struct EraseWait;
  void erase_step_(uint32_t now);
  void slot_(int n, std::function<void(const Slot &)> cb);
  // Read slot n; build fills the record to write from the slot read, or says why there is none; written unless it is
  // the record read, then read back.
  OpId rewrite_(int n, std::function<const char *(const Slot &, Bytes &)> build, std::function<void(const Written &)> done,
                uint32_t now);
  void readback_(int n, Written w, std::function<bool(const Slot &)> applied, std::function<void(const Written &)> finish);
  void write_(const Bytes &value, uint8_t reg, std::function<void(const transport::Result &, bool sent)> cb);
  void get_(uint8_t reg, const transport::Policy &p, std::function<void(const transport::Result &)> cb);
  void learn_step_(uint32_t now);
  void learn_stop_(int tries);

  transport::Bus &bus_;
  Addr rx_;
  const transport::Policy &policy_, &reads_;
  Ops ops_;
  std::shared_ptr<Learn> learn_;  // the running learn session
  std::shared_ptr<EraseWait> erase_;  // the running erase, waiting for slot 0 to read empty
};

// The 8-byte record (spec 6.3) of a remote: serial (24 bit), key 0 (Mode I, the whole remote) with command 0, or key 1,
// 2 or 4 (channel 1, 2, 3 in Mode II) with command 1-15 (spec 6.7), the rolling counter. Empty when the fields are no
// record the spec defines, or the record would read as an empty slot.
Bytes remote_record(uint32_t serial, uint8_t key, uint16_t counter, uint8_t cmd);

// The record to store for a learn report (spec 6.3, 6.4): Mode I (cmd 0) for the whole remote, or the reported key in
// Mode II with command number cmd (spec 6.7). Empty when Mode II and the reported key is not a single channel 1, 2 or 4
// (spec 6.3): no record the spec defines.
Bytes record_from_learn(const proto::LearnReport &r, uint8_t cmd);

}  // namespace bust4::roles
