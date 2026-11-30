# BusT4 protocol specification

BusT4 is the wired bus used by Nice gate and door automation. It links control units, plug-in radio receivers, programming tools, interfaces and power supplies. This repository is an independent, open specification of that bus.

> **Safety.** BusT4 can move a gate and can erase its configuration. A gate or door can injure or kill. Read [§9.1](9-behaviour-notes.md#91-operations-that-can-damage-an-installation) before transmitting anything, and keep the automation in view when sending motion commands.

## Contents

| Chapter | Covers |
|---|---|
| [1. Physical layer](1-physical-layer.md) | Voltages, wiring, connectors, line behaviour |
| [2. Link layer](2-link-layer.md) | Break, frame format, checksums, addressing, timing |
| [3. DEP](3-dep.md) | Commands and events |
| [4. DMP](4-dmp.md) | Register access, descriptors, menus, discovery |
| [5. Registers](5-registers.md) | Standard, control unit and power supply registers |
| [6. Radio receiver](6-radio-receiver.md) | Remote memory, learning, keys, configuration |
| [7. Enumerations](7-enumerations.md) | States, causes, fault codes, value lists |
| [8. Diagnostics](8-diagnostics.md) | Status, log and diagnostic pages |
| [9. Behaviour notes](9-behaviour-notes.md) | Hazards, quirks and practical tips |
| [10. Firmware update](10-firmware-update.md) | Bootloader frames and the update sequence |
| [Appendix A](appendix-a-family-formats.md) | Register formats per control-unit product |
| [Appendix B](appendix-b-unconfirmed.md) | Assignments with unconfirmed use |

## Status

Functions tagged `TESTED` have been tested in production on a Nice HOPP HO7124 control unit (firmware CMA00m) with a Nice OXILR radio receiver (firmware AK01b). Anything without that tag has not been tested.

## Tags

| Tag | Meaning |
|---|---|
| `TESTED` | Tested in production, see [Status](#status). |
| `UNKNOWN` | The meaning or encoding is not known. |
| `UNCONFIRMED` | Applies to everything in [Appendix B](appendix-b-unconfirmed.md). Support and meaning are not established, and entries may not be safe to send. |
| `DANGER` | Can move the automation, lose configuration or make a device unusable. |

The **reference set** is the ten control-unit profiles, covering nine products, listed in [Appendix A](appendix-a-family-formats.md). A control unit outside this set may differ.

## Conventions

- Bytes are hexadecimal unless marked otherwise. `04/80` means device `04`, register `80`.
- Multi-byte values are big-endian unless stated otherwise.
- MUST, SHOULD and MAY are used as in RFC 2119.

## Disclaimer

This is an independent work. It is not affiliated with, endorsed by or supported by Nice S.p.A. Nice, BusT4, BlueBus, Oview, OXI, HOPP and other product names are trademarks of their respective owners and are used only to identify compatible equipment.

This specification comes with no warranty. You use it at your own risk, and you are responsible for the safety and regulatory compliance of any installation you connect to.

## License

Licensed under the [Apache License, Version 2.0](../LICENSE).
