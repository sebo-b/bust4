# 3. DEP: commands and events

DEP (`PROTO 01`) carries commands to a control unit and events from it. There is no request/response pairing.

`MSG[0]` identifies the sender class and `MSG[1]` the message class.

| `MSG[0]` | Sender |
|---|---|
| `01` | Programming tool |
| `02` | Wi-Fi interface |
| `04` | Control unit |
| `0A` | Radio receiver |

| `MSG[1]` | Direction | Class |
|---|---|---|
| `82` | To control unit | Run command, or from a receiver a Mode II key |
| `81` | From receiver | Mode I key |
| `C1` | To control unit | Hold-to-run |
| `02` | From control unit | State event |
| `40` | From control unit | Movement event |

## 3.1 Run command

```
<sender> 82 <command> <validity>
```

Example, Open from a tool at `00 70`:

```
55 0C 00 03 00 70 01 05 77 01 82 03 64 E4 0C
```

`validity` sets how long the command remains valid, about 10 s at `64`. Senders SHOULD always send `64`. The result of sending `00` depends on the product:

| Family | Effect of validity `00` |
|---|---|
| HO7124 | Not executed |
| RB500HS, SN6041, S4BAR, SO2000 | Executed once |
| DPRO924 | Close ignored |

Command `00` cancels a pending command.

Some control units check the sender class for Block and Release, so `MSG[0]` SHOULD be a genuine tool or interface value.

