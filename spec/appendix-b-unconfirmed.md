# Appendix B: unconfirmed assignments

These are possible code assignments whose support or meaning has not been confirmed. They have not been tested. DEP commands listed here are not advertised by the reference control-unit profiles. Receiver entries are absent from the tested receiver. Absence from this reference set does not establish absence from other products.

Inclusion does not establish that a device supports an entry, that the stated meaning is correct, or that it is safe to send. A tool MUST NOT probe or write anything based only on this appendix. A decoder MAY show the possible meaning when it sees one of these codes.

Encodings are unknown unless stated.

## B.1 DEP commands

| Code | Possible meaning |
|---|---|
| `08` | Partial close 1 |
| `09` | Partial close 2 |
| `0A` | Partial close 3 |
| `1D` | Loop input on |
| `1E` | Loop input off |
| `28` | Emergency command |
| `29` | Interlocking stop |
| `2A` | SBA sensor |
| `30` | Production test step-by-step |
| `31` | Buzzer test |
| `41` | Courtesy light off |
| `42` | Courtesy light on |

## B.2 Device 00: standard

| Reg | Possible meaning | Notes |
|---|---|---|
| `00` | Root menu |  |
| `05` | Buffer size |  |
| `11` | Information function |  |
| `21` | Wi-Fi MAC |  |
| `22` | Wi-Fi setup code |  |

## B.3 Device 04: control unit

| Reg | Possible meaning | Notes |
|---|---|---|
| `02` | Slave automation status |  |
| `04` | Modular board version | Possibly modular control units. |
| `07` | Radio controls Mode II |  |
| `09` | Activate receiver |  |
| `14` | Installation force | Possibly force during position learning, 1 opening, 2 closing. |
| `15` | Installation speed | Possibly speed during position learning, 1 opening, 2 closing. |
| `1A` | Person-open position |  |
| `1E` | Realignment position | Possibly a position reached in open before closing during realignment. |
| `1F` | Open tolerance | Possibly a limit-switch stop tolerance for "gate open". |
| `26` | Deceleration position, intermediate |  |
| `27` | Delete intermediate deceleration | Possible trigger. |
| `2C` | Discharge management, opening |  |
| `2D` | Discharge management, closing |  |
| `2E` | Position recovery after sensitive edge |  |
| `2F` | Reset encoder | Possible trigger. |
| `32` | Initial deceleration, opening |  |
| `33` | Initial deceleration, closing |  |
| `35` | Braking level |  |
| `36` | Brake mode |  |
| `3C` | Deceleration sensitivity |  |
| `3F` | Delete maps | Possible trigger for erasing force maps. |
| `54` | Output 4 function | Possibly the output function list. |
| `55` | Output 5 function | Possibly the output function list. |
| `56` | Output 6 function | Possibly the output function list. |
| `58` | SCA time |  |
| `59` | Flash time |  |
| `5D` | BlueBus traffic light mode |  |
| `67` | Safety-edge inversion delay |  |
| `6E` | Halt during pre-closing mode |  |
| `70` | Input |  |
| `76` | Reversals on obstacle, opening |  |
| `77` | Reversals on obstacle, closing |  |
| `7A` | Reclose-after-photo input mode |  |
| `7B` | Pause-time input mode |  |
| `7C` | Input 5 function | Possibly as `71`. |
| `7D` | Input 6 function | Possibly as `71`. |
| `7F` | Buzzer enable | Possibly on/off. |
| `82` | Automatic working 1 |  |
| `97` | Sensitive edge compensation |  |
| `9B` | Internal radio switch | Possibly on/off, 1 = radio off. |
| `9D` | Weight |  |
| `9E` | Heating |  |
| `9F` | Anti-burglary mode |  |
| `A0` | Always invert |  |
| `A1` | Wi-Fi module present |  |
| `A5` | Pulses per mapping segment |  |
| `A6` | Disable control |  |
| `A8` | Emergency mode |  |
| `A9` | Test mode |  |
| `AB` | Reserved 2 |  |
| `AC` | Minimum frequency | Possibly for inverter units. |
| `AD` | Inverter mode |  |
| `AE` | Emergency deceleration |  |
| `B5` | Sensitivity intervention time |  |
| `B6` | I/O expansion board | Possibly modular control units. |
| `B7` | Modular board variant | Possibly modular control units, European or UL325 version. |
| `B8` | Radio code management |  |
| `B9` | Courtesy light management |  |
| `BA` | Built-in radio: code in memory | Possible counterpart of `0A/25` on a built-in radio. |
| `BB` | Built-in radio: codes configuration | Possible counterpart of `0A/41` on a built-in radio. |
| `BC` | Built-in radio: activation | Possible counterpart of `0A/26` on a built-in radio. |
| `BD` | Built-in radio: stored-remote counters | Possible count of stored remotes. |
| `BE` | Built-in radio: supported protocols | Possible bitmask of radio protocols. |
| `BF` | Built-in radio: enabled protocols | Possible bitmask of radio protocols. |
| `C1` | Advanced enablement session | Possible session challenge. |
| `CD` | Ground impact sensitivity | Possibly the sensitivity used to detect the door reaching the ground. |
| `CE` | Ground impact force | Possibly the force used when no mechanical stops are fitted. |
| `CF` | Installation speed |  |
| `D3` | Other diagnostics |  |
| `D4` | Inverter diagnostics |  |
| `D5` | Visual diagnostics |  |
| `D6` | Modular state diagnostics |  |
| `E0` | Minimum automatic force |  |
| `E1` | Maximum automatic force |  |
| `E2` | Automatic force, slow-down maximum |  |
| `E4` | Loop sensitivity |  |
| `E5` | Loop calibration |  |
| `E6` | Loop supply |  |
| `E7` | Loop working enable |  |
| `E8` | Loop working mode |  |
| `E9` | Loop recalibration time |  |
| `EA` | Loop activation mode |  |
| `EB` | Loop activation time |  |
| `EC` | Loop burglary function |  |
| `ED` | Loop frequency |  |
| `EE` | Pressure test |  |

## B.4 Device 0A: radio receiver

| Reg | Possible meaning | Notes |
|---|---|---|
| `08` | Output status | Possibly newer receivers. |
| `09` | Send command to output | Possibly newer receivers. |
| `30` | Memory access |  |
| `42` | Radio code group enabled |  |
| `48` | Timer 1 |  |
| `49` | Timer 2 |  |
| `55` | Low-power radio network alias |  |
| `56` | Low-power radio network binding list |  |
| `60` | Low-power radio network forwarding |  |
| `6F` | Session challenge |  |
| `70` | Stored-remote counters | Possible total and per-protocol count. |
| `71` | Supported radio protocols | Possible bitmask of protocol ids. |
| `72` | Enabled radio protocols | Possible bitmask of protocol ids. |
