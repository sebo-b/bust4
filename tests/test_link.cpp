// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// link: frame codec and deframer. Run: tests/run.sh
#include <string>
#include <vector>
#include "bust4/link/frame.h"
#include "check.h"

using namespace bust4::link;

static Bytes h(const std::string &s) {
  Bytes b;
  CHECK(unhex(s, b));
  return b;
}

static void codec() {
  // spec 2.2 WHO example, sent from the default tool address
  auto f = make_frame(BROADCAST, ME, DMP, h("00 04 99 00 00"));
  CHECK(hex(f) == "55 0D FF FF 50 90 08 06 CE 00 04 99 00 00 9D 0D");
  CHECK(frame_ok(f.data(), f.size()));
  CHECK(hex(make_frame(BROADCAST, {0x00, 0x70}, DMP, h("00 04 99 00 00"))) == "55 0D FF FF 00 70 08 06 7E 00 04 99 00 00 9D 0D");
  auto bad = f;
  bad[10] ^= 1;
  CHECK(!frame_ok(bad.data(), bad.size()));
  // own capture: a 04/01 reply
  auto r = h("55 11 50 90 00 03 08 0A C1 04 01 19 04 00 05 FF 00 00 E2 11");
  CHECK(frame_ok(r.data(), r.size()));
  View v{r.data(), r.size()};
  CHECK(v.from() == (Addr{0, 3}) && v.to() == ME && v.proto() == DMP && v.msg_len() == 9 && v.msg()[0] == 4);
  CHECK(Addr({0, 0x03}).same_node({0, 0x83}) && !(Addr{0, 0x03} == Addr{0, 0x83}) && !Addr({0, 3}).same_node({1, 3}));
  Bytes x;
  CHECK(!unhex("5", x) && !unhex("5g", x) && unhex("55:0d-ff", x) && x.size() == 3);

  // encode: exact fit, and too small writes nothing past cap
  const uint8_t msg[] = {0x00, 0x04, 0x99, 0x00, 0x00};
  uint8_t out[32];
  memset(out, 0xEE, sizeof out);
  CHECK(encode(out, 16, BROADCAST, ME, DMP, msg, sizeof msg) == 16 && Bytes(out, out + 16) == f && out[16] == 0xEE);
  memset(out, 0xEE, sizeof out);
  CHECK(encode(out, 15, BROADCAST, ME, DMP, msg, sizeof msg) == 0);
  for (uint8_t b : out) CHECK(b == 0xEE);
  CHECK(encode(out, 11, BROADCAST, ME, DEP, nullptr, 0) == 11 && out[1] == 8 && out[7] == 1);
  // nothing longer than MAX_FRAME: 55 payload bytes fit, 56 do not
  uint8_t big[80];
  Bytes p55(55, 0x11), p56(56, 0x11);
  CHECK(encode(big, sizeof big, BROADCAST, ME, DMP, p55.data(), 55) == MAX_FRAME);
  memset(big, 0xEE, sizeof big);
  CHECK(encode(big, sizeof big, BROADCAST, ME, DMP, p56.data(), 56) == 0);
  for (uint8_t b : big) CHECK(b == 0xEE);
  CHECK(make_frame(BROADCAST, ME, DMP, p55).size() == MAX_FRAME && make_frame(BROADCAST, ME, DMP, p56).empty());
  CHECK(encode(big, 0, BROADCAST, ME, DMP, p55.data(), SIZE_MAX - 10) == 0);  // n + 11 would wrap to 0
}

struct Events {
  std::vector<std::string> frames, junk;
  void feed(Deframer &d, const Bytes &b, uint32_t now, size_t step) {
    for (size_t i = 0; i < b.size(); i += step)
      d.feed(b.data() + i, std::min(step, b.size() - i), now, [&](const uint8_t *f, size_t n) { frames.push_back(hex(f, n)); },
             [&](const char *why, const uint8_t *j, size_t n) {
               if (std::string(why) != "junk") junk.push_back(std::string(why) + ": " + hex(j, n));  // junk splits by feed
             });
    d.feed(nullptr, 0, now + 100, [&](const uint8_t *f, size_t n) { frames.push_back(hex(f, n)); },
           [&](const char *why, const uint8_t *j, size_t n) {
             if (std::string(why) != "junk") junk.push_back(std::string(why) + ": " + hex(j, n));
           });
  }
};

