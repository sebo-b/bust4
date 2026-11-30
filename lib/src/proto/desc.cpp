// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#include "bust4/proto/desc.h"
#include <algorithm>
#include "bust4/proto/names.h"

namespace bust4::proto {

using link::hex;

// Short symbol for a value's unit in format_value. unit_label() gives the spec's name for any unit.
static const char *unit_symbol(uint8_t u) {
  switch (u) {
    case 0x0A: case 0x0B: return "%";
    case 0x10: return "min";
    case 0x11: return "s";
    case 0x12: return "ms";
    case 0x13: return "pulses";
    case 0x14: return "m";
    case 0x15: return "cm";
    case 0x17: return "deg";
    case 0x18: return "N";
    case 0x19: return "A";
    case 0x1A: return "mA";
    case 0x1B: return "V";
    case 0x1C: return "mV";
    case 0x1D: return "W";
    case 0x1E: return "mW";
  }
  return "";
}

std::string list_text(const Desc &d, size_t pos) {
  if (pos < d.labels.size()) return d.labels[pos];
  if (pos >= d.items.size()) return "";
  const char *l = list_label(d.unit, d.items[pos]);
  if (l) return l;
  char t[8];
  snprintf(t, sizeof t, "0x%02X", d.items[pos]);
  return t;
}

Desc parse_desc(const uint8_t *b, size_t n) {
  Desc d;
  if (n < 4) return d;
  d.size = b[0] & 0x7F;
  d.type = b[1];
  d.unit = b[2];
  d.flags = b[3];
  d.ok = true;
  size_t p = 4;
  if (d.flags & 0x80) {  // the index count, flags & 3 bytes wide, big-endian (spec 4.5)
    const size_t w = d.flags & 3;
    if (!w || p + w > n) {  // no count width, or the count it says it has is not there: malformed, not plain
      d.ok = false;
      return d;
    }
    const uint32_t c = be_value(b + p, w);
    p += w;
    d.idx_count = c <= 0xFF ? uint8_t(c) : 0;  // more than an index byte addresses (spec 4.4): none addressed
  }
  if ((d.unit & 0xF0) == 0xE0) {
    d.kind = Kind::DIAG;
    if (p < n) d.extra.assign(b + p, b + n);
    return d;
  }
  const bool list = d.flags & 0x40, strings = list && d.unit == 0x08;
  // Formats no known unit uses. Guessing would misread the value, so: raw and read-only.
  // An array with no index (count 0) cannot be addressed (spec 4.4): shown, not written.
  if ((b[0] & 0x80) || ((d.flags & 0x80) ? (d.flags & 3) != 1 || !d.idx_count : (d.flags & 0x0F) != 1) ||
      (list && !strings && d.size != 1)) {
    d.read_only = true;
    d.idx_count = 0;
    d.flags &= ~0x80;
    return d;
  }
  // A list whose bytes do not match its declared count: showing or writing it would be a guess.
  auto bad_list = [&d]() -> Desc & {
    d.read_only = true;
    d.labels.clear();
    d.items.clear();
    d.kind = Kind::RAW;
    return d;
  };
  // Secrets, diagnostics and execute triggers first, whatever list flag they carry: never a list editor (spec 4.5).
  if (d.type == 0x0E || d.type == 0x0F) {  // PIN, password: never a number or an item to edit
    d.kind = Kind::TEXT;
    return d;
  }
  if (d.type == 0x80) {  // execute (spec 4.5): 01 80 00 01, no range
    d.kind = Kind::TRIGGER;
    return d;
  }
  // Diagnostic, or a type spec 4.5 does not list: shown raw, never written. Clear (82) goes on: Appendix A documents it
  // with a delete list.
  if ((d.type & 0x80) && d.type != 0x82) {
    d.read_only = true;
    return d;
  }
  if (strings && !(d.flags & 0x20)) {  // count, then the labels. Wire value = position.
    d.kind = Kind::LIST;
    if (p >= n || b[n - 1] != 0) return bad_list();  // no count, or the last label is not terminated
    std::string cur;
    for (size_t i = p + 1; i < n; i++) {
      if (!b[i]) {
        d.labels.push_back(cur);
        cur.clear();
      } else if (b[i] >= 0x20 && b[i] < 0x7F) {
        cur += char(b[i]);
      } else {  // the unit's text goes into JSON and dumps: printable ASCII only, anything else as \xHH
        char t[5];
        snprintf(t, sizeof t, "\\x%02X", b[i]);
        cur += t;
      }
    }
    if (d.labels.size() != b[p]) return bad_list();
    for (size_t i = 0; i < d.labels.size(); i++) d.items.push_back(uint8_t(i));
    return d;
  }
  // Text as well. A key string list carries the string itself on the wire.
  if (d.type == 0x03 || strings) {
    d.kind = Kind::TEXT;
    return d;
  }
  if (list) {
    d.kind = Kind::LIST;
    if (p >= n || n - p - 1 != b[p]) return bad_list();
    d.items.assign(b + p + 1, b + n);
    return d;
  }
  if (d.type == 0x82) {  // clear (spec 4.5), no list: a trigger
    d.kind = Kind::TRIGGER;
    return d;
  }
  if (d.size >= 1 && d.size <= 4 && p + 3 * size_t(d.size) <= n) {
    d.min = be_value(b + p, d.size);
    d.max = be_value(b + p + d.size, d.size);
    d.step = be_value(b + p + 2 * d.size, d.size);
    p += 3 * d.size;
    d.has_range = true;
    d.kind = Kind::RANGE;
    if ((d.flags & 0x30) && p + 2 <= n) d.scale = uint16_t(b[p] << 8 | b[p + 1]);
    // shortcut: no known unit has a signed register, so it is shown but not written. Teach validate about signs when one does.
    d.read_only = d.unit == 0x05;
  }
  return d;
}

void apply_ratio(Desc &d, uint32_t ratio) {
  // A position's value only (spec 4.5): on a list, flag 20 says key or index and must stay
  if (d.type != 0x25 || d.kind != Kind::RANGE) return;
  d.flags &= ~0x30;
  d.scale = 0;
  if (ratio == 0 || ratio > 0xFFFF) {
    d.unit = 0;
    return;
  }
  d.scale = uint16_t(ratio);
  d.flags |= 0x10;
}

const char *validate(const Desc &d, uint32_t v) {
  if (!d.ok) return "no descriptor";
  if (d.read_only) return "format not supported: read-only";
  if (d.size < 4 && (v >> (8 * d.size))) return "value too large for the register";
  switch (d.kind) {
    case Kind::LIST:
      if (d.by_index()) return v < d.items.size() ? nullptr : "not in the register's list";
      for (uint8_t i : d.items)
        if (i == v) return nullptr;
      return "not in the register's list";
    case Kind::RANGE:
      if (v < d.min || v > d.max) return "out of range";
      if (d.step > 1 && (v - d.min) % d.step) return "not on a step";
      return nullptr;
    case Kind::TRIGGER:  // the spec documents SET 01 for its triggers (spec 5.2); anything else is raw send's
      return v == 1 ? nullptr : "a trigger is sent 1 only";
    default:
      return "register is not numeric";
  }
}

std::string ascii_or_hex(const uint8_t *b, size_t n) {
  size_t end = n;
  while (end && b[end - 1] == 0) end--;
  bool text = end >= 2;
  for (size_t i = 0; i < end && text; i++) text = b[i] >= 0x20 && b[i] < 0x7F;
  return text ? std::string((const char *) b, end) : hex(b, n);
}

std::string format_value(const Desc &d, const uint8_t *b, size_t n) {
  if (!n) return "";
  if (!d.ok) return ascii_or_hex(b, n);
  char t[48];
  switch (d.kind) {
    case Kind::TEXT:
      return ascii_or_hex(b, n);
    case Kind::LIST: {
      if (n > 4) return hex(b, n);
      const uint32_t c = be_value(b, n);  // the whole value: a list of a wider size has a wider index
      if (d.by_index()) {
        if (c < d.items.size()) return list_text(d, c);
      } else if (c <= 0xFF) {
        const char *l = list_label(d.unit, uint8_t(c));
        if (l) return l;
      }
      snprintf(t, sizeof t, "0x%0*lX", int(n * 2), (unsigned long) c);
      return t;
    }
    case Kind::RANGE: {
      if (d.size && n < d.size) return hex(b, n) + " (" + std::to_string(n) + " of " + std::to_string(d.size) + " bytes)";
      const size_t size = std::min(n, size_t(d.size ? d.size : 4));
      uint64_t v = be_value(b, size);
      if (d.unit == 0x03) {
        snprintf(t, sizeof t, "0x%0*lX", int(size * 2), (unsigned long) v);
        return t;
      }
      if (d.unit == 0x02) {
        std::string s;
        for (int i = int(size * 8) - 1; i >= 0; i--) s += char('0' + ((v >> i) & 1));
        return s;
      }
      const char *u = unit_symbol(d.unit), *sign = "";
      if (d.unit == 0x05 && size && (v >> (size * 8 - 1))) {  // two's complement magnitude
        sign = "-";
        v = (uint64_t(1) << (size * 8)) - v;
      }
      const char *sp = *u ? " " : "";
      // 64-bit integer arithmetic: a 4-byte value times a 16-bit scale fits, on every core, without printf %f
      if ((d.flags & 0x10) && d.scale > 1) {
        // Enough decimals that no two raw values read alike (10^k >= scale), at least two; trailing zeros but one go
        int k = 2;
        unsigned long long pw = 100;
        while (pw < d.scale) {
          pw *= 10;
          k++;
        }
        unsigned long long ip = v / d.scale, fp = (v % d.scale) * pw / d.scale;
        while (k > 1 && fp % 10 == 0) {
          fp /= 10;
          k--;
        }
        std::string f = std::to_string(fp);
        f.insert(0, size_t(k) - std::min(f.size(), size_t(k)), '0');
        return sign + std::to_string(ip) + "." + f + sp + u;
      } else if ((d.flags & 0x20) && d.scale > 1) {
        snprintf(t, sizeof t, "%s%llu%s%s", sign, (unsigned long long) (v * d.scale), sp, u);
      } else {
        snprintf(t, sizeof t, "%s%llu%s%s", sign, (unsigned long long) v, sp, u);
      }
      return t;
    }
    default:
      return hex(b, n);
  }
}

}  // namespace bust4::proto
