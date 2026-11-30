# 9. Behaviour notes

Hazards, quirks and tips that do not fit in the register tables.

## 9.1 Operations that can damage an installation

| Operation | Effect |
|---|---|
| Any motion command | The automation moves. Keep it in view |
| `00/F0` SET | Reboots a device into its bootloader. A failed update can leave it unable to start. See [chapter 10](10-firmware-update.md) |
| `04/0B` SET | Starts position learning at once, and the gate moves. SET `00` during learning aborts it and erases the positions |
| `04/0A` SET | Starts device search at once |
| `04/0C` SET | Stops the automation and erases parameters |
| `04/13` SET | On current HO7124 firmware, wipes the learned open limit |
| `04/11` SET | On older HO7124 firmware, overwrites the live position |
| `0A/20` SET | Erases the receiver's memory |
| Indexed 1-byte SET | The control unit may accept out-of-range values. The client MUST validate |

Do not write a register unless its format is known from its descriptor or from this specification. Do not send frames from an automated process without a person in charge of the automation.

## 9.2 Commands

- **Check the outcome.** A command produces no acknowledgement and may not be carried out. Read `04/01`.
- **Do not depend on a bus Stop for safety.** A repeated Stop inside the validity window may not act. Rely on the installation's validated safety devices and its physical stop controls.
- **Always send validity `64`.** Validity `00` behaves differently per family ([§3.1](3-dep.md#31-run-command)).
- **Use `02` to stop on HO7124.** Halt `21` and emergency stop `27` are not accepted there.
- **There is no per-motor jog on HO7124 over the bus.** Hold-to-run is not supported on that product.

## 9.3 Registers

- **`F2` is not proof of no change.** Read back after any refused write.
- **Position learning resets tuning.** On HO7124 it restores phase shift (`28`, `29`) and deceleration positions (`24`, `25`) to defaults, but keeps forces. `TESTED`
- **Writes are live.** Changes apply immediately. Persistence to non-volatile memory is delayed, so power should not be removed straight after a change.
- **Percent registers do not follow the limit** on current HO7124 firmware. Changing `04/12` does not rescale `1B`–`1D`, `24` or `25`.
- **The edit flag is not a promise.** A menu entry offered for editing may have no SET.
- **A list value may be an index.** Check flag `20` in the descriptor ([§4.5](4-dmp.md#45-discovery)).
- **A manoeuvre clears faults.** Read `04/DA` for history, since the current fault code disappears at the next start.
- **Random bytes in `04/D0` are expected.** See the undefined bytes in [§8.3](8-diagnostics.md#83-bluebus-devices-04d0).

## 9.4 Power and stand-by

- With stand-by mode "all" (`04/8E` = 50), bus devices are switched off about one minute after a manoeuvre, and a bus-powered adapter loses power. A bus-powered adapter cannot wake the unit. A separately powered device must send it a command first, and this wake-up has not been tested.
- Binding an OXI receiver to a control unit disables that unit's stand-by.

## 9.5 Remotes and receivers

`TESTED` on OXILR AK01b, except the `0A/40` note.

**Disabling a remote without deleting it.** Flip bit 7 of record byte 2, the top bit of the serial. The receiver no longer recognises that remote. The remote blinks red and nothing appears on the bus. The record stays in its slot and survives a reboot, so flipping the bit back restores it with no re-pairing. A serial that genuinely has the top bit set cannot be told apart from a disabled one.

Example, disable the record for serial `123456` in slot 1:

```
55 17 00 0A 00 70 08 10 62 0A 25 A9 00 0A 00 01 56 34 92 00 4B 01 00 00 37 17
```

**Other receiver behaviour:**

- **Writing to slot `FFFF` replaces a remote's slots.** A Mode I write for a remote stored per key reuses one of its slots and writes `00` × 8 to the others. A later `FFFF` write can reuse a zeroed slot.
- **Mode II pairing overwrites** the same remote's Mode I record in that slot, and its other keys are lost.
- **Keys can be re-mapped over the bus.** Changing the command number in a record takes effect on the next press, with no button sequence.
- **A remote can be restored from a saved record**, with no re-pairing. The receiver accepts the counter jumping forward.
- **Which remote was pressed** cannot be read from a short key frame. Re-read the used slots after a release: the slot whose counter advanced is the sender.
- **The counter advances once per press**, not per repeat.
- **A remote locks out keys** for about 1 s after a green acknowledgement, so a double click merges into one press.
- **Parallel outputs.** A receiver not bound to a control unit keeps driving its parallel outputs with a control unit on the bus. Once bound to a control unit's address, using the receiver's own button procedure, it drives only over the bus.
- **Binding is automatic in effect.** The series/address the receiver stores is that of whichever device answers its type request.
- **`0A/40` is active low.** `FFFF` is the factory state.

## 9.6 Parsing

- Do not take the first reply to a broadcast as the control unit ([§4.5](4-dmp.md#45-discovery)).
- Do not filter state events on `TO` ([§3.4](3-dep.md#34-state-event)).
- Drop frames from your own address, and tolerate corrupted echoes ([§2.4](2-link-layer.md#24-access-and-timing)).
- A partial open that completes looks like a Stop on HO7124 ([§3.4](3-dep.md#34-state-event)).
- Cause 25 does not identify the sender ([§7.2](7-enumerations.md#72-cause)).

## 9.7 Open questions

| Topic | Status |
|---|---|
| Meaning of `83`/`84` in the state position | `UNKNOWN` |
| Trailing bytes of the stand-by event | `UNKNOWN` |
| Whether a bus Stop generates state 136 | Not tested |
| Effect of a repeated Stop on a moving gate | Not tested |
| Time before a SET persists to non-volatile memory | `UNKNOWN` |
| Long key frame layout from receivers other than OXILR | Not tested |
| `0A/50` record format | `UNKNOWN` |
| 10-byte receiver record: model byte values | `UNKNOWN` |
| Meaning of bits 0–4 of `04/01` byte 1 outside HO7124 | `UNKNOWN` |
| Whether OXILR honours `0A/40` bits 9–11 | Not tested |