static void deframer() {
  // own capture: a Close, a truncated state event, its good copy, and a reply; each after a break
  const std::string close = "55 0C 00 03 50 90 01 05 C7 01 82 04 64 E3 0C";
  const std::string trunc = "55 10 FF 01 00 03 01 09 F5 04 02 03 19 00 00 03 00 9F FF";
  const std::string event = "55 10 FF 01 00 03 01 09 F5 04 02 03 19 00 00 03 00 1F 10";
  const std::string reply = "55 10 50 90 00 03 08 09 C2 04 11 19 03 00 00 00 B2 BD 10";
  // the capture's "55 C0": a start code with an impossible length, then the rest of a garbled frame
  const std::string garble = "55 C0";
  Bytes stream;
  for (const auto &s : {close, trunc, event, garble, reply}) {
    stream.push_back(0x00);  // break
    auto b = h(s);
    stream.insert(stream.end(), b.begin(), b.end());
  }
  Events whole, bytes;
  Deframer d1, d2;
  whole.feed(d1, stream, 0, stream.size());
  bytes.feed(d2, stream, 0, 1);
  CHECK(whole.frames == bytes.frames && whole.junk == bytes.junk);
  CHECK(whole.frames.size() == 3 && whole.frames[0] == close && whole.frames[1] == event && whole.frames[2] == reply);
  CHECK(whole.junk.size() == 2 && whole.junk[0] == "bad: " + trunc && whole.junk[1] == "bad length: 55 C0");

  // a frame cut off by silence is given up after 50 ms, then the next one still parses
  Deframer d;
  std::vector<std::string> got, why;
  auto ff = [&](const uint8_t *f, size_t n) { got.push_back(hex(f, n)); };
  auto jj = [&](const char *w, const uint8_t *, size_t) { why.push_back(w); };
  auto part = h("55 10 FF 01 00 03 01 09");
  d.feed(part.data(), part.size(), 1000, ff, jj);
  d.feed(nullptr, 0, 1050, ff, jj);
  CHECK(got.empty() && why.empty());  // still arriving
  d.feed(nullptr, 0, 1051, ff, jj);
  CHECK(!why.empty() && why[0] == "short");
  auto good = h(reply);
  d.feed(good.data(), good.size(), 2000, ff, jj);
  CHECK(got.size() == 1 && got[0] == reply);

  // a fragment, then the rest after more than 50 ms of quiet: the fragment times out, the rest is not glued onto it
  {
    Deframer dg;
    std::vector<std::string> fr, jw;
    auto f2 = [&](const uint8_t *f, size_t n) { fr.push_back(hex(f, n)); };
    auto j2 = [&](const char *w, const uint8_t *, size_t) { jw.push_back(w); };
    dg.feed(good.data(), 5, 0, f2, j2);
    dg.feed(good.data() + 5, good.size() - 5, 51, f2, j2);
    dg.feed(nullptr, 0, 200, f2, j2);
    CHECK(fr.empty() && !jw.empty() && jw[0] == "short");
    // within 50 ms the same split still makes one frame
    Deframer dk;
    fr.clear();
    dk.feed(good.data(), 5, 0, f2, j2);
    dk.feed(good.data() + 5, good.size() - 5, 50, f2, j2);
    CHECK(fr.size() == 1);
  }

  // more than the buffer in one call: nothing lost
  Bytes many;
  for (int i = 0; i < 40; i++) many.insert(many.end(), good.begin(), good.end());
  got.clear();
  d.feed(many.data(), many.size(), 3000, ff, jj);
  CHECK(got.size() == 40);
}

int main() {
  codec();
  deframer();
  std::cout << "test_link: " << checks << " checks passed\n";
}
