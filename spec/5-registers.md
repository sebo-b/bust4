# 5. Registers

**A register's size, range, unit and value list differ between products.** Where a register has a descriptor, read it ([§4.5](4-dmp.md#45-discovery)) before interpreting or writing a value. [Appendix A](appendix-a-family-formats.md) lists the formats by product.

"Profiles" counts the members of the reference set that implement the register. Menu headings and power supply registers show a dash. See the [tags](README.md#tags). Assignments with unconfirmed use are in [Appendix B](appendix-b-unconfirmed.md).

A SET on a real control unit changes a live installation. Writes take effect immediately.

## 5.1 Device 00: standard

| Reg | Name | Profiles | Status | Description |
|---|---|---|---|---|
| `01` | Address | 10/10 |  | Device address byte (series/network, 0–63). |
| `02` | Endpoint | 10/10 |  | Device endpoint byte. |
| `03` | Multicast | 10/10 |  | Multicast address. Encoding `UNKNOWN`. |
| `04` | Profile (WHO) | 10/10 | `TESTED` | Reply data is the device type: `04` control unit, `0A` radio receiver. Answered by every device, also on broadcast. |
| `07` | MAC | 10/10 | `TESTED` | Device identifier, 4 bytes on the tested control unit. |
| `08` | Maker | 10/10 | `TESTED` | Manufacturer string. |
| `09` | Product | 10/10 | `TESTED` | Product string. |
| `0A` | Hardware version | 10/10 | `TESTED` | Hardware version string. |
| `0B` | Firmware version | 10/10 | `TESTED` | Firmware version string. |
| `0C` | Description | 10/10 | `TESTED` | Free-text description. Reads `Radio 0` on OXILR. |
| `0F` | Information menu | – | `TESTED` | Implemented by receivers. Lists device-information registers as menu entries, see [§6.1](6-radio-receiver.md#61-identity). |
| `10` | Menu | 10/10 |  | Menu tree, paged. See [§4.6](4-dmp.md#46-menu-tree). |
| `12` | Function authorization | 10/10 |  | Purpose `UNKNOWN`. |
| `13` | Installer password | 10/10 |  | Installer password. Encoding `UNKNOWN`. |
| `14` | User password | 10/10 |  | User password. Encoding `UNKNOWN`. |
| `20` | Product code | 8/10 | `TESTED` | Long product code string. |
| `23` | Paired PSU address | 3/10 |  | Address of the paired power supply. |
| `24` | Paired PSU endpoint | 3/10 |  | Endpoint of the paired power supply. |
| `F0` | Bootloader entry | 10/10 |  | `DANGER` A SET reboots the device into its bootloader. See [chapter 10](10-firmware-update.md). |

### Recognising HO7124

Some behaviour in this specification differs between HO7124, its older firmware and other products. A control unit (`00/04` = `04`) is recognised by its hardware version (`00/0A`) and firmware version (`00/0B`). Compare the hardware version without regard to case.

| Product | `00/0A` | `00/0B` | Status |
|---|---|---|---|
| HO7124 | `625D2a` | Starts with `CMA` | `TESTED` |
| HO7124 (older firmware) | `625ar00` or `625ar01` | `CM06`, `CM08`, `CM12` or `CM13` | |
| SPOP7124 | `625ar00` or `625ar01` | `CM09D` | |

The hardware version alone does not separate older HO7124 firmware from SPOP7124. `00/07` and `00/20` differ per unit and do not identify a product.

## 5.2 Device 04: control unit

### Semantics common to positions

On current HO7124 firmware, `04/11`, `12` and `13` are raw encoder counts. `04/1B`–`1D`, `24` and `25` are a percentage of that leaf's maximum and are not rescaled when `12` changes. Older HO7124 firmware uses 2-byte pulse values for these, see [Appendix A](appendix-a-family-formats.md).

Speed and force registers are global on HO7124, not per leaf.

| Reg | Name | Profiles | Status | Description |
|---|---|---|---|---|
| `00` | Automation type | 10/10 | `TESTED` | 1 sliding, 2 sectional, 3 swing, 4 barrier, 5 up-and-over. |
| `01` | Automation status | 10/10 | `TESTED` | State, flags and last result. See [§8.1](8-diagnostics.md#81-automation-status-0401). |
| `03` | Configuration string | 8/10 | `TESTED` | Board configuration text, 8–9 bytes. |
| `05` | Search devices | 1/10 |  | Trigger. |
| `06` | Function mode | 1/10 |  | List of function modes. |
| `08` | Supported commands | 10/10 |  | INFO reply lists the DEP commands the device accepts. See [§3.2](3-dep.md#32-commands). |
| `0A` | Search BlueBus devices | 8/10 |  | `DANGER` Trigger, SET `01` starts the search at once. |
| `0B` | Search positions | 8/10 | `TESTED` | `DANGER` Trigger, SET `01` starts learning at once, and the gate moves. SET `00` during a search aborts it and erases the positions. Learning also resets phase shift and deceleration positions to their defaults. |
| `0C` | Delete parameters | 10/10 |  | `DANGER` SET selects what is erased: 0 nothing, 1 positions, 2 BlueBus devices and STOP input, 3 functions, 4–6 family specific, `7D` everything. The automation is stopped first. May act and still answer `F2`. |
| `0D` | Installation type | 2/10 |  | Text or list, family specific. |
| `0F` | Go to position | 5/10 |  | `DANGER` A SET starts a manoeuvre to a target position. See [Go to position](#go-to-position-040f). |
| `10` | Transformation ratio | 9/10 |  | Divides type-`25` positions for display. Reads `00 01` on HO7124 and MC800. |
| `11` | Current position | 10/10 | `TESTED` | Live position, per leaf on two-motor units. Raw counts on HO7124. `DANGER` On older HO7124 firmware a SET overwrites the live position. |
| `12` | Maximum opening position | 10/10 | `TESTED` | Learned open limit, per leaf. HO7124 accepts any 16-bit value. |
| `13` | Maximum closing position | 10/10 | `TESTED` | Closed limit. GET reads 0 on current HO7124 firmware. `DANGER` On that firmware a SET wipes the learned open limit. Older HO7124 firmware can act on a SET and still answer `F2`. |
| `16` | Out-of-service status | 1/10 |  | Installer-managed out-of-service state. Returns to service after the `17` period. |
| `17` | Out-of-service period | 1/10 |  | Seconds until the unit returns to service with no trigger. |
| `18` | Opening position | 6/10 |  | Position, per leaf. |
| `19` | Closing position | 3/10 |  | Position, per leaf. |
| `1B` | Partial open position 1 | 4/10 | `TESTED` | Per leaf. On current HO7124 firmware, % of that leaf's maximum, not rescaled when `12` changes and not range-checked. |
| `1C` | Partial open position 2 | 4/10 | `TESTED` | As `1B`. |
| `1D` | Partial open position 3 | 4/10 | `TESTED` | As `1B`. |
| `20` | Intermediate position | 1/10 |  | Position. |
| `21` | Intermediate position 1 | 4/10 |  | Position, mm on sliding units. |
| `22` | Intermediate position 2 | 3/10 |  | Position. |
| `23` | Intermediate position 3 | 3/10 |  | Position. |
| `24` | Deceleration position, opening | 9/10 | `TESTED` | Per leaf. On current HO7124 firmware, % of that leaf's maximum, 0–50, not range-checked. Reset by position learning. |
| `25` | Deceleration position, closing | 9/10 | `TESTED` | As `24`. |
| `28` | Phase shift, opening | 4/10 | `TESTED` | Delay of motor 2 relative to motor 1. Reset by position learning. |
| `29` | Phase shift, closing | 4/10 | `TESTED` | Delay of motor 1 relative to motor 2. Reset by position learning. |
| `2A` | Discharge, opening | 5/10 | `TESTED` | Reverse pulse after opening, per leaf on HO7124, ms. |
| `2B` | Discharge, closing | 7/10 | `TESTED` | Reverse pulse after closing, per leaf on HO7124, ms. |
| `30` | Two-motor operation | 1/10 |  | On/off. |
| `31` | Brief inversion amount | 9/10 | `TESTED` | Length of the short reverse after an event. Time or angle, family specific. |
| `34` | Balancing | 2/10 |  | Level or %. |
| `37` | Force time | 5/10 |  | Duration of forced operation. |
| `38` | Sensitivity management | – |  | Menu heading. Holds no value. |
| `39` | Obstacle sensitivity | 3/10 |  | On/off on the products that implement it. |
| `3A` | Sensitivity, opening | 6/10 |  | Level or %. |
| `3B` | Sensitivity, closing | 6/10 |  | Level or %. |
| `3D` | Deceleration sensitivity, opening | 5/10 |  | Level or %. |
| `3E` | Deceleration sensitivity, closing | 5/10 |  | Level or %. |
| `40` | Speed management | – |  | Menu heading. Holds no value. |
| `41` | Cruise speed | 3/10 |  | Level or %. |
| `42` | Speed, opening | 8/10 | `TESTED` | Level 1–6 on HO7124 and MC824H, global on HO7124. Other products use other scales. |
| `43` | Speed, closing | 8/10 | `TESTED` | As `42`. |
| `44` | Deceleration speed | 1/10 |  | %. |
| `45` | Slow speed, opening | 8/10 | `TESTED` | Level or %. |
| `46` | Slow speed, closing | 8/10 | `TESTED` | Level or %. |
| `47` | Force management | – |  | Menu heading. Holds no value. |
| `48` | Force mode | 1/10 |  | List. |
| `49` | Cruise force | 1/10 |  | %. |
| `4A` | Force, opening | 9/10 | `TESTED` | Level 1–8 on HO7124 and MC824H, per motor on MC824H. Other products use other scales. |
| `4B` | Force, closing | 9/10 | `TESTED` | As `4A`. |
| `4C` | Deceleration force | 1/10 |  | %. |
| `4D` | Slow force, opening | 6/10 | `TESTED` | Level or %. |
| `4E` | Slow force, closing | 6/10 | `TESTED` | Level or %. |
| `4F` | Manual force | 1/10 |  | Per-motor level. |
| `50` | Output | 1/10 |  | Output function list. See [§7.8](7-enumerations.md#78-output-functions). |
| `51` | Output 1 function | 10/10 | `TESTED` | Output function list. |
| `52` | Output 2 function | 8/10 | `TESTED` | Output function list. |
| `53` | Output 3 function | 2/10 |  | Output function list. |
| `5A` | Electric lock time | 9/10 | `TESTED` | Time. |
| `5B` | Courtesy light time | 10/10 | `TESTED` | Seconds. |
| `5C` | Suction cup time | 6/10 |  | Time. |
| `5E` | Acceleration | 1/10 |  | %. |
| `5F` | Deceleration | 2/10 |  | % or time. |
| `60` | Command mode | 1/10 |  | On/off. |
| `61` | Step-by-step mode | 10/10 | `TESTED` | Command-mode list, see [§7.7](7-enumerations.md#77-command-modes). |
| `62` | Partial-open mode | 9/10 | `TESTED` | Command-mode list. |
| `63` | Open mode | 9/10 | `TESTED` | Command-mode list. |
| `64` | Close mode | 10/10 | `TESTED` | Command-mode list. |
| `65` | Stop mode | 5/10 |  | Command-mode list. |
| `66` | Photo inversion delay | 1/10 |  | Time. |
| `68` | Photo close mode | 5/10 |  | Command-mode list. |
| `69` | Photo open mode | 5/10 |  | Command-mode list. |
| `6A` | Photo 3 mode | 3/10 |  | Command-mode list. |
| `6B` | Halt during opening mode | 10/10 |  | Command-mode list. |
| `6C` | Halt during closing mode | 10/10 |  | Command-mode list. |
| `6D` | Photo 1 mode | 3/10 |  | Command-mode list. |
| `6F` | Emergency mode | 1/10 |  | Command-mode list. |
| `71` | Input 1 function | 9/10 | `TESTED` | DEP command list. Also accepts the input-only functions in [§3.2](3-dep.md#32-commands). |
| `72` | Input 2 function | 9/10 | `TESTED` | As `71`. |
| `73` | Input 3 function | 6/10 |  | As `71`. |
| `74` | Input 4 function | 1/10 |  | As `71`. |
| `75` | Auxiliary input type | 1/10 |  | Family specific text list, for example limit switch or photocell. |
| `78` | Obstacle reversal mode, opening | 5/10 |  | Command-mode list. |
| `79` | Obstacle reversal mode, closing | 5/10 |  | Command-mode list. |
| `80` | Automatic close | 10/10 | `TESTED` | On/off. |
| `81` | Pause time | 10/10 | `TESTED` | Seconds before automatic close. |
| `83` | Close after photo | – |  | Menu heading. Holds no value. |
| `84` | Reclose after photo | 10/10 | `TESTED` | On/off. |
| `85` | Reclose-after-photo time | 9/10 | `TESTED` | Seconds. |
| `86` | Reclose-after-photo mode | 5/10 |  | 16 open fully, 17 open until photo clears. |
| `87` | Always close | – |  | Menu heading. Holds no value. |
| `88` | Always close | 10/10 | `TESTED` | On/off. |
| `89` | Always-close time | 8/10 | `TESTED` | Seconds. |
| `8A` | Always-close mode | 8/10 | `TESTED` | 32 close, 33 save closure. |
| `8B` | Stand-by | – |  | Menu heading. Holds no value. |
| `8C` | Stand-by | 9/10 | `TESTED` | On/off. See the bus-power note in [§9.4](9-behaviour-notes.md#94-power-and-stand-by). |
| `8D` | Stand-by time | 10/10 | `TESTED` | Delay before entering stand-by. |
| `8E` | Stand-by mode | 8/10 | `TESTED` | 48 BlueBus, 49 safety, 50 all, 56 all with Wi-Fi kept on. |
| `8F` | Torque | – |  | Menu heading. Holds no value. |
| `90` | Starting torque | 6/10 |  | On/off. |
| `91` | Starting torque time | 6/10 |  | Tenths of a second. |
| `92` | Lock release stroke | 2/10 |  | On/off. When on, a brief closing push before opening from closed, to free an electric lock. |
| `93` | Pre-flashing | – |  | Menu heading. Holds no value. |
| `94` | Pre-flashing | 10/10 | `TESTED` | On/off. |
| `95` | Pre-flashing time, open | 10/10 | `TESTED` | Time. |
| `96` | Inversion type | 1/10 |  | On/off, brief or complete. |
| `98` | Slave mode | 1/10 |  | On/off. |
| `99` | Pre-flashing time, close | 10/10 |  | Time. |
| `9A` | Block automation | 8/10 | `TESTED` | On/off. |
| `9C` | Key lock | 9/10 | `TESTED` | On/off. |
| `A2` | Decelerations | 1/10 |  | On/off. |
| `A3` | Invert movement direction | 4/10 |  | On/off. |
| `A4` | Amperometric exclusion position | 8/10 | `TESTED` | Zone near the stops where the current limiter is excluded. Per leaf on HO7124, clamped to that leaf's maximum. |
| `A7` | Maximum work time | 5/10 |  | Seconds. |
| `AA` | Reserved 1 | 1/10 |  | Purpose `UNKNOWN`. |
| `AF` | Photocell exclusion position | 2/10 |  | Position. |
| `B0` | Maintenance management | 3/10 |  | 4 manual, 5 automatic. |
| `B1` | Maintenance alarm threshold | 10/10 | `TESTED` | Manoeuvre count that raises the maintenance warning. |
| `B2` | Maintenance counter | 10/10 | `TESTED` | Manoeuvres since the last maintenance reset. |
| `B3` | Total manoeuvre counter | 5/10 |  | Lifetime count. |
| `B4` | Delete maintenance counter | 10/10 |  | Trigger, SET `01` clears `B2`. |
| `D0` | BlueBus device diagnostics | 8/10 | `TESTED` | See [§8.3](8-diagnostics.md#83-bluebus-devices-04d0). |
| `D1` | Input/output diagnostics | 10/10 | `TESTED` | See [§8.4](8-diagnostics.md#84-inputs-and-outputs-04d1). |
| `D2` | Hardware diagnostics | 10/10 | `TESTED` | See [§8.5](8-diagnostics.md#85-hardware-values-04d2). |
| `DA` | Fault log, last 8 entries | 8/10 | `TESTED` | See [§8.2](8-diagnostics.md#82-manoeuvre-log-04da). |
| `DB` | Advanced status | 1/10 |  | On MC824H takes a selector byte (0 or 1) and returns it with a 16-bit value. It is not a log. |
| `DC` | Test log 1 | 2/10 |  | Purpose `UNKNOWN`. |
| `DD` | Test log 2 | 1/10 |  | Purpose `UNKNOWN`. |
| `DE` | Self-test | 5/10 |  | Power self-test: its result, and a SET starts it. See [Self-test](#self-test-04de). |
| `DF` | Test log 4 | 1/10 |  | Purpose `UNKNOWN`. |
| `E3` | Automatic force, slow-down minimum | 1/10 |  | Per motor on MC800. |
| `EF` | Test 4 | 1/10 |  | Purpose `UNKNOWN`. |
| `F0` | Installation | – |  | Menu heading. Holds no value. |
| `F1` | Main parameters | – |  | Menu heading. Holds no value. |
| `F2` | Advanced parameters | – |  | Menu heading. Holds no value. |
| `F3` | Positions | – |  | Menu heading. Holds no value. |
| `F4` | Security | – |  | Menu heading. Holds no value. |
| `F5` | Maintenance | – |  | Menu heading. Holds no value. |
| `F6` | Diagnostics | – |  | Menu heading. Holds no value. |
| `F7` | Options | – |  | Menu heading. Holds no value. |
| `F8` | Inputs setup | – |  | Menu heading. Holds no value. |
| `F9` | Outputs setup | – |  | Menu heading. Holds no value. |
| `FA` | Commands setup | – |  | Menu heading. Holds no value. |
| `FB` | Password | – |  | Menu heading. Holds no value. |
| `FC` | Level compensation | – |  | Menu heading. Holds no value. |
| `FD` | Loop detector | – |  | Menu heading. Holds no value. |
| `FE` | Inverter | – |  | Menu heading. Holds no value. |

### Go to position (`04/0F`)

Implemented by MC824H, RB500HS, SO2000, S4BAR and SN6041. Other products answer `FD`. The register has no descriptor and is in no menu.

SET data is 6 bytes:

| Byte | Meaning |
|---|---|
| 0 | `00`. Not used. |
| 1 | Mode. `00` goes to the target. Other values are `UNKNOWN` and some issue run commands. MUST be `00`. |
| 2–3 | Target of leaf 1, big-endian, 0–1000 |
| 4–5 | Target of leaf 2, big-endian, 0–1000. `FFFF` = no target for this leaf. |

- The target is in tenths of a percent of that leaf's learned travel: 0 is closed, 1000 is open (`04/12`). It is not divided by `04/10`.
- Single-leaf units use bytes 2–3. Send `FFFF` in bytes 4–5.
- A tool MUST NOT send a target above 1000. MC824H refuses it with a status not listed in [§4.3](4-dmp.md#43-status-codes). The others answer `00` and do nothing. On SN6041, `FFFF` in bytes 2–3 is not a target: it issues a run command.
- A unit without learned positions, or not ready, also answers `00` and does nothing. A status of `00` does not mean the gate moves. Confirm by the state and movement events ([§3.4](3-dep.md#34-state-event), [§3.5](3-dep.md#35-movement-event)) or by reading `04/11`.
- The SET starts an ordinary manoeuvre. A Stop (`02`) stops it. Whether the unit keeps the target after a Stop is `UNKNOWN`.
- A GET is safe. It returns 6 bytes, the current position of each leaf in the same 0–1000 scale, with `FFFF` in bytes 4–5 on single-leaf units. It is not the last target. On RB500HS the GET is reversed: 0 is open, 1000 is closed. The SET is not.

### Self-test (`04/DE`)

Present and writable on HO7124, read-only on some products, absent on older HO7124 firmware.

A GET returns 1 byte, the state of the last self-test:

| Value | State |
|---|---|
| 0 | Not run |
| 1 | Measuring |
| 2 | Passed |
| 3 | Failed |

On MC800 the GET returns 2 bytes, one per stage. Firmware `CHA00b` read `00 00`. The meaning of each byte's values on MC800 is `UNKNOWN`.

A SET with no data starts the test, which measures the power supply in two stages. It does not start while a manoeuvre runs: it waits until the automation is stopped. The gate does not move. A GET is safe.

Status: the MC800 GET `TESTED` on firmware `CHA00b`; the rest not `TESTED`.

## 5.3 Device 11: power supply

The power supply answers on its own bus address. See `00/23` and `00/24` on the control unit.

| Reg | Name | Profiles | Status | Description |
|---|---|---|---|---|
| `01` | Power-switch errors | – |  | Encoding `UNKNOWN`. |
| `02` | PSU status | – |  | 0 idle, 1 supplying, 2 charging, 3 charged. |
| `03` | Charge-current read error | – |  | Encoding `UNKNOWN`. |
| `04` | Charger IC error | – |  | Encoding `UNKNOWN`. |
| `05` | Charge count | – |  | Big-endian. |
| `06` | Discharge count | – |  | Big-endian. |
| `07` | Undervoltage count | – |  | Big-endian. |
| `08` | Reset counters | – |  | Trigger. |
| `09` | Time to recharge | – |  | Encoding `UNKNOWN`. |
| `10` | Time in charge | – |  | Encoding `UNKNOWN`. |
| `11` | Model provisioning | – |  | `DANGER` Defines the power supply model. A SET may change how the unit works. A tool MUST NOT write it. |
| `12` | Voltages | – |  | One or more measured voltages. Count, size and unit `UNKNOWN`. |
| `13` | Battery temperature | – |  | Size and unit `UNKNOWN`. |
| `14` | Charge percentage | – |  | %. |
| `15` | Battery type | – |  | 0 unconfigured, 1 PSS124, 2 PSS324, 3 PRS300, 4 PRS100. |
| `80` | Unnamed | 3/10 |  | Present on three profiles. Purpose `UNKNOWN`. |

The power supply's descriptors give the size and unit of its registers ([§4.5](4-dmp.md#45-discovery)). The names and lists of `01`–`15` are not `TESTED`.

Device `0A` is described in [chapter 6](6-radio-receiver.md).
