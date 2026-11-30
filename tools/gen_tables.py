#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""Generate lib/src/proto/tables.inc from the spec's markdown tables.

Usage: tools/gen_tables.py spec/ > lib/src/proto/tables.inc

Reads only the tables named below. A row that does not fit is an error, never a skip.
"""
import re
import sys
from pathlib import Path


class SpecError(Exception):
    pass


def section(spec, file, num):
    """Lines of section `## <num> ...` up to the next `## ` heading."""
    lines = (spec / file).read_text(encoding="utf-8").splitlines()
    out, inside = [], False
    for ln in lines:
        if ln.startswith("## "):
            if inside:
                break
            inside = ln.startswith(f"## {num} ")
            continue
        if inside:
            out.append(ln)
    if not out:
        raise SpecError(f"{file}: section {num} not found")
    return out


def cells(line):
    s = line.strip()
    if not (s.startswith("|") and s.endswith("|")):
        raise SpecError(f"not a table row: {line!r}")
    return [c.strip() for c in s[1:-1].split("|")]


def tables(lines):
    """[(header, rows)] for each markdown table in the lines."""
    out, cur = [], None
    for ln in lines:
        if ln.lstrip().startswith("|"):
            c = cells(ln)
            if cur is None:
                cur = (c, [])
            elif all(re.fullmatch(r":?-+:?", x) for x in c):
                continue
            else:
                if len(c) != len(cur[0]):
                    raise SpecError(f"row has {len(c)} cells, header {len(cur[0])}: {ln!r}")
                cur[1].append(c)
        elif cur is not None:
            out.append(cur)
            cur = None
    if cur is not None:
        out.append(cur)
    return out


def pick(lines, first):
    """The one table whose first header cell is `first`."""
    found = [t for t in tables(lines) if t[0][0] == first]
    if len(found) != 1:
        raise SpecError(f"expected one table headed {first!r}, found {len(found)}")
    return found[0]


def chunks(table, name_col):
    """(key, name, row) per entry, unfolding the two-column layout `| K | N | | K | N |`."""
    header, rows = table
    keep = [i for i, h in enumerate(header) if h]
    hdr = [header[i] for i in keep]
    w = hdr.index(hdr[0], 1) if hdr.count(hdr[0]) > 1 else len(hdr)
    if len(hdr) % w or any(hdr[i:i + w] != hdr[:w] for i in range(0, len(hdr), w)):
        raise SpecError(f"unexpected header {header}")
    ni = hdr[:w].index(name_col)
    for row in rows:
        r = [row[i] for i in keep]
        for i in range(0, len(r), w):
            part = r[i:i + w]
            if not any(part):
                continue
            if not part[0] or not part[ni]:
                raise SpecError(f"incomplete entry {part} in row {row}")
            yield part[0], part[ni], part


def code(tok):
    """`1A` (hex), 26 (decimal) or 16 (`10`) (decimal with its hex, which must agree)."""
    tok = tok.strip()
    m = re.fullmatch(r"(\d+) \(`([0-9A-F]{2})`\)", tok)
    if m:
        if int(m[1]) != int(m[2], 16):
            raise SpecError(f"decimal and hex disagree: {tok!r}")
        return int(m[1])
    m = re.fullmatch(r"`([0-9A-F]{2})`", tok)
    if m:
        return int(m[1], 16)
    if re.fullmatch(r"\d+", tok):
        return int(tok)
    raise SpecError(f"not a code: {tok!r}")


def codes(cell):
    m = re.fullmatch(r"(.+?)–(.+)", cell)
    if m:
        a, b = code(m[1]), code(m[2])
        if b <= a:
            raise SpecError(f"empty range {cell!r}")
        return list(range(a, b + 1))
    for sep in (", ", " / "):
        if sep in cell:
            return [code(t) for t in cell.split(sep)]
    return [code(cell)]


def cap(s):
    return s[:1].upper() + s[1:]


def kind(tok):
    return "num" if tok.isdigit() else "upper" if tok.isupper() else "word"


def complete(parts):
    """`Loop 1, 2` -> Loop 1, Loop 2: a lone token replaces the last word of the first part, if it is the same kind."""
    base = parts[0].split()
    out = [parts[0]]
    for p in parts[1:]:
        if " " in p or len(base) < 2:
            out.append(p)
        elif kind(p) == kind(base[-1]):
            out.append(" ".join(base[:-1] + [p]))
        else:
            raise SpecError(f"cannot complete {p!r} from {parts[0]!r}")
    return out


def names(cell, n, is_range):
    """One name per code for a row that covers n codes."""
    if n == 1:
        return [cell]
    m = re.search(r"(\d+)–(\d+)", cell)
    if m and int(m[2]) - int(m[1]) + 1 == n:  # Input 1–3
        return [cell[:m.start()] + str(i) + cell[m.end():] for i in range(int(m[1]), int(m[2]) + 1)]
    if n == 2 and " / " in cell:
        left, right = cell.split(" / ")
        lw, rw = left.split(), right.split()
        if len(lw) == 1:  # Opened / closed by photocell
            return [" ".join([left] + rw[1:]), cap(right)]
        if rw[0] in lw:  # Running on battery / on mains
            return [left, " ".join(lw[:lw.index(rw[0])] + rw)]
        raise SpecError(f"cannot split {cell!r}")
    parts = cell.split(", ")
    if len(parts) == n:  # Photo, Photo II / Edge sensor A, B, C
        return complete(parts)
    if len(parts) == n + 1:
        if parts[-1][:1].islower():  # Edge sensor A, B, C, with halt
            return [p + ", " + parts[-1] for p in complete(parts[:-1])]
        # Limit switch, NO, NC: lone tokens of another kind than the prefix's last word
        if all(" " not in p and kind(p) != kind(parts[0].split()[-1]) for p in parts[1:]):
            return [parts[0] + ", " + p for p in parts[1:]]
    if is_range and len(parts) == 1 and " / " not in cell and not m:
        return [cell] * n  # 19–22 Open phototest failure: one name for the whole range
    raise SpecError(f"{n} codes but the name does not split into {n}: {cell!r}")


def clean(name):
    return name.replace("`", "")


def entries(table, name_col):
    out = {}
    for key, name, _ in chunks(table, name_col):
        cs = codes(key)
        for c, nm in zip(cs, names(clean(name), len(cs), "–" in key)):
            if c in out:
                raise SpecError(f"duplicate code {c} ({nm!r})")
            if c > 0xFF:
                raise SpecError(f"code {c} does not fit a byte")
            out[c] = nm
    return out


def registers(spec, file, num, dev):
    out = []
    for key, name, part in chunks(pick(section(spec, file, num), "Reg"), "Name"):
        cs = codes(key)
        if len(cs) != 1:
            raise SpecError(f"register row with several codes: {key!r}")
        out.append((dev, cs[0], "DANGER" in " ".join(part), clean(name)))
    return out


def c_str(s):
    if any(ord(ch) > 0x7E or ord(ch) < 0x20 for ch in s):
        raise SpecError(f"non-ASCII name {s!r}")
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def emit_codes(name, table, src):
    lines = [f"// {src}", f"const CodeName {name}[] = {{"]
    lines += [f"    {{0x{c:02X}, {c_str(n)}}}," for c, n in sorted(table.items())]
    return lines + ["};", ""]


# List units (spec 4.5) whose value list the spec gives, and where. F6-FB: the spec names no list.
LISTS = {
    0xF2: "COMMANDS",        # 3.2 Commands
    0xF3: "COMMAND_MODES",   # 7.7 Command modes
    0xF4: "OUTPUTS",         # 7.8 Output functions
    0xF5: "FUNCTION_MODES",  # 7.6 Function modes
}


def generate(spec):
    s71 = tables(section(spec, "7-enumerations.md", "7.1"))
    if len(s71) != 2:
        raise SpecError(f"7.1: expected two tables, found {len(s71)}")
    states = entries(s71[0], "State")
    for c, n in entries(s71[1], "Event").items():
        if c in states:
            raise SpecError(f"state {c} in both 7.1 tables")
        states[c] = n
    s45 = section(spec, "4-dmp.md", "4.5")
    t = {
        "COMMANDS": (entries(pick(section(spec, "3-dep.md", "3.2"), "Code"), "Command"), "spec 3.2 Commands"),
        "STATES": (states, "spec 7.1 Automation state"),
        "CAUSES": (entries(pick(section(spec, "7-enumerations.md", "7.2"), "Value"), "Cause"), "spec 7.2 Cause"),
        "FLASH": (entries(pick(section(spec, "7-enumerations.md", "7.3"), "Code"), "Meaning"), "spec 7.3 Fault (flash) codes"),
        "ADVANCED": (entries(pick(section(spec, "7-enumerations.md", "7.4"), "Code"), "Meaning"), "spec 7.4 Advanced diagnostic"),
        "FUNCTION_MODES": (entries(pick(section(spec, "7-enumerations.md", "7.6"), "Value"), "Mode"), "spec 7.6 Function modes"),
        "COMMAND_MODES": (entries(pick(section(spec, "7-enumerations.md", "7.7"), "Value"), "Mode"), "spec 7.7 Command modes"),
        "OUTPUTS": (entries(pick(section(spec, "7-enumerations.md", "7.8"), "Value"), "Function"), "spec 7.8 Output functions"),
        "UNITS": (entries(pick(s45, "Unit"), "Meaning"), "spec 4.5 units"),
        "CONFIG_BITS": (entries(pick(section(spec, "6-radio-receiver.md", "6.6"), "Bit"), "Feature"),
                        "spec 6.6 receiver configuration word, by bit"),
    }
    regs = (registers(spec, "5-registers.md", "5.1", 0x00) + registers(spec, "5-registers.md", "5.2", 0x04)
            + registers(spec, "5-registers.md", "5.3", 0x11) + registers(spec, "6-radio-receiver.md", "6.2", 0x0A))
    keys = [(d, r) for d, r, _, _ in regs]
    if len(set(keys)) != len(keys):
        raise SpecError("duplicate register")

    out = [
        "// SPDX-License-Identifier: Apache-2.0",
        "// Copyright The bust4 Authors",
        "// Generated by tools/gen_tables.py from spec/. Do not edit: change the spec and regenerate.",
        "",
    ]
    for name, (table, src) in t.items():
        out += emit_codes(name, table, src)
    out += ["// spec 5.1-5.3, 6.2: dev, reg, DANGER tag, name", "const RegRow REGS[] = {"]
    out += [f"    {{0x{d:02X}, 0x{r:02X}, {'true' if dg else 'false'}, {c_str(n)}}},"
            for d, r, dg, n in sorted(regs)]
    out += ["};", "", "// spec 4.5 list units and the table holding their values", "const ListRef LISTS[] = {"]
    out += [f"    {{0x{u:02X}, {n}, sizeof {n} / sizeof *{n}}}," for u, n in sorted(LISTS.items())]
    out += ["};"]
    return "\n".join(out) + "\n"


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: gen_tables.py <spec dir>")
    try:
        sys.stdout.write(generate(Path(sys.argv[1])))
    except SpecError as e:
        sys.exit(f"gen_tables: {e}")


if __name__ == "__main__":
    main()
