// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// JSON text for the console's responses, query numbers, error codes. Internal to the console module.
#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "bust4/link/frame.h"

namespace bust4::console::json {

// A JSON string literal: quotes, backslashes and control characters escaped, other bytes as they are.
inline std::string q(const std::string &s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += char(c);
    } else if (c < 0x20) {
      char b[8];
      snprintf(b, sizeof b, "\\u%04x", c);
      o += b;
    } else {
      o += char(c);
    }
  }
  return o + "\"";
}
inline std::string q(const char *s) { return s ? q(std::string(s)) : "null"; }
inline std::string num(uint64_t v) { return std::to_string(v); }
inline const char *b(bool v) { return v ? "true" : "false"; }
inline std::string addr(link::Addr a) {
  char t[8];
  snprintf(t, sizeof t, "%02X%02X", a.a, a.e);
  return q(t);
}

// A node's address as the API writes it (addr): four hex digits.
inline bool parse_addr(const std::string &s, link::Addr &a) {
  auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  if (s.size() != 4 || std::any_of(s.begin(), s.end(), [&](char c) { return hex(c) < 0; })) return false;
  a = {uint8_t(hex(s[0]) << 4 | hex(s[1])), uint8_t(hex(s[2]) << 4 | hex(s[3]))};
  return true;
}

// Decimal, at most max; false on anything else.
inline bool parse_uint(const std::string &s, uint32_t max, uint32_t &out) {
  if (s.empty() || s.size() > 10 || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; }))
    return false;
  const unsigned long long v = strtoull(s.c_str(), nullptr, 10);
  if (v > max) return false;
  out = uint32_t(v);
  return true;
}

}  // namespace bust4::console::json

namespace bust4::console {
// The code and HTTP status of a transport or console failure (console.cpp); anything else is other, other_status.
const char *err_code(const char *e, int &status, const char *other = "refused", int other_status = 403);
}  // namespace bust4::console
