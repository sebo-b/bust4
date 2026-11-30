# Gate Console REST API

The API behind the [Gate Console](gate_console.md) page, under `/console/api/`. The page uses nothing else, so a
script can do what the page does, under the same rules. What has run on hardware: the console page's
[tested list](gate_console.md).

## Requests

- **GET** reads what the console already holds and sends nothing on the bus. **POST** acts: a read on the bus, a
  write, a command, a setting.
- A POST needs the header `X-Gate-Console: 1`, exactly that value (403 `header` otherwise), and takes its arguments in the query string
  or in an `application/x-www-form-urlencoded` body of at most 1024 bytes (400 `body` for a body without a type or
  one that did not arrive whole; another `Content-Type` is not taken: 404). A longer body gets the device's server's
  own plain 400, and the connection closes. A name in both counts from the query. The secrets
  (`psk`, `password`, the PIN's `value` and `value2`) go only in the body and are refused in the query
  (`secret_in_query`), as servers log URLs. With no body, send an empty one: without a `Content-Length` the server
  answers 411. A required argument that is missing is refused (`args`); an empty value counts only where it is sent
  (`lang=`).

  ```sh
  curl -X POST -H 'X-Gate-Console: 1' -d 'password=…' 'http://gate.local/console/api/settings/login?user=admin'
  curl -X POST -H 'X-Gate-Console: 1' -d '' 'http://gate.local/console/api/cu/read'
  ```

- The login and the Host check are those of the build ([gate_console.md](gate_console.md#login-and-host-check)): a
  POST to a name the build does not take gets 403 `host`, one without a valid login 401 with the login challenge
  (429 `locked` during a lockout). Standalone (`manage_network: true`) the header, the body and the Host are
  checked before the login, so none of them costs a login try; elsewhere web_server_base checks the login first
  (it has no lockout). Nothing acts on a refused request.
- Writes, remote management, raw frames, settings and uploads need [service mode](gate_console.md#service-mode);
  reads, the ordinary run commands and the Stop do not.

## Responses

JSON. Success: `{"ok": true, "code": "<what happened>", ..., "service": {"on", "left_s", "timeout_s"}}`. Failure:
`{"ok": false, "code": "<why>", "error": "<text>"}` with an HTTP status:

| Status | Codes |
|---|---|
| 400 | `args`, `confirm`, `hex`, `body` (a GET with a body, a POST body that is not a whole form), `secret_in_query`, `ota_image` |
| 401 | the login challenge (no JSON) |
| 403 | `header`, `host`, `service_off`, `never_send` (the safety floor), `not_writable`, `upload_refused` (host test server) |
| 404 | `not_found`, `not_managed` (no Settings: the console does not own the network), `raw_off` (built without `raw_send`) |
| 405 | `method` |
| 409 | `bus_busy`, `bus_closed`, `interrupted`, `dropped`, `no_control_unit`, `role`, `cu_busy`, `receiver_busy`, `job_running`, `in_progress`, `unknown_node`, `no_list`, `not_listed`, `stale`, `slot_used`, `learn_on`, `record_len`, `no_menu`, `not_read`, `not_offered`, `nothing_read`, `scanned_before`, `goto_unsupported`, `not_psu`, `ap_default`, `web_login` |
| 429 | `locked` (the LAN login lock) |
| 500 | `async` (the server could not keep the request) |
| 502 | `no_ack`, `bad_pages`, `not_erased` (a job's end), `device_refused` (the device answered with an error status, spec [§4.3](../../spec/4-dmp.md#43-status-codes)) |
| 503 | `busy` (too many requests in flight), `bus_reset`, `cancelled`, `hub_failed` |
| 504 | `no_reply` |

Other refusals by the safety floor or a policy carry their own text. Only an accepted write keeps
[service mode](gate_console.md#service-mode) on; a refusal does not.

## Endpoints

Paths are relative to `/console/api/`.

### Device and bus

| Method and path | Arguments | What it does |
|---|---|---|
| `GET info` | | Name, build, bust4 `version`, role, pages, `store_failed` (a setting answered `accepted` could not be stored), `first_boot` (a console that owns the network and has not joined one yet), `setup` (it has not joined one, its access point password is the default, or no LAN login is set: the page opens on the Device tab), `raw_send`, languages, the control unit found and where the Stop goes (`stop_to`), bus counters, Stop counters |
| `GET ping` | | The device's own figures: `build`, `uptime_s`, `heap` (free now), `heap_min` (lowest since start), `heap_block` (largest free block), all in bytes, and `stack_free` (the server task's least free stack). Answered by the device's server itself, with no service state; nothing on the bus |
| `GET service` | | Service mode |
| `POST service` | `on=1&confirm=1` or `on=0` | Service mode on or off; off ends a learn session |
| `POST stop` | | The exact Stop (spec [§3.2](../../spec/3-dep.md#32-commands)), answered at once and sent before the bus's next frame. 409 `no_control_unit` while there is nowhere to send it |
| `GET frames` | `since`, `n` | The bus view: frames from number `since` on, at most `n`; `next`, `head`, `lost`. Secret values masked outside service mode |
| `GET nodes` | | Nodes heard, with type and kind |
| `POST nodes` | `auto=1` (the page's own scan, once since start) | Who answers WHO (spec [§4.5](../../spec/4-dmp.md#45-discovery)). Role `tool` only |
| `POST raw` | `hex`, `wait_ms`, `collect=1` | Service mode, `raw_send` builds only. `hex`: a whole frame (`55 …`) or `<to 2> <from 2> <proto> <message>`, framed here (spec [§2.2](../../spec/2-link-layer.md#22-frame-format)); the page sends it in the form body. Any valid frame but bootloader frames (spec [§9.1](../../spec/9-behaviour-notes.md#91-operations-that-can-damage-an-installation)); no value checks. `wait_ms`: how long to collect answers, 0 sends only; `collect=1` keeps every answer, not just the first |

### Receiver

Every receiver endpoint takes `addr`, a receiver heard on the bus (four hex digits), the device's own receiver when
left out. The pages show one receiver at a time: a read or write of another turns them to it while nothing of the
console's runs on the one shown (`in_progress` otherwise), and what was read of the one shown before is dropped. A GET
of another than the one shown answers nothing read and sends nothing. What is read of a receiver other than the
device's own is not handed to the hub's entities.

| Method and path | Arguments | What it does |
|---|---|---|
| `GET remotes` | `from_slot` | The last list read (rows so far while it runs: slot, serial, key, command, counter), a page from that slot on, `slots` (slot count), `empty_run` (empty slots in a row that end a standard read), `next_slot`, `total`, the job, `commands` (the hub's names of the Mode II command numbers), `learn_on` (a learn session's end was not confirmed) |
| `POST remotes/read` | `all=1` | The list from slot 0 until `empty_run` empty slots in a row, or every slot (spec [§6.3](../../spec/6-radio-receiver.md#63-remote-memory)). A read: free |
| `POST remotes/learn` | `cmd` (0 Mode I, 1-15 Mode II), `seconds`, `listen=1` | Learn mode (spec [§6.4](../../spec/6-radio-receiver.md#64-learn-mode)) until the first unstored remote reports, stored at the first free slot. `listen=1`: for the whole time or until cancelled, every remote reported listed in the job's `reports`, none stored (`heard`); store them with `remotes/add`. Service mode |
| `POST remotes/cancel` | | Ends the running list read, learn session or erase wait (an erase sent is not undone) |
| `POST remotes/remove` | `slot`, `serial` | Erases the record if the slot still holds that remote. Service mode |
| `POST remotes/enable` | `slot`, `serial`, `on=1\|0` | The disable bit (spec [§9.5](../../spec/9-behaviour-notes.md#95-remotes-and-receivers)). Service mode |
| `POST remotes/add` | `serial`, `key`, `cmd`, `counter`, `slot` | A record from typed fields (spec [§6.3](../../spec/6-radio-receiver.md#63-remote-memory), [§6.7](../../spec/6-radio-receiver.md#67-mode-ii-command-numbers)): `serial` six hex digits, at most `7FFFFF`; `key` 0 (Mode I, no `cmd`) or 1, 2, 4 (channel 1-3) with `cmd` 1-15; `counter` 0-65535. Without `slot` at the first free slot (`slot` null in the answer; the list is no longer whole); with it only if a fresh read finds that slot empty (`slot_used` otherwise), then read back. `learn_on` while a learn session's end was not confirmed; `record_len` at the first free slot of a receiver whose list holds 10-byte records. Service mode |
| `POST remotes/edit` | `slot`, `serial`, `key`, `cmd`, `counter` | Key, command and counter of a record of the last list read (`not_listed` otherwise), the rest of it kept: the slot read again, written only if it still holds that remote, read back; `unchanged` when nothing differs. Service mode |
| `POST remotes/erase` | `what` (`01`, `02`, `FF`), `confirm` (the same) | The receiver memory erased (spec [§6.12](../../spec/6-radio-receiver.md#612-delete-memory-0a20)): one SET, then a job (`kind` `erase`, `what`) that waits (`left_s`) and reads slot 0 until it reads empty (`read`: reads so far); ends `erased` or `not_erased`. The list held goes at once. Service mode. Untested on hardware |
| `GET receiver` | | The configuration word and its named bits as last read or written; the PIN's value only in service mode |
| `POST receiver/read` | | Reads the word and the coding type `0A/41` (`coding`: `hex`, `decoded` (false for `00`, which does not show the register is implemented), `defined`, `types`, spec [§6.13](../../spec/6-radio-receiver.md#613-radio-code-configuration-0a41)), and in service mode the PIN and whether each certificate and key is set (`keys`: `set`, `unset`, `unknown`; certificate indexes 1-3 only where the receiver answered them; never a value, spec [§6.5](../../spec/6-radio-receiver.md#65-pin-keys-and-certificates)) |
| `POST receiver/bit` | `bit`, `on=1\|0` | One named bit of 0A/40 (spec [§6.6](../../spec/6-radio-receiver.md#66-configuration-word-0a40)), bit 8 excepted: read, change, write, read back. Service mode |
| `POST receiver/pin` | body `value`, `value2`; or `value=0&confirm=clear` | Sets or clears the PIN (spec [§6.5](../../spec/6-radio-receiver.md#65-pin-keys-and-certificates)) in the safe order. Service mode |

### Control unit (role `tool`) and every device's menu

The menu endpoints (`cu/menu`, `cu/section`, `cu/params`, `cu/param`, `cu/cancel`, `cu/dump`) take `addr`: a node
heard on the bus whose type is known (WHO, spec [§4.5](../../spec/4-dmp.md#45-discovery)), the control unit when left
out. Each node has its own menu, sections, job and dump; one job runs at a time on the bus. A menu is `00/10` asked
with the device's profile: `04` a control unit, `11` a power supply (untested on hardware). A receiver has no `00/10`
menu: it shows its information menu `00/0F`. Other kinds of device have no menu (`no_device_menu`); their dump is
their identity (spec [§4.6](../../spec/4-dmp.md#46-menu-tree), [§6.1](../../spec/6-radio-receiver.md#61-identity)).
A dump is identity, menu and registers; status and diagnostics are a control unit's only. With `addr`, they work in
both roles. Each entry's `flags` are the menu's bits (indent, group, installer read and set, user read and set; spec
§4.6, not tested); the editor writes an entry only where the installer can set it (`20`).
Never written through `cu/param`, whatever a menu offers: 04/11 and 04/13 (spec §9.1), 04/0F (`cu/goto` only),
04/DE (`cu/selftest` only), 11/11 (spec §5.3), device 00 and device 0A (no descriptors, spec §4.5; the receiver's registers have their own endpoints or none).

| Method and path | Arguments | What it does |
|---|---|---|
| `GET cu` | | What was last read and heard of the control unit; `diagnostic`: the last state event with a fault code or a search failure, error or warning state (spec [§7.1](../../spec/7-enumerations.md#71-automation-state), 7.3) |
| `POST cu/read` | `identity=1` | Identity and command list when not read yet, then 04/01, 04/0F and the positions (spec [§4.5](../../spec/4-dmp.md#45-discovery), [§8.1](../../spec/8-diagnostics.md#81-automation-status-0401)). A read: free |
| `POST cu/command` | `cmd=HH`, `confirm=HH` | A run command from the unit's 04/08 list (spec [§3.1](../../spec/3-dep.md#31-run-command), 3.2). Ordinary ones free; 1B, 1C and the rest need service mode and `confirm=<the code>`. `02` is the Stop. The status is read afterwards (spec [§9.2](../../spec/9-behaviour-notes.md#92-commands)) |
| `POST cu/hold` | `action=HH`, `confirm=HH` | Hold-to-run (spec [§3.3](../../spec/3-dep.md#33-hold-to-run)). Service mode. Untested |
| `POST cu/goto` | `leaf1`, `leaf2`, `confirm` (`leaf1` or `leaf1,leaf2`) | One 04/0F SET (spec [§5.2](../../spec/5-registers.md#go-to-position-040f)), only where the unit's GET answered. Service mode. Untested on hardware |
| `GET cu/menu` | `addr` | The menu's sections, what of them was read, `dev` (the device its entries are registers of), and the job |
| `POST cu/menu` | `addr`, `auto=1` | Reads the menu (spec [§4.6](../../spec/4-dmp.md#46-menu-tree)). `auto=1`: a menu of at most 16 entries has every value read after it, one job (`kind` `values`) |
| `POST cu/section` | `n`, `addr` | Reads one section's registers: descriptor, then value unless the read has side effects or is a secret |
| `GET cu/params` | `section`, `from`, `addr` | A section's registers, a page from entry `from` on, `next` |
| `POST cu/param` | `e`, `dev`, `reg`, `value`, `index`, `confirm`, `addr` | `dev`: the menu's `dev` from `cu/menu`, refused (`stale`) when it is not the menu's. One SET of a register read in this menu, checked against its descriptor first (spec [§4.4](../../spec/4-dmp.md#44-basic-access), §9.1), never repeated, then read back, after a refusal too (spec §4.3). Service mode; a dangerous register, a trigger, a clear or a menu action needs `confirm=<the value>` |
| `GET cu/diag` | | The diagnostic pages as last read |
| `POST cu/diag` | `page` (`log`, `bluebus`, `io`, `hw`, `selftest`) | Reads a diagnostic page (spec chapter [8](../../spec/8-diagnostics.md)); `selftest` is 04/DE's result (spec [§5.2](../../spec/5-registers.md#self-test-04de)) |
| `POST cu/selftest` | `confirm=DE` | One SET of 04/DE with no data: the power self-test (spec [§5.2](../../spec/5-registers.md#self-test-04de)). Service mode. Untested on hardware |
| `GET cu/psu` | `addr` | A power supply's registers as last read (`not_psu` for another kind of node) |
| `POST cu/psu` | `addr` | Reads a power supply's registers `01`-`15` but the trigger `08` (spec [§5.3](../../spec/5-registers.md#53-device-11-power-supply)): each with `hex`, `text` (by the spec's list or the descriptor; null for `12`, `13`) and `list`. A read: free |
| `GET cu/dump` | `addr` | The text dump; a receiver's also holds its remote list as last read (spec §6.3) |
| `POST cu/dump` | `addr` | Reads everything the dump shows again, as a job |
| `POST cu/cancel` | `addr` | Ends the running job |

### Settings (`manage_network: true`)

A settings POST answers `accepted`: the device stores the setting a moment later, and `GET info` says
`store_failed` if that failed.

| Method and path | Arguments | What it does |
|---|---|---|
| `GET settings` | | Network, access point, fallback, LAN login set or not, language; never a password |
| `POST settings/wifi` | `ssid`, body `psk` | Joins the network, saved once it joined; the previous one comes back after 60 s without a connection |
| `POST settings/login` | `user`, body `password`; or `clear=1` | The LAN login |
| `POST settings/ap` | body `password` | The access point's password, 8-63 characters |
| `POST settings/fallback` | `on=1\|0` | The access point on network loss; not with the YAML's password (`ap_default`) |
| `POST settings/language` | `lang` | The device's default language; `lang=` the build's |
| `POST settings/reset` | `confirm=reset` | Factory reset |

All of them need service mode.

### Outside `/console/api/`

| Method and path | What it does |
|---|---|
| `GET /console/` | The page |
| `POST /console/api/ota` | Firmware upload: the `.ota.bin` image as an `application/octet-stream` body with a `Content-Length`, the header and service mode ([gate_console.md](gate_console.md#firmware-update)). A refused upload gets the device's server's bare 400 (411 without a `Content-Length`), or the console's JSON `403` when it was refused before any body byte was read |
| `POST /update` | Closed: 403 without a login check, no body read |
