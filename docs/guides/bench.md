# Bench setups

> Setups for trying the stack without a gate. A receiver wired to an ESP32 on the bench:
> [receiver.md](receiver.md#wiring-a-receiver-on-one-gpio).

## What you need

- No hardware: a Linux or macOS machine with ESPHome 2026.11.0 or later, for the simulator.
- Optionally a plain ESP32 devkit, for the generic Gate Console firmware.

## The simulator

The component runs on the ESPHome host platform with the library's simulator as the bus. Nothing is wired and
nothing can move; the simulator shares the library's reading of the spec, so it shows that the parts agree with each
other, not with real hardware.

- [gate-host-sim.yaml](../../examples/gate-host-sim.yaml): role `tool`, a simulated control unit and receiver.
  `-s sim swing` (default), `sliding` or `barrier` picks the control unit.
- [oxilr-host-sim.yaml](../../examples/oxilr-host-sim.yaml): role `control_unit`, a simulated receiver
  (`-s sim with_control_unit` adds a control unit, which the role then refuses).

### YAML

Use the examples as they are; they include the component from the repository with `type: local`.

### First test

```sh
esphome -s sim barrier compile examples/gate-host-sim.yaml
# then run the program the compile prints and connect Home Assistant or aioesphomeapi to port 6053
```

`tests/e2e/gate_host_sim.py` and `tests/e2e/oxilr_host_sim.py` drive them over the native API; the `bust4.simulate_*`
actions ([reference](../reference/bust4.md#actions)) press keys and add or silence a control unit.

## The generic firmware on a devkit

[gate-console-devkit.yaml](../../examples/gate-console-devkit.yaml) is the generic
[Gate Console](../reference/gate_console.md#generic-firmware) for a plain ESP32 devkit.

### Wiring

Nothing needs wiring. Its bus lines are GPIO21 (TX) and GPIO18 (RX), as in the other examples' bench builds.

- BOOT (GPIO0) is the console's button. GPIO0 is a strap pin, so a button held while the unit starts is ignored
  until it is released. A 5 s hold opens the temporary access point, 10 s is a factory reset, and a hold past 30 s
  does nothing on release.
- The devkit's on-board LED (GPIO2, active HIGH) is the status LED: off on a network, solid while the access point
  is up, slow blink with neither.

### First test

Flash it over USB, erase the flash first so the first boot really is the first boot, then follow the first-boot and
Device tab walkthrough in [bidi-wifi.md](bidi-wifi.md#the-generic-gate-console-firmware): the access point is
`gate-console-devkit`, the password `gate_admin`, and a phone lands in the console. The bus stays quiet on a
devkit until something is wired to its pins, so motion commands go nowhere; the console's network, button and
update behaviour can be checked on its own.

```sh
esphome run examples/gate-console-devkit.yaml --device /dev/ttyUSB0
```

## What is untested

The generic firmware ran on an ESP32 devkit: first boot and setup from a phone, the access point and login settings,
the button and LED, and an upload that stays across resets. Untested: the access point closing by itself after its
timeouts, the fallback access point coming up after a network loss, and a Stop with a bus wired.
