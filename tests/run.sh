#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
# Everything: configure, build, run the host tests, layer check, generator check.
set -e
cd "$(dirname "$0")/.."
CMAKE=${CMAKE:-cmake}  # override when cmake is not on PATH
B=${BUILD_DIR:-build}
"$CMAKE" -S . -B "$B" -DBUST4_TESTS=ON >/dev/null
"$CMAKE" --build "$B" -j4
"$B/tests/test_link"
"$B/tests/test_proto"
"$B/tests/test_vectors" tests/vectors.txt
"$B/tests/test_transport"
"$B/tests/test_sim"
"$B/tests/test_roles"
"$B/tests/test_console"
# The console API from outside: the console service and the simulator behind tests/console_host's HTTP server.
python3 tools/embed_web.py --out "$B/console.html"
python3 -B tests/test_api.py "$B/tests/console_host" "$B/console.html"
python3 -B tests/test_web.py
# The usage example, built as an outside project that adds the repository with add_subdirectory.
"$CMAKE" -S examples/host-demo -B "$B/host-demo" >/dev/null
"$CMAKE" --build "$B/host-demo" -j4
"$B/host-demo/host-demo" >/dev/null
python3 tools/check_layers.py
python3 -B tests/check_headers.py
python3 -B tests/check_links.py
python3 -B tests/test_gen_tables.py
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
python3 tools/gen_tables.py spec/ > "$tmp"
if ! cmp -s "$tmp" lib/src/proto/tables.inc; then
  echo "lib/src/proto/tables.inc is stale: run tools/gen_tables.py spec/ > lib/src/proto/tables.inc" >&2
  diff -u lib/src/proto/tables.inc "$tmp" >&2 || true
  exit 1
fi
# End to end on the ESPHome host platform, only where ESPHome is installed (ESPHOME=<its executable>, or on PATH).
# It runs with the Python of ESPHome's venv, which has aioesphomeapi.
ESPHOME=${ESPHOME:-$(command -v esphome || true)}
if [ -n "$ESPHOME" ]; then
  PY="$(dirname "$ESPHOME")/python"
  [ -x "$PY" ] || PY=python3
  "$PY" -B tests/e2e/command_codes.py
  "$PY" -B tests/e2e/safety_parity.py "$B/tests/test_proto"
  "$PY" -B tests/e2e/register_config.py "$ESPHOME"
  "$PY" -B tests/e2e/console_config.py "$ESPHOME"
  "$PY" -B tests/e2e/console_generate.py "$ESPHOME"
  "$PY" -B tests/e2e/oxilr_host_sim.py "$ESPHOME"
  "$PY" -B tests/e2e/gate_host_sim.py "$ESPHOME"
else
  echo "e2e skipped: ESPHome not found"
fi
echo "all checks passed"
