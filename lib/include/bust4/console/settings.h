// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// The settings of a console that owns the device's network (gate_console manage_network): the access point's
// password, whether the access point comes up by itself on network loss (fallback), the LAN login, the device's UI
// language, and whether a network was ever joined. Their rules live here so every host applies the same ones; where
// they are stored, and what applying them means (the Wi-Fi driver), is the host's (Net).
//
// Rules:
// - The access point password: 8-63 printable ASCII characters (a WPA2 passphrase). The YAML's is the default.
// - Fallback can be on only while the access point password differs from the default: a well-known password never
//   comes up by itself on a deployed unit. Setting the default password again turns fallback off.
// - The LAN login: a username of 1-32 bytes without ':' and a password of 1-64 bytes, no control characters. The YAML's
//   login is the initial one. An invalid replacement given to the setter removes the LAN login (fail closed: the
//   console is then served on the access point only) instead of keeping the old one; the console's API checks a
//   replacement first and refuses an invalid one with the old login kept.
// - A record that is missing, of another version or with any field out of these rules is the first boot: defaults.
//
// Thread-safe: every call takes the object's lock; the getters return copies.
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace bust4::console {

namespace rules {
bool ssid_ok(std::string_view s);         // 1-32 bytes, no NUL
bool psk_ok(std::string_view s);          // "" (an open network), 8-63 printable ASCII, or 64 hex digits
bool ap_password_ok(std::string_view s);  // 8-63 printable ASCII
bool login_ok(std::string_view user, std::string_view password);
}  // namespace rules

// The access point rules a host's loop applies (pure, so the host tests check them).
namespace ap {
// The access point is wanted now: the first-boot window, the temporary one (a button), or no network saved, where it
// is the only way in, except on a unit that joined a network before and still has the default password: a well-known
// password never comes up by itself on a deployed unit, only the button opens it then.
inline bool wanted(bool setup_window, bool temp_window, bool has_sta, bool joined, bool ap_default) {
  return setup_window || temp_window || (!has_sta && !(joined && ap_default));
}
// A network being tried (saved only once it joins): WAIT for it; KEEP (save) it once connected to it for a while
// (past the old link); RESTORE the previous network if it has not connected by then (a typo must not leave the unit
// off every network, and no access point opens by itself for it).
enum class Rejoin { WAIT, KEEP, RESTORE };
inline constexpr uint32_t REJOIN_SETTLE_MS = 5000;
inline constexpr uint32_t REJOIN_MS = 60000;
inline Rejoin rejoin(bool connected, uint32_t since_ms) {
  if (connected && since_ms >= REJOIN_SETTLE_MS) return Rejoin::KEEP;
  return since_ms >= REJOIN_MS ? Rejoin::RESTORE : Rejoin::WAIT;
}
// The first network joined is marked now: connected, not joined before, and no network being tried (one being tried
// is saved first, at KEEP, so joined never reaches flash ahead of the network it joined).
inline bool mark_joined(bool connected, bool trying, bool joined) { return connected && !trying && !joined; }
}  // namespace ap

// What is stored, as is (trivially copyable, every text NUL-terminated).
struct Record {
  static constexpr uint8_t VERSION = 1;
  enum Login : uint8_t { LOGIN_YAML = 0, LOGIN_OWN = 1, LOGIN_OFF = 2 };
  uint8_t version{0};
  uint8_t joined{0};    // a network was joined since the last factory reset
  uint8_t fallback{0};  // the access point comes up by itself when the network is lost
  uint8_t login{LOGIN_YAML};
  char ap_password[64]{};  // "" = the YAML's
  char user[33]{};         // with LOGIN_OWN
  char password[65]{};
  char language[8]{};  // "" = the browser's
};

class Settings {
 public:
  // The YAML's access point password and LAN login (empty: none).
  Settings(std::string ap_default, std::string yaml_user, std::string yaml_password);
  // A record read back from storage: taken when its version and every field are valid (true), else the defaults.
  bool load(const Record &r);
  Record record() const;

  std::string ap_password() const;
  bool ap_default() const;  // the access point password is the YAML's
  bool fallback() const;
  bool joined() const;
  std::string language() const;
  // Copies of the LAN login; false when there is none (the console is then not served on the LAN).
  bool login(std::string &user, std::string &password) const;
  // Counts every change of the LAN login (set or cleared): a host compares it to drop what it knew of the old one.
  uint32_t login_generation() const { return login_gen_.load(); }

  // nullptr when taken, else why not ("args": out of the rules, "ap_default": fallback needs another password).
  const char *set_ap_password(const std::string &password);
  const char *set_fallback(bool on);
  const char *set_login(const std::string &user, const std::string &password);
  void clear_login();
  // "" = the browser's; else one of available.
  const char *set_language(const std::string &lang, const std::vector<std::string> &available);
  void set_joined();

 private:
  bool ap_default_() const;
  mutable std::mutex mu_;
  const std::string ap_default_password_, yaml_user_, yaml_password_;
  Record r_;
  std::atomic<uint32_t> login_gen_{0};
};

}  // namespace bust4::console
