# The C++ library

`lib/` is a portable C++17 library for BusT4: frame codec, protocol messages and descriptors, a bus engine, and the
control-unit and receiver roles. It has no I/O and no platform code: the host (the ESPHome component, a test, a
Linux program) owns the wire and the clock. Every protocol fact in it cites its spec section.

## Modules and layers

One library, split into modules with one-way dependencies. Each module is its own CMake target, so a consumer links
only what it uses; `tools/check_layers.py` fails the build on an include that breaks the order.

| Module | Target | May include | Headers | What it is |
|---|---|---|---|---|
| link | `bust4_link` (header-only) | nothing | `bust4/link/frame.h` | Frame codec, addresses, deframer (spec chapter [2](../../spec/2-link-layer.md)) |
| proto | `bust4_proto` | link | `bust4/proto/*.h` | DMP requests and replies (chapter [4](../../spec/4-dmp.md)), DEP commands and events (chapter [3](../../spec/3-dep.md)), descriptors (§4.5), receiver records (chapter [6](../../spec/6-radio-receiver.md)), names, product recognition (§5.1), one-line decoding, the safety floor and register classes (§9.1) |
| transport | `bust4_transport` | link, proto | `bust4/transport/bus.h`, `blocking.h` | The sans-I/O bus engine and a blocking adapter |
| roles | `bust4_roles` | link, proto, transport | `bust4/roles/*.h` | `CuClient`, `OxiClient`, `KeyTracker`, `Emulator` |
| console | `bust4_console` | all of the above | `bust4/console/*.h` | The Gate Console service: its REST API, apart from any HTTP server |

The tables of commands, registers and enumerations are generated from the spec's own tables:
`tools/gen_tables.py spec/ > lib/src/proto/tables.inc`. Never edit `tables.inc` by hand; `tests/run.sh` fails when it
is stale.

## The bus engine

`transport::Bus` is sans-I/O and single-threaded: no threads, locks, sleeps or clocks inside. The host:

1. feeds received bytes with a timestamp (`feed`),
2. asks for a frame to send when the line is free (`poll_tx`) and reports it sent (`sent`),
3. calls `tick` for timeouts, and gets results through callbacks, on its own thread.

The engine keeps one transmit queue with the Stop first (a Stop drops queued motion commands), waits for a quiet
line, filters the echo of its own frames, matches replies, reads paged registers and retries reads. The same core runs
from an ESPHome task, a Linux thread or a test with a virtual clock. `transport::Blocking` wraps it for task-based
code: one I/O task runs the steps, other threads call and wait.

[examples/host-demo](../../examples/host-demo/main.cpp) is the whole loop in about 100 lines, against the simulator.

## Safety

Two parts:

- **The floor**, in the engine, decided per frame at the moment of transmit (`proto::never_send`). Its absolute class
  is lifted by nothing: bootloader frames and 00/F0, invalid frames, and malformed DMP messages. Its protected class,
  the 04/13 and 04/11 SETs (spec [§9.1](../../spec/9-behaviour-notes.md#91-operations-that-can-damage-an-installation)),
  is refused unless a policy lifts it (only the console's raw send does).
- **The policy**, a hook each user of the bus sets (`transport::Policy`): writes are denied unless the caller's policy
  names them. `transport::ReadOnly` allows reads only. The register classes (never read, dangerous, secret, never shown) come from
  the spec's tags through the generator, plus one small tool-policy table in `lib/src/proto/safety.cpp`, each row
  citing the spec section that motivates it.

Values written through the roles are checked against the register's descriptor read from the unit, never against a
hard-coded size, range or list.

## Roles

| Class | Header | Does |
|---|---|---|
| `CuClient` | `roles/cu.h` | Discovery, identity, status, run commands, state and movement events, registers through their descriptors, the menu, go to position, the self-test SET (§5.2) |
| `OxiClient` | `roles/oxi.h` | Receiver remote memory, learn mode, memory erase (§6.12), configuration word, PIN, coding type, whether the keys and certificates are set (never their values) (chapter 6). One client per receiver |
| `KeyTracker` | `roles/keys.h` | Key frames to press, hold and release (spec [§3.6](../../spec/3-dep.md#36-radio-key-events)); pure, no bus |
| `Emulator` | `roles/emulator.h` | Plays the control unit for a receiver on a bus without one (spec [§6.10](../../spec/6-radio-receiver.md#610-receiver-start-up)); listens first and goes silent when a real control unit is heard |

Each client runs one operation at a time, in order; commands and the Stop skip that queue. The protocol has no
sequence numbers (spec [§4.2](../../spec/4-dmp.md#42-messages)): a late reply to an earlier identical request can be
taken for the current one; matching narrows this, it cannot rule it out.

## Building

CMake 3.21 or later, a C++17 compiler.

```cmake
add_subdirectory(path/to/bust4)        # BUST4_TESTS is off when not the top-level project
target_link_libraries(app PRIVATE bust4_roles)
```

`lib/library.json` describes the library for PlatformIO-style builds; the ESPHome component compiles it from the
repository directly.

## Simulator

`sim/` (target `bust4_sim`, CMake option `BUST4_SIM`) is test support, never part of `lib/`: a simulated control unit
(swing, sliding, barrier) and receiver with made-up products and synthetic identities. It shares the library's reading
of the spec, so passing against it shows the code agrees with that reading, not that real hardware does. The ESPHome
component uses it on the host platform (`simulator:`).

## Tests

`tests/run.sh` builds everything with ASan and UBSan and `-Werror`, runs the host tests (link, proto, frame vectors,
transport, simulator, roles, console, the REST API through a test HTTP server, the web page), builds the host demo as
an outside project, and checks the layers, the generated tables, the licence headers and the documentation links. With
ESPHome installed (`ESPHOME=<its executable>` or on `PATH`) it also runs the end-to-end tests in `tests/e2e/`:
configuration checks, and the component on the ESPHome host platform against the simulator over the native API.
