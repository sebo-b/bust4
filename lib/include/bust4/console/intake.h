// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// The HTTP side's decisions, apart from any server, so both hosts (components/gate_console, tests/console_host) make the
// same ones and the tests check them: which requests the console claims, where a claimed one goes, the cap on requests
// in flight, the login throttle and the Host check. No I/O: the caller passes what it read from the request.
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bust4::console::intake {

inline bool starts_with(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

// Under /console/ (or /console itself).
inline bool console_path(std::string_view path) { return path == "/console" || starts_with(path, "/console/"); }

inline std::string lower(std::string_view s) {
  std::string o(s);
  for (char &c : o)
    if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  return o;
}

// Secrets travel in a POST's form body (application/x-www-form-urlencoded), never in the URL: a server logs URLs. The
// device's server reads such a body, up to its request header limit (1024 bytes), before any handler sees the
// request. Ordinary arguments may come in the query or the same body (Request::arg: the query first).
inline constexpr size_t FORM_MAX = 1024;

// A request's media type: up to its parameters, without spaces around it, in lower case ("" when it has none).
inline std::string media_type(const char *content_type) {
  std::string_view t(content_type == nullptr ? "" : content_type);
  t = t.substr(0, t.find(';'));
  while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.remove_prefix(1);
  while (!t.empty() && (t.back() == ' ' || t.back() == '\t')) t.remove_suffix(1);
  return lower(t);
}

// The device's server reads a POST body with no Content-Type or a form's type (up to its header limit) before it asks
// any handler; a body of any other type it reads for the handler that claimed it, before that handler's answer. So a
// console POST of the first kind is always claimed and answered (refuse_post, the login), with nothing of ours run
// on its body; one of another type is not claimed (the upload aside). content_type: nullptr when the request has none.
inline bool body_read_first(const char *content_type) {
  return content_type == nullptr || media_type(content_type) == "application/x-www-form-urlencoded";
}

// The custom header's value as the request carries it (nullptr: absent): it must be exactly 1.
inline bool header_ok(const char *value) { return value != nullptr && std::string_view(value) == "1"; }

// A POST is taken only with the custom header (a page of another site cannot set it without asking first, which
// nothing here answers), and with no Content-Type and no body, or a form's type and a body of at most FORM_MAX bytes.
inline bool claim_post(bool header, size_t content_length, const char *content_type) {
  if (!header) return false;
  if (content_type == nullptr) return content_length == 0;
  return content_length <= FORM_MAX && media_type(content_type) == "application/x-www-form-urlencoded";
}

// The form body as the server read it is the whole body: the device's server reads it with one receive and pads what
// did not come with NUL bytes, which a urlencoded body never has. Anything else is refused (400 body), so no
// argument is lost from its end without a trace.
inline bool form_whole(std::string_view body, size_t content_length) {
  return body.size() == content_length && body.find('\0') == std::string_view::npos;
}

// Why a claimed POST (body_read_first) is refused before its login is checked, so none of these costs a login try:
// status 0 when it is not. host_ok: the host's Host check passed (true where the build relies on its login).
struct Refusal {
  int status;
  const char *code;
  const char *text;
};
inline Refusal refuse_post(bool header, size_t content_length, const char *content_type, bool host_ok) {
  if (!header) return {403, "header", "a POST needs the header X-Gate-Console: 1"};
  if (!claim_post(header, content_length, content_type))
    return {400, "body", "a POST body is a form (application/x-www-form-urlencoded) of at most 1024 bytes"};
  if (!host_ok) return {403, "host", "the Host header does not name this device"};
  return {0, nullptr, nullptr};
}

// The firmware upload: POST UPLOAD_PATH with the image as the body. Claimed only with the custom header, the raw image
// type (application/octet-stream, no multipart), an announced length and service mode on, which the host decides before
// it reads a byte of the body (with the login and Host checks of any POST); anything else is not claimed.
inline constexpr std::string_view UPLOAD_PATH = "/console/api/ota";
inline bool claim_upload(bool header, size_t content_length, const char *content_type, bool service_on) {
  if (!header || content_length == 0 || content_type == nullptr || !service_on) return false;
  return media_type(content_type) == "application/octet-stream";
}

// The upload's last check, right before the new image is made the boot image: service mode still on, as when it was
// claimed. Off while the image came in: aborted, nothing switched.
inline bool upload_commit(bool service_on) { return service_on; }

// The body of a claimed POST reaches the uploader only on UPLOAD_PATH: /update (and a refused upload) is claimed only
// to be refused, and the server may still hand over the bytes that came with its headers.
inline bool upload_body(std::string_view path) { return path == UPLOAD_PATH; }

// The image's first bytes are an ESP32 app image: the image header's magic 0xE9 and the app descriptor's magic word
// 0xABCD5432 (little-endian) at offset 32, right after the header and the first segment's header (ESP-IDF's image
// format). A factory image (bootloader first) or anything else is refused before the OTA backend starts.
inline bool app_image(const uint8_t *d, size_t n) {
  return d != nullptr && n >= 36 && d[0] == 0xE9 && d[32] == 0x32 && d[33] == 0x54 && d[34] == 0xCD && d[35] == 0xAB;
}

// POST /update (web_server's and captive_portal's uploader): the console owns updates. A standalone host claims it so
// no uploader gets it, and closes its reading side before any body byte, so a slow body cannot hold the server.
inline bool closed_update(bool post, std::string_view path) { return post && path == "/update"; }

enum class Route { HOME, PAGE, API, NOT_FOUND };
// Where a claimed console request goes: /console to /console/, the page, the API, or nowhere.
inline Route route(bool post, std::string_view path) {
  if (path == "/console") return Route::HOME;
  if (path == "/console/") return post ? Route::NOT_FOUND : Route::PAGE;
  if (starts_with(path, "/console/api/") && path.size() > sizeof "/console/api/" - 1) return Route::API;
  return Route::NOT_FOUND;
}

// Requests kept in flight for an answer from another thread (the page and every API request but a Stop), at most max.
class Cap {
 public:
  explicit Cap(int max) : max_(max) {}
  bool begin() {
    if (n_.fetch_add(1) < max_) return true;
    n_--;
    return false;
  }
  void end() { n_--; }
  int in_flight() const { return n_; }

 private:
  const int max_;
  std::atomic<int> n_{0};
};

enum class Admit { STOP, QUEUE, BUSY };
// An API request: a Stop is answered at once, never behind the cap; any other takes a place in it (QUEUE: end() once
// answered) or is refused (BUSY).
inline Admit admit(bool is_stop, Cap &cap) {
  if (is_stop) return Admit::STOP;
  return cap.begin() ? Admit::QUEUE : Admit::BUSY;
}

// Wrong logins in a row, then a lockout of every login on that path for a while. Device-wide, not per client: one
// client sending wrong logins (a stale browser tab too) keeps the others out in LOCK_MS windows. One call per request.
class Throttle {
 public:
  static constexpr int TRIES = 5;
  static constexpr uint32_t LOCK_MS = 30000;
  bool locked(uint32_t now) {
    if (locked_ && now - at_ >= LOCK_MS) locked_ = false;
    return locked_;
  }
  // A wrong login; true when it starts a lockout. key: what identifies the credentials tried (a hash of the
  // Authorization header), 0 unknown: the same wrong credentials again (an open tab that still has an old login and
  // polls) count once, so they cannot keep the lock on, while every new guess counts.
  bool failed(uint32_t now, uint32_t key = 0) {
    if (key != 0 && key == last_key_) return false;
    last_key_ = key;
    if (++failures_ < TRIES) return false;
    failures_ = 0;
    locked_ = true;
    at_ = now;
    return true;
  }
  void ok() {
    failures_ = 0;
    last_key_ = 0;
  }
  // The login changed: earlier failures and a lockout no longer say anything about the new one.
  void reset() {
    ok();
    locked_ = false;
  }

 private:
  uint32_t last_key_{0};
  int failures_{0};
  bool locked_{false};
  uint32_t at_{0};
};

// a.b.c.d, each 0-255 in decimal.
inline bool ipv4_literal(std::string_view h) {
  int parts = 0;
  size_t i = 0;
  while (true) {
    size_t j = i;
    unsigned v = 0;
    while (j < h.size() && j - i < 3 && h[j] >= '0' && h[j] <= '9') v = v * 10 + unsigned(h[j++] - '0');
    if (j == i || v > 255) return false;
    parts++;
    if (j == h.size()) return parts == 4;
    if (h[j] != '.' || parts == 4) return false;
    i = j + 1;
  }
}

// The Host header names this device: <name>.local, one of ips (its own addresses as text), or with any_ipv4 any IPv4
// literal (a name an attacker's DNS answers, DNS rebinding, is never one). Case, a port (1-65535) and a trailing dot
// ignored; an IPv6 literal and a malformed port are refused.
inline bool host_ok(std::string_view header, std::string_view name, const std::vector<std::string> &ips, bool any_ipv4) {
  if (header.empty() || header[0] == '[') return false;
  const size_t colon = header.find(':');
  if (colon != std::string_view::npos) {
    const std::string_view port = header.substr(colon + 1);
    unsigned v = 0;
    for (char c : port) {
      if (c < '0' || c > '9' || v > 6553) return false;
      v = v * 10 + unsigned(c - '0');
    }
    if (port.empty() || v == 0 || v > 65535) return false;
  }
  std::string host = lower(header.substr(0, colon));
  if (!host.empty() && host.back() == '.') host.pop_back();
  if (host.empty()) return false;
  if (host == lower(name) + ".local") return true;
  for (const auto &ip : ips)
    if (!ip.empty() && host == ip) return true;
  return any_ipv4 && ipv4_literal(host);
}

}  // namespace bust4::console::intake