**Repeating a command during its validity period may have no further effect**, and that includes Stop. Stop, then a remote Open, then a second Stop inside the validity period may not act. The effect on a moving gate has not been tested. See [§9.2](9-behaviour-notes.md#92-commands).

**There is no acknowledgement.** An event is sent only when the state changes, so an Open while already open produces nothing. To confirm a command, read `04/01`.

## 3.2 Commands

"Advertised by" counts the profiles in the reference set whose `04/08` list includes the command. A device's own `04/08` list is authoritative. See [§4.5](4-dmp.md#45-discovery).

| Code | Command | Advertised by | Status | Notes |
|---|---|---|---|---|
| `00` | Clear | 0/10 |  | Cancels a pending command. |
| `01` | Step-by-step | 10/10 |  | Next step of the sequence set by `04/61`. |
| `02` | Stop | 10/10 |  | Stops the manoeuvre. The only stop accepted over the bus on HO7124. |
| `03` | Open | 10/10 | `TESTED` | Full open. |
| `04` | Close | 10/10 | `TESTED` | Full close. |
| `05` | Partial open 1 | 9/10 |  |  |
| `06` | Partial open 2 | 7/10 |  |  |
| `07` | Partial open 3 | 7/10 |  |  |
| `0B` | Apartment-block step-by-step | 9/10 |  |  |
| `0C` | High-priority step-by-step | 9/10 |  |  |
| `0D` | Open and block | 9/10 |  | Opens, then blocks. |
| `0E` | Close and block | 9/10 |  | Closes, then blocks. |
| `0F` | Block | 9/10 |  | Blocks the automation. The sender identity may matter, see [§3.2](3-dep.md#32-commands). |
| `10` | Release | 9/10 |  | Removes the block. The sender identity may matter. |
| `11` | Courtesy light, timed | 9/10 |  | On for the courtesy light time. |
| `12` | Courtesy light, toggle | 9/10 |  | On/off. |
| `13` | Master step-by-step | 1/10 |  |  |
| `14` | Master open | 1/10 |  |  |
| `15` | Master close | 1/10 |  |  |
| `16` | Slave step-by-step | 1/10 |  |  |
| `17` | Slave open | 1/10 |  |  |
| `18` | Slave close | 1/10 |  |  |
| `19` | Release and open | 9/10 |  |  |
| `1A` | Release and close | 9/10 |  |  |
| `1B` | BlueBus photo command on | 5/10 |  | Enables the apartment-block open photo command. |
| `1C` | BlueBus photo command off | 5/10 |  | Disables it. |
| `21` | Halt | 0/10 |  | Input function: the safety stop, stops at once. Not accepted as a bus command on HO7124. |
| `22` | Photo open | 0/10 |  | Input function. |
| `23` | Photo | 0/10 |  | Input function. |
| `24` | Photo 1 | 0/10 |  | Input function. |
| `25` | Photo 2 | 0/10 |  | Input function. |
| `26` | Photo 3 | 0/10 |  | Input function. |
| `27` | Emergency stop | 0/10 |  | Input function. Not accepted as a bus command on HO7124. |
| `2B` | Emergency open | 0/10 |  | Input function on RB500HS. |
| `2C` | Emergency close | 0/10 |  | Input function on RB500HS. |

Codes `21`–`27`, `2B` and `2C` can be configured as **input functions** in `04/71` and similar registers on some products. That does not mean the code works as a bus command. Other assigned codes are in [Appendix B](appendix-b-unconfirmed.md).

On HO7124 the advertised commands are `01`–`07`, `0B`–`12`, `19` and `1A`, and `00` cancels a pending command. Codes above `1A` are not accepted as commands, so Stop `02` is the stop command to use.

## 3.3 Hold-to-run

```
<sender> C1 <action> <validity>
```

The last byte is assumed to work as in a run command.

| Action | Meaning |
|---|---|
| `00` / `01` / `02` | Motor 1 stop / open / close |
| `10` / `11` / `12` | Motor 2 stop / open / close |

Supported by seven of the ten profiles. HO7124 and WIDES do not support it, so they have no per-motor jog on the bus.

## 3.4 State event

```
04 02 <state> <cause> 00 00 <flash> 00
```

| Byte | Meaning |
|---|---|
| `state` | [§7.1](7-enumerations.md#71-automation-state) |
| `cause` | [§7.2](7-enumerations.md#72-cause) |
| `flash` | Fault code, [§7.3](7-enumerations.md#73-fault-flash-codes) |

Example, opening started by a remote:

```
55 10 FF 01 00 03 01 09 F5 04 02 02 01 00 00 00 00 05 10
```

Status: `TESTED` on HO7124, including a remote open (state 2, cause 1) and a remote Stop (state 1, cause 1).

Notes:

- A shorter 6-byte form, `04 02 <state> 00 00 00`, also exists. Parsers MUST accept both.
- Addressing varies: `FF 01` and `00 FF` have both been seen. Parsers MUST NOT filter state events on `TO`.
- The `83` and `84` values in place of `state` have been observed after bus commands, with cause 25. Whether they mean states 131/132 or `<command> + 80` is `UNKNOWN`. A parser SHOULD treat them as an unknown state and MUST NOT assume either reading.
- On HO7124, a partial open that completes reports state 1 (Stopped), not 16–18. A finished partial and a mid-travel Stop look the same.
- Later events can carry cause 0. On HO7124, open and closed (states 4 and 5) carry cause 0.

**Entering stand-by** uses a longer form. On current HO7124 firmware the last three bytes are `08 01 05`. Their meaning is `UNKNOWN`:

```
04 02 A5 00 00 00 <flash> 00 08 01 05
```

## 3.5 Movement event

```
04 40 <state> <position hi> <position lo> 00
```

`state` is `02`/`03` or `83`/`84`. Position is in raw counts.

## 3.6 Radio key events

A receiver sends one of these on a key press. See [chapter 6](6-radio-receiver.md).

| Form | Meaning | Status |
|---|---|---|
| `0A 81 <key mask> 80` | Key stored in Mode I. Mask: `01`, `02`, `04` for channels 1, 2, 3 | `TESTED` |
| `0A 82 <command> 80` | Key stored in Mode II. Command is the number stored for that key, see [§6.7](6-radio-receiver.md#67-mode-ii-command-numbers) | `TESTED` |
| `0A 8x 00 00` | Release | `TESTED` |
| `0A 81 <key> 80 <code, 4 B> <round, 2 B>` | Long form, sent by some receivers, carries the remote's identity | |

The last byte is `80` while the key is held. A press sends the frame, repeats it about every 1.05 s while held, then sends one release. Addressed to `00 FF`. Example, channel 1:

```
55 0C 00 FF 00 0A 01 05 F1 0A 81 01 80 0A 0C
```

HO7124 acts on the short form.
