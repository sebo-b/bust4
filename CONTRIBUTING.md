# Contributing to bust4

Thank you for helping. bust4 drives gates, so every change follows the rules in [AGENTS.md](AGENTS.md) (the same
file is `CLAUDE.md` for coding agents). In short:

## Safety

- Never send bootloader frames, on any path. `04/13` and `04/11` SETs only through the console's raw send.
- Changes that can move a gate or change its configuration are tested on real hardware only with the owner's
  approval for that register or action, and motion only with someone watching the gate. A simulator pass is not
  approval.
- Validate values against the register's descriptor read from the unit; never hard-code a register's size, range,
  unit or list from one product.
- The firmware never transmits on its own beyond the cases AGENTS.md lists.

## Content

- Protocol facts come only from [spec/](spec/README.md). Code, comments, tests, docs and commit messages cite the
  spec section for each one, and nothing else.
- Nothing secret or identifying: no keys, PINs, remote codes, flash dumps, or identifiers of real devices. Frame
  captures in `tests/vectors.txt` have their identifiers replaced by synthetic values and are tagged `anonymized`.
- Say "BusT4", not a manufacturer's name, except to identify compatible equipment. Mark untested facts as the spec
  does: `TESTED` only for what ran on real hardware.

## Building and testing

You need CMake 3.21 or later, a C++17 compiler with ASan and UBSan (GCC or Clang), and Python 3. For the end-to-end
tests, ESPHome 2026.11.0 or later in a virtual environment.

```sh
tests/run.sh                                     # host tests, layer, table, header and link checks
ESPHOME=/path/to/venv/bin/esphome tests/run.sh   # also the end-to-end tests on the ESPHome host platform
```

Build output goes to `build/` (or `BUILD_DIR`) and is never committed. CI runs the same, and compiles every example
for its real target.

- Every source file starts with the SPDX licence and copyright lines (`tests/check_headers.py`).
- A library module includes only what [tools/check_layers.py](tools/check_layers.py) allows.
- `lib/src/proto/tables.inc` is generated: change the spec, then run
  `tools/gen_tables.py spec/ > lib/src/proto/tables.inc`.
- Never weaken a test to make a change pass.

## Proposing spec changes

The specification is a reviewed publication: pull requests to `spec/` are editorial fixes only (typos, broken links,
wording that does not change a fact). New protocol content, or a correction of a fact, starts as an issue that says
what is observed, on which equipment and firmware, and how sure it is; the maintainer decides whether and how it goes
into the spec. Never include captured identifiers, keys or remote codes in an issue.

## Pull requests

Small, focused commits with a message that says what changed and why. Run `tests/run.sh` before you push. By
contributing you agree that your contribution is licensed under the [Apache License, Version 2.0](LICENSE).
