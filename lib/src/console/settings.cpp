// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/console/settings.h"
#include <algorithm>
#include <cstring>

namespace bust4::console {

namespace rules {

static bool printable(std::string_view s) {
  return std::all_of(s.begin(), s.end(), [](char c) { return c >= 0x20 && c <= 0x7E; });
}
// No NUL or other control character; bytes of UTF-8 above 0x7F are fine.
static bool no_control(std::string_view s) {
  return std::all_of(s.begin(), s.end(), [](char c) { return uint8_t(c) >= 0x20 && c != 0x7F; });
}

bool ssid_ok(std::string_view s) { return !s.empty() && s.size() <= 32 && s.find('\0') == std::string_view::npos; }

bool psk_ok(std::string_view s) {
  if (s.empty()) return true;
  if (s.size() == 64)
    return std::all_of(s.begin(), s.end(), [](char c) {
      return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
  return s.size() >= 8 && s.size() <= 63 && printable(s);
}

bool ap_password_ok(std::string_view s) { return s.size() >= 8 && s.size() <= 63 && printable(s); }

bool login_ok(std::string_view user, std::string_view password) {
  return !user.empty() && user.size() <= 32 && no_control(user) && user.find(':') == std::string_view::npos &&
         !password.empty() && password.size() <= 64 && no_control(password);
}

}  // namespace rules

template<size_t N> static std::string_view text(const char (&a)[N]) { return {a, strnlen(a, N)}; }
template<size_t N> static bool terminated(const char (&a)[N]) { return strnlen(a, N) < N; }
template<size_t N> static void put(char (&a)[N], const std::string &s) {
  memset(a, 0, N);
  memcpy(a, s.data(), std::min(s.size(), N - 1));
}

Settings::Settings(std::string ap_default, std::string yaml_user, std::string yaml_password)
    : ap_default_password_(std::move(ap_default)), yaml_user_(std::move(yaml_user)), yaml_password_(std::move(yaml_password)) {
  r_.version = Record::VERSION;
}

bool Settings::load(const Record &r) {
  const bool ok = r.version == Record::VERSION && r.joined <= 1 && r.fallback <= 1 && r.login <= Record::LOGIN_OFF &&
                  terminated(r.ap_password) && terminated(r.user) && terminated(r.password) && terminated(r.language) &&
                  (text(r.ap_password).empty() || rules::ap_password_ok(text(r.ap_password))) &&
                  (r.login != Record::LOGIN_OWN || rules::login_ok(text(r.user), text(r.password)));
  std::lock_guard<std::mutex> l(mu_);
  r_ = ok ? r : Record{};
  r_.version = Record::VERSION;
  // Fallback on with the default password cannot have been stored by these rules: off
  if (ap_default_()) r_.fallback = 0;
  return ok;
}

Record Settings::record() const {
  std::lock_guard<std::mutex> l(mu_);
  return r_;
}

bool Settings::ap_default_() const {
  const auto p = text(r_.ap_password);
  return p.empty() || p == ap_default_password_;
}

std::string Settings::ap_password() const {
  std::lock_guard<std::mutex> l(mu_);
  const auto p = text(r_.ap_password);
  return p.empty() ? ap_default_password_ : std::string(p);
}

bool Settings::ap_default() const {
  std::lock_guard<std::mutex> l(mu_);
  return ap_default_();
}

bool Settings::fallback() const {
  std::lock_guard<std::mutex> l(mu_);
  return r_.fallback;
}

bool Settings::joined() const {
  std::lock_guard<std::mutex> l(mu_);
  return r_.joined;
}

std::string Settings::language() const {
  std::lock_guard<std::mutex> l(mu_);
  return std::string(text(r_.language));
}

bool Settings::login(std::string &user, std::string &password) const {
  std::lock_guard<std::mutex> l(mu_);
  switch (r_.login) {
    case Record::LOGIN_OWN:
      user = text(r_.user);
      password = text(r_.password);
      return true;
    case Record::LOGIN_YAML:
      if (yaml_user_.empty() || yaml_password_.empty()) return false;
      user = yaml_user_;
      password = yaml_password_;
      return true;
    default:
      return false;
  }
}

const char *Settings::set_ap_password(const std::string &password) {
  if (!rules::ap_password_ok(password)) return "args";
  std::lock_guard<std::mutex> l(mu_);
  put(r_.ap_password, password == ap_default_password_ ? std::string() : password);
  if (ap_default_()) r_.fallback = 0;
  return nullptr;
}

const char *Settings::set_fallback(bool on) {
  std::lock_guard<std::mutex> l(mu_);
  if (on && ap_default_()) return "ap_default";
  r_.fallback = on;
  return nullptr;
}

const char *Settings::set_login(const std::string &user, const std::string &password) {
  std::lock_guard<std::mutex> l(mu_);
  login_gen_++;
  if (!rules::login_ok(user, password)) {
    // Fail closed: the old login does not stay valid after a replacement that did not take
    r_.login = Record::LOGIN_OFF;
    put(r_.user, "");
    put(r_.password, "");
    return "args";
  }
  r_.login = Record::LOGIN_OWN;
  put(r_.user, user);
  put(r_.password, password);
  return nullptr;
}

void Settings::clear_login() {
  std::lock_guard<std::mutex> l(mu_);
  login_gen_++;
  r_.login = Record::LOGIN_OFF;
  put(r_.user, "");
  put(r_.password, "");
}

const char *Settings::set_language(const std::string &lang, const std::vector<std::string> &available) {
  if (!lang.empty() && std::find(available.begin(), available.end(), lang) == available.end()) return "args";
  if (lang.size() >= sizeof r_.language) return "args";
  std::lock_guard<std::mutex> l(mu_);
  put(r_.language, lang);
  return nullptr;
}

void Settings::set_joined() {
  std::lock_guard<std::mutex> l(mu_);
  r_.joined = 1;
}

}  // namespace bust4::console
