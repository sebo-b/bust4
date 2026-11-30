// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// Raw send: any valid frame the safety floor's absolute class lets through, the protected class lifted (spec 9.1),
// only in service mode. Apart from console.cpp so that a host that never calls enable_raw() links none of it.
#include <algorithm>
#include <memory>
#include "bust4/console/console.h"
#include "bust4/proto/decode.h"
#include "bust4/proto/dmp.h"
#include "bust4/proto/safety.h"
#include "json.h"

namespace bust4::console {

using transport::Result;
namespace J = json;

namespace {
// What is left after the gate: the floor is the bus's own (never_send), applied with the protected class lifted.
class Any : public transport::Policy {
 public:
  const char *check(const uint8_t *, size_t) const override { return nullptr; }
};
constexpr uint32_t RAW_WAIT_DEFAULT = 500, RAW_WAIT_MAX = 1000;
}  // namespace

void Core::enable_raw() {
  static const Any any;
  raw_ = std::make_unique<Gate>(any, svc_, hub_, true);
}

void Console::enable_raw() {
  core_.enable_raw();
  raw_handler_ = &Console::raw_;
}

// hex: a whole frame (55 ...) or <to 2> <from 2> <proto> <message>, framed here (spec 2.2). wait_ms: how long to
// collect answers, 0 sends only; collect=1 keeps every answer for the whole wait, not just the first.
void Console::raw_(const Request &r, Reply reply, uint32_t now) {
  link::Bytes b, f;
  if (!link::unhex(r.arg("hex"), b) || b.empty())
    return reply(fail_(400, "hex", "hex: a whole frame (55 ...) or <to 2> <from 2> <proto> <message>", now));
  if (b[0] == 0x55 || b[0] == 0xF0) f = b;  // F0: refused below, by the floor
  else if (b.size() >= 6) f = link::make_frame({b[0], b[1]}, {b[2], b[3]}, b[4], link::Bytes(b.begin() + 5, b.end()));
  if (f.empty()) return reply(fail_(400, "hex", "hex: too short or too long to build a BusT4 frame (spec 2.2)", now));
  uint32_t wait = RAW_WAIT_DEFAULT;
  if (r.has("wait_ms")) {
    const std::string w = r.arg("wait_ms");
    if (w.empty() || w.size() > 4 || !std::all_of(w.begin(), w.end(), [](char c) { return c >= '0' && c <= '9'; }) ||
        (wait = uint32_t(std::stoul(w))) > RAW_WAIT_MAX)
      return reply(fail_(400, "args", "wait_ms: 0-1000", now));
  }
  const bool collect = r.arg("collect") == "1";
  if (!svc_.on(now)) return reply(bus_fail_(SERVICE_OFF, now));
  if (const char *why = proto::never_send(f.data(), f.size(), true)) return reply(fail_(403, "never_send", why, now));
  const bool stop = proto::is_stop(f.data(), f.size());
  transport::Match m;
  const link::View v{f.data(), f.size()};
  m.me = v.from();  // answers go to whoever the frame says it is from
  if (proto::is_dmp(v)) {
    m.dmp = true;
    m.dev = proto::dev(v);
    m.reg = proto::reg(v);
    m.op = proto::op(v);
  }
  auto out = std::make_shared<Reply>(std::move(reply));
  const bool listen = wait && !stop;
  core_.submit(
      listen ? transport::Request::exchange(f, m, wait, 0, collect) : transport::Request::send(f),
      [this, f, listen, out](const Result &res) {
        if (res.event != Result::DONE && res.event != Result::FAILED) return;
        const uint32_t t = core_.now();
        if (res.event == Result::FAILED && res.error != transport::NO_REPLY) return (*out)(bus_fail_(res.error, t));
        std::string rep;
        // the bytes as received; the text never decodes a key's or certificate's value (decode_frame, spec 6.5)
        for (const auto &x : res.replies)
          rep += (rep.empty() ? "{\"hex\":" : ",{\"hex\":") + J::q(link::hex(x)) + ",\"text\":" +
                 J::q(proto::decode_frame(x.data(), x.size())) + "}";
        const bool timeout = listen && res.replies.empty();
        (*out)({200, "application/json",
                reply_(timeout ? "no_reply" : "sent",
                       "\"sent\":" + J::q(link::hex(f)) + ",\"sent_text\":" +
                           J::q(proto::decode_frame(f.data(), f.size())) + ",\"timeout\":" + J::b(timeout) +
                           ",\"replies\":[" + rep + "]",
                       t)});
      },
      now, true);
}

}  // namespace bust4::console
