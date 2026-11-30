# bust4

A modular BusT4 stack: the protocol specification (`spec/`), a portable C++17 library (`lib/`), ESPHome components
(`components/`).

## Safety rules (this software drives gates)

- Never send bootloader frames (`F0`, `00/F0`), a `04/13` SET or a `04/11` SET (spec §9.1), except the console's raw
  send of a `04/13` or `04/11` SET (`raw_send: on`, service mode); bootloader frames are never sent, even raw.
- Never send `04/0C`, `0A/20`, `04/0A`, `04/0B` or a `04/DE` SET to real hardware without the owner's explicit
  approval for that action.
- Real installation: reads are free; every SET needs the owner's approval per register; motion only with someone
  watching the gate. A simulator pass is not approval.
- Validate indexed 1-byte values against the descriptor before a SET: control units do not range-check them. Raw send
  (`raw_send: on`, service mode) is exempt from the value rules: it sends what the technician typed; only the
  bootloader floor applies to it.
- Never hard-code a register's size, range, unit or list from one product: read the descriptor.
- Firmware never transmits on its own, except: reads a user started; reads a configured entity needs at boot and
  after a reconnect (then it only listens); the tool role's control-unit discovery (WHO) at boot and after a
  reconnect, and when none answered, again only on a control unit's event; the control-unit role's single probe at
  start, its type replies and its state events (periodic and on change), which exist only on a bus with no real
  control unit.

## Content rules (the history is public)

- Protocol facts come only from `spec/`. Code, comments, tests, docs and commit messages cite spec sections for
  them, and nothing else.
- The spec is a reviewed publication: editorial fixes only, unless the maintainer approves new content.
- Nothing secret or identifying: no keys, PINs, remote codes, flash dumps, or identifiers of real devices.
- Names say "BusT4", not a manufacturer's, except to identify compatible equipment. Mark untested facts as the spec
  does (`TESTED` only for what ran on real hardware).

## Repo conventions

- Layout: `spec/` chapters (their tables feed the generator), `lib/` (`include/bust4/<module>/`, `src/<module>/`),
  `tests/` host tests, `tools/` scripts, `components/` ESPHome, `examples/` YAML.
- `tests/run.sh` runs everything (ASan/UBSan, `-Werror`, tests, layer check, generator check, licence headers, doc
  links); CI runs the same. Every source file starts with the `SPDX-License-Identifier: Apache-2.0` and
  `Copyright The bust4 Authors` lines.
  Build output goes to `build/` (or `BUILD_DIR`), never committed.
- Generated tables: edit the spec, then `tools/gen_tables.py spec/ > lib/src/proto/tables.inc`. Never edit
  `tables.inc` by hand; `tests/run.sh` fails if it is stale.
- Frame vectors (`tests/vectors.txt`): spec examples and our own captures only. Identifiers (remote serials,
  rolling counters, MAC, product code) are replaced by synthetic values with checksums recomputed, tagged
  `anonymized`. Expected text is checked against the spec.
- Layers: a module includes only what `tools/check_layers.py` allows (`link` → nothing, `proto` → `link`).
- Commits end with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.
