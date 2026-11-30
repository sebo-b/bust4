// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// BusT4 frame codec, addresses and deframer (spec chapter 2). Header-only, no allocation in the deframer.
//   [break] 55 SIZE | TO.adr TO.ept FROM.adr FROM.ept PROTO MSGLEN CRC1 | MSG[n] CRC2 | SIZE
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace bust4::link {

using Bytes = std::vector<uint8_t>;
constexpr size_t MAX_FRAME = 66;
constexpr uint8_t DEP = 0x01, DMP = 0x08;  // PROTO, spec 2.2

struct Addr {
  uint8_t a{0}, e{0};
  bool operator==(const Addr &o) const { return a == o.a && e == o.e; }
  // Endpoints match ignoring bit 7, the tool flag (spec 2.3).
  bool same_node(const Addr &o) const { return a == o.a && (e & 0x7F) == (o.e & 0x7F); }
};
constexpr Addr ME{0x50, 0x90}, BROADCAST{0xFF, 0xFF};

inline uint8_t xr(const uint8_t *b, size_t n) {
  uint8_t x = 0;
  for (size_t i = 0; i < n; i++) x ^= b[i];
  return x;
}

inline std::string hex(const uint8_t *b, size_t n, const char *sep = " ") {
  std::string s;
  char t[3];
  for (size_t i = 0; i < n; i++) {
    snprintf(t, sizeof t, "%02X", b[i]);
    if (i) s += sep;
    s += t;
  }
  return s;
}
inline std::string hex(const Bytes &b, const char *sep = " ") { return hex(b.data(), b.size(), sep); }

// Any separators allowed. False on a bad digit or an odd count.
inline bool unhex(const std::string &in, Bytes &out) {
  out.clear();
  int hi = -1;
  for (char c : in) {
    int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (v < 0) {
      if (c == ' ' || c == ':' || c == ',' || c == '-' || c == '+' || c == '\t' || c == '\r') continue;
      return false;
    }
    if (hi < 0) hi = v;
    else { out.push_back(uint8_t(hi << 4 | v)); hi = -1; }
  }
  return hi < 0;
}

// Writes the frame into out and returns its length, or 0 (and writes nothing) if it does not fit in cap or is longer
// than MAX_FRAME.
inline size_t encode(uint8_t *out, size_t cap, Addr to, Addr from, uint8_t proto, const uint8_t *msg, size_t n) {
  if (n > MAX_FRAME - 11 || n + 11 > cap) return 0;  // n first: n + 11 must not wrap
  const size_t len = n + 11;
  const uint8_t head[] = {0x55, uint8_t(n + 8), to.a, to.e, from.a, from.e, proto, uint8_t(n + 1)};
  memcpy(out, head, sizeof head);
  out[8] = xr(out + 2, 6);
  if (n) memcpy(out + 9, msg, n);
  out[9 + n] = xr(msg, n);
  out[10 + n] = out[1];
  return len;
}

inline Bytes make_frame(Addr to, Addr from, uint8_t proto, const Bytes &msg) {
  Bytes f(msg.size() + 11);
  f.resize(encode(f.data(), f.size(), to, from, proto, msg.data(), msg.size()));
  return f;
}

inline bool frame_ok(const uint8_t *f, size_t len) {
  return len >= 11 && len <= MAX_FRAME && f[0] == 0x55 && len == size_t(f[1]) + 3 && f[len - 1] == f[1] &&
         f[7] == f[1] - 7 && xr(f + 2, 6) == f[8] && xr(f + 9, len - 11) == f[len - 2];
}

// Header fields of a valid frame.
struct View {
  const uint8_t *f;
  size_t len;
  Addr to() const { return {f[2], f[3]}; }
  Addr from() const { return {f[4], f[5]}; }
  uint8_t proto() const { return f[6]; }  // DEP or DMP; any other value is a frame spec 2.2 does not define
  const uint8_t *msg() const { return f + 9; }
  size_t msg_len() const { return len - 11; }
};

// Splits a byte stream into frames. Breaks arrive as 00 bytes; they are not reported.
// on_frame(const uint8_t *f, size_t len); on_junk(const char *why, const uint8_t *b, size_t len), why is one of
// "junk", "bad length", "short" (incomplete after 50 ms of quiet), "bad" (checksum or layout).
class Deframer {
 public:
  static constexpr size_t CAP = 512;

  template<typename OnFrame, typename OnJunk> void feed(const uint8_t *b, size_t n, uint32_t now, OnFrame on_frame, OnJunk on_junk) {
    // A fragment left from an earlier feed is stale if the line was quiet for over 50 ms: time it out before the new
    // bytes can be read as its continuation.
    if (n && len_ && now - last_ > 50) parse_(now, on_frame, on_junk);
    if (n) last_ = now;
    // Fed in chunks that fit; parsing leaves less than one frame behind, so the buffer never overflows.
    do {  // at least once: a call with no bytes still times out a short frame
      size_t c = n < CAP - len_ ? n : CAP - len_;
      if (c) memcpy(buf_.data() + len_, b, c);
      len_ += c;
      b += c;
      n -= c;
      parse_(now, on_frame, on_junk);
    } while (n);
  }

 private:
  template<typename OnFrame, typename OnJunk> void parse_(uint32_t now, OnFrame &on_frame, OnJunk &on_junk) {
    while (true) {
      size_t s = 0;
      while (s < len_ && buf_[s] != 0x55) s++;
      bool real = false;
      for (size_t i = 0; i < s; i++) real |= buf_[i] != 0;
      if (real) on_junk("junk", buf_.data(), s);
      drop_(s);
      if (len_ < 2) return;
      size_t len = size_t(buf_[1]) + 3;
      if (len < 11 || len > MAX_FRAME) {
        on_junk("bad length", buf_.data(), 2);
        drop_(1);
        continue;
      }
      if (len_ < len) {
        if (now - last_ <= 50) return;  // still arriving
        on_junk("short", buf_.data(), len_);
        drop_(1);
        continue;
      }
      if (!frame_ok(buf_.data(), len)) {
        // seen on the real CU: a truncated reply followed by a good copy, so rescan from the next byte
        on_junk("bad", buf_.data(), len);
        drop_(1);
        continue;
      }
      on_frame(buf_.data(), len);
      drop_(len);
    }
  }
  void drop_(size_t k) {
    memmove(buf_.data(), buf_.data() + k, len_ - k);
    len_ -= k;
  }

  std::array<uint8_t, CAP> buf_{};
  size_t len_{0};
  uint32_t last_{0};
};

}  // namespace bust4::link
