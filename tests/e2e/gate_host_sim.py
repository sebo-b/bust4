# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""End to end: examples/gate-host-sim.yaml (role tool) on the ESPHome host platform, driven over the native API.

Builds the example with each simulated control unit (swing, sliding, barrier), runs each program and checks the
scenarios below against the component's entities, its messages and the count of frames it put on the wire. The
simulator shares the library's reading of the spec, so a pass shows the parts agree with each other, not with real
hardware.

    python3 tests/e2e/gate_host_sim.py <esphome executable>   (run with the Python of that ESPHome's venv)
"""

import asyncio
import inspect
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from aioesphomeapi import LogLevel
from oxilr_host_sim import Device, compile_, num, ok, passed, stop

LOG_LEVEL_INFO = LogLevel.LOG_LEVEL_INFO

YAML = Path(__file__).resolve().parents[2] / "examples" / "gate-host-sim.yaml"
OPEN, IDLE, OPENING, CLOSING = 1.0, 0, 1, 2  # cover position; current_operation values (ESPHome API)


def tx(d):
    return d.states.get("Frames sent") or 0


async def settle(d):
    """Until our last request is over: no frame from us for 1 s."""
    while True:
        n = tx(d)
        await asyncio.sleep(1)
        if tx(d) == n:
            return n


def pos(d, name="Descriptor position"):
    v = d.states.get(name)
    return None if v is None or math.isnan(v) else v


def seen(d, name, since):
    return [v for x, n, v in d.history if n == name and x >= since and v == v]


async def command(d, **kw):
    r = d.client.cover_command(d.keys["Gate"], **kw)
    if inspect.isawaitable(r):
        await r


async def press(d, name):
    r = d.client.button_command(d.keys[name])
    if inspect.isawaitable(r):
        await r


async def frames(d, before, n, what):
    """Exactly n frames from us since before, then none for 1 s."""
    after = await settle(d)
    assert after - before == n, f"{what}: {after - before} frames, expected {n}"
    return after


def writes(d):
    return d.states.get("Control unit writes") or 0


async def entity(d, call, name, *args):
    r = getattr(d.client, call)(d.keys[name], *args)
    if inspect.isawaitable(r):
        await r


# Per register entities show: INFO, then a GET of each value an entity can show (spec 4.4, 4.5): two frames, one for an
# entity that does not fit (04/51 as a number, 04/24 without index:) and for a register the unit lacks (INFO refused).
# The swing unit has them all; the sliding one lacks 04/B2, 1B, 85, 51, 8E, 0D; the barrier also 04/24, 61, 10.
PARAMS = {"swing": 22, "sliding": 18, "barrier": 15}
# The menu (spec 4.6), read once per connection because register entities write: two pages on the swing unit.
MENU = {"swing": 2, "sliding": 1, "barrier": 1}


async def registers(d, sent):
    """Register entities on the swing unit: what the descriptors say, writes and their read-back, refusals."""
    await d.refresh()  # min, max, step and options read from the unit: a client that listed before sees them now
    i = d.info
    assert (i["Pause time"].min_value, i["Pause time"].max_value, i["Pause time"].step) == (0, 250, 1), i["Pause time"]
    b = i["Brief inversion"]
    assert [round(x, 3) for x in (b.min_value, b.max_value, b.step)] == [0.1, 5.0, 0.1], b
    assert d.states["Pause time"] == 20 and round(d.states["Brief inversion"], 3) == 0.5, d.states
    assert d.states["Partial open 1 leaf 2"] == 50 and i["Partial open 1 leaf 2"].max_value == 100, d.states
    assert d.states["Maintenance counter"] == 42 and d.states["Step-by-step value"] == 1, d.states
    ok("number: range, step and scale from the descriptor (04/81 0-250, 04/31 1-50 divided by 10, 04/1B index 1)")
    ok("sensor: a range's value (04/B2) and a list's wire value (04/61)")
    assert d.states["Ratio"] == 1 and logged(d, "no writes: not in the menu (spec 4.6): read-only"), d.logs[-12:]
    assert math.isnan(d.states["Output 1 number"]) and math.isnan(d.states["Deceleration no index"]), d.states
    assert logged(d, "04/51 Output 1 function: list of 4 (by value), unit Output list; not shown"), d.logs[-12:]
    assert logged(d, "indexed (spec 4.4), the entity needs index:"), d.logs[-12:]
    ok("a number on a list, an indexed register without index: -> no value, a log line says what the register is")
    assert d.options["Step-by-step mode"][:2] == ["Open-Stop-Close-Stop", "Open-Stop-Close-Open"], d.options
    assert len(d.options["Step-by-step mode"]) == 4 and d.states["Step-by-step mode"] == "Open-Stop-Close-Stop"
    assert d.options["Stand-by mode"] == ["Stand-by safety", "Stand-by BlueBus"], d.options
    assert d.states["Stand-by mode"] == "Stand-by safety", d.states
    assert d.states["Automatic close"] is True and d.states["Installation type"] is False, d.states
    ok("select: the descriptor's list as options (by value and by index); switch: a 0..1 range and a two-item list")

    w = writes(d)
    t = time.monotonic()
    await entity(d, "number_command", "Pause time", 30)
    await d.wait("pause time", lambda: d.states["Pause time"] == 30)
    sent = await frames(d, sent, 2, "number")
    assert writes(d) == w + 1 and logged(d, "04/81 Pause time: set, reads 30 s", t), d.logs[-6:]
    await entity(d, "number_command", "Brief inversion", 1.2)
    await d.wait("brief inversion", lambda: round(d.states["Brief inversion"], 3) == 1.2)
    sent = await frames(d, sent, 2, "scaled number")
    ok("number: one SET and its read-back; the entity shows the value read back (30 s, 1.2 s written as 12)")

    t = time.monotonic()
    await entity(d, "number_command", "Pause time", 25)
    await entity(d, "number_command", "Brief inversion", 0.7)
    await d.wait("busy", lambda: logged(d, "04/31 Brief inversion amount: busy", t))
    await d.wait("pause time", lambda: d.states["Pause time"] == 25)
    sent = await frames(d, sent, 2, "write while another runs")
    assert round(d.states["Brief inversion"], 3) == 1.2, d.states
    await entity(d, "number_command", "Pause time", 30)
    await d.wait("pause time", lambda: d.states["Pause time"] == 30)
    sent = await frames(d, sent, 2, "number")
    ok("a write while another runs: refused (busy), nothing queued")

    t = time.monotonic()
    await entity(d, "number_command", "Pause time", 999)
    await entity(d, "number_command", "Pause time", 20.5)
    await entity(d, "number_command", "Pause time", 20.005)
    await d.wait("between two values", lambda: logged(d, "04/81: 20.5 is not a value of the register", t))
    await d.wait("off the grid", lambda: logged(d, "04/81: 20.005 is not a value of the register", t))
    sent = await frames(d, sent, 0, "out of range")
    assert d.states["Pause time"] == 30 and writes(d) == w + 4, d.states
    ok("number: out of the descriptor's range, between two of its values, or 20.005 for 20 -> refused, nothing sent")

    await entity(d, "number_command", "Partial open 1 leaf 2", 40)
    await d.wait("leaf 2", lambda: d.states["Partial open 1 leaf 2"] == 40)
    sent = await frames(d, sent, 2, "indexed")  # the SET of index 1, that index read back
    ok("indexed register, index: 1 -> SET of that index, that index alone read back")

    await d.select("Step-by-step mode", "Open-Close-Open-Close")
    await d.wait("by value", lambda: d.states["Step-by-step mode"] == "Open-Close-Open-Close")
    await d.select("Stand-by mode", "Stand-by BlueBus")
    await d.wait("by index", lambda: d.states["Stand-by mode"] == "Stand-by BlueBus")
    sent = await frames(d, sent, 4, "selects")
    assert logged(d, "04/61 Step-by-step mode: set, reads Open-Close-Open-Close"), d.logs[-6:]
    ok("select: writes the item of a list by value, the position of a list by index; shows the value read back")

    await d.switch("Automatic close", False)
    await d.wait("switch off", lambda: d.states["Automatic close"] is False)
    await d.switch("Installation type", True)
    await d.wait("switch on", lambda: d.states["Installation type"] is True)
    sent = await frames(d, sent, 4, "switches")
    ok("switch: off = the range's minimum, on = the list's second item; read back")

    t = time.monotonic()
    await entity(d, "number_command", "Reclose time", 10)
    await d.wait("refused", lambda: logged(d, "refused by the device, reads 10 s", t))
    sent = await frames(d, sent, 2, "refused set")  # the SET, the read-back all the same (spec 4.3)
    assert d.states["Reclose time"] == 10, d.states
    ok("SET refused (F2) by a unit that took it: read back all the same, the entity shows the new value (10 s)")

    t = time.monotonic()
    await entity(d, "number_command", "Output 1 number", 0)
    await d.wait("unfit", lambda: logged(d, "04/51 Output 1 function: not a writable range", t))
    await entity(d, "number_command", "Ratio", 2)
    await d.wait("not in the menu", lambda: logged(d, "04/10 Transformation ratio: not in the menu (spec 4.6): read-only", t))
    sent = await frames(d, sent, 0, "unfit")
    assert writes(d) == w + 10 and d.states["Ratio"] == 1, (writes(d), w, d.states)
    ok("an entity that does not show its register, or whose register the menu does not offer: nothing sent (10 SETs)")

    t = time.monotonic()
    await d.call("param_write", reg=0xB2, value=1)
    await d.wait("policy", lambda: logged(d, "simulated write: not allowed by policy", t))
    sent = await frames(d, sent, 0, "policy")
    assert writes(d) == w + 10, (writes(d), w)
    ok("a SET of a register only a sensor shows (04/B2): denied by the generated policy, nothing sent")

    t = time.monotonic()
    await d.call("learn")
    await asyncio.sleep(0.3)
    await entity(d, "number_command", "Pause time", 31)
    await d.wait("busy with a receiver write", lambda: logged(d, "04/81 Pause time: busy", t))
    await d.call("learn_stop")
    await asyncio.sleep(1)
    sent = await settle(d)
    assert writes(d) == w + 10 and d.states["Pause time"] == 30, (writes(d), d.states)
    ok("a register write while the receiver learns: busy, one write at a time per hub")

    await d.call("read_parameters")
    await d.wait("read again", lambda: tx(d) > sent)
    sent = await frames(d, sent, PARAMS["swing"], "read_parameters")
    assert d.states["Pause time"] == 30 and d.states["Stand-by mode"] == "Stand-by BlueBus", d.states
    ok(f"bust4.read_parameters: every register entity read again ({PARAMS['swing']} frames), nothing written")

    t = time.monotonic()
    await d.call("relist", changed=True)
    await d.call("read_parameters")
    await d.wait("changed", lambda: logged(d, "04/61: descriptor changed: restart", t))
    sent = await frames(d, sent, PARAMS["swing"], "read_parameters, another list")
    await d.call("relist", changed=False)
    await d.call("read_parameters")
    sent = await frames(d, sent, PARAMS["swing"], "read_parameters, the list as before")
    assert d.states["Step-by-step mode"] is None and d.options["Step-by-step mode"][0] == "Open-Stop-Close-Stop", d.states
    await d.refresh()
    assert len(d.options["Step-by-step mode"]) == 4 and d.states["Step-by-step value"] == 3, (d.options, d.states)
    ok("a select whose descriptor changed: no state until a restart, its options kept as first read")

    t = time.monotonic()
    await d.call("read_parameters")
    await asyncio.sleep(0.05)
    await command(d, stop=True)
    await asyncio.sleep(2)
    sent = await settle(d)
    assert "unavailable" not in [v for x, n, v in d.history if n == "State" and x >= t], d.states
    assert d.states["Pause time"] == 30, d.states
    ok("a Stop during the parameter reads: an interrupted read is not a lost unit")
    return sent


def logged(d, text, since=0.0):
    """A message, in the log or the Message entity: that sends only the last of several published in one loop."""
    return any(text in m for t, m in d.logs if t >= since) or any(text in (m or "") for m in d.messages(since))


async def boot(d, trace, frames_expected, supports_position=False):
    """Discovery and the boot reads the entities need, then nothing from us until something asks."""
    await d.connect()
    d.logs = []
    r = d.client.subscribe_logs(
        lambda m: d.logs.append((time.monotonic(), m.message.decode(errors="replace"))), log_level=LOG_LEVEL_INFO
    )
    if inspect.isawaitable(r):
        await r
    await d.wait("boot read", lambda: d.states.get("State") == "Closed" and d.states.get("Last manoeuvre"), timeout=15)
    sent = await settle(d)
    assert sent == frames_expected, f"boot: {sent} frames, expected {frames_expected}"
    assert writes(d) == 0, f"boot: {writes(d)} SETs"
    trace.append(("boot reads done", sent))
    await asyncio.sleep(5)
    assert tx(d) == sent, f"frames sent while idle: {sent} -> {tx(d)}"
    trace.append(("after 6 s idle", tx(d)))
    await d.refresh()  # a client that lists after the boot reads sees what 04/0F answered (spec 5.2)
    assert d.info["Gate"].supports_position == supports_position, d.info["Gate"]
    assert d.raw["Gate"].position == 0.0 and d.raw["Gate"].current_operation == IDLE, d.raw["Gate"]
    return sent


async def swing(program, port):
    proc = subprocess.Popen([str(program)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    trace = []
    try:
        d = Device(port)
        # WHO, INFO 04/08, 04/01, INFO 04/11, 04/11 per leaf, the menu, the register entities
        sent = await boot(d, trace, 7 + MENU["swing"] + PARAMS["swing"], True)
        assert logged(d, "control unit at 0003; 2 answered, the first is used: 0003 0005"), d.messages()
        ok("discovery: the receiver answers first, a wildcard source is left out, of two 04 nodes the first is used")
        assert pos(d) == 0 and pos(d, "Leaf 2 descriptor position") == 0, d.states
        assert d.states["Last manoeuvre"] == "No fault" and d.states["Moving"] is False, d.states
        ok(f"boot reads: {sent} frames (WHO, 04/08, 04/01, 04/11 descriptor and leaves, menu, registers), no SET, then none")
        sent = await registers(d, sent)

        # 04/0F (spec 5.2): a target position, one SET; the cover keeps reporting the endpoints only
        t = time.monotonic()
        w = writes(d)
        await command(d, position=0.5)
        await d.wait("goto sent", lambda: writes(d) == w + 1, timeout=6)
        sent = await frames(d, sent, 1, "go to position")
        assert logged(d, "go to position: sent, moving", t), d.logs[-8:]
        await d.wait("goto end", lambda: d.states.get("State") == "Stopped", timeout=10)
        assert abs(d.raw["Gate"].position - 0.5) > 0.01, d.raw["Gate"]  # endpoints only, never the target
        ok("position 50 %: one SET 04/0F (two leaves), no run command; the cover reports endpoints only")

        # Open: opening, open; the command and its 04/01, then both leaves once when the manoeuvre ends (indexed 04/11:
        # a movement event has no leaf, spec 3.5).
        t = time.monotonic()
        await command(d, position=1.0)
        await d.wait("opening", lambda: d.states.get("State") == "Opening" and d.states.get("Moving") is True)
        assert d.raw["Gate"].current_operation == OPENING and d.raw["Gate"].position == OPEN, d.raw["Gate"]
        await d.wait("open", lambda: d.states.get("State") == "Open", timeout=10)
        await d.wait("leaves read", lambda: pos(d) == 90 and pos(d, "Leaf 2 descriptor position") == 90)
        assert not [v for v in seen(d, "Descriptor position", t) if 0 < v < 90], seen(d, "Descriptor position", t)
        assert d.raw["Gate"].position == OPEN and d.states["Moving"] is False, (d.raw["Gate"], d.states)
        sent = await frames(d, sent, 4, "open")
        trace.append(("open: 03, 04/01, both leaves at the end", sent))
        ok("open: opening -> open, 4 frames (03, its 04/01, 04/11 per leaf once the manoeuvre ended), 90 % of the descriptor")

        await command(d, position=0.0)
        await d.wait("closing", lambda: d.states.get("State") == "Closing" and d.raw["Gate"].current_operation == CLOSING)
        await d.wait("closed", lambda: d.states.get("State") == "Closed", timeout=10)
        await d.wait("leaves read", lambda: pos(d) == 0)
        assert d.raw["Gate"].position == 0.0 and d.states["Moving"] is False, d.raw["Gate"]
        sent = await frames(d, sent, 4, "close")
        ok("close: closing -> closed, cover closed")

        await command(d, position=1.0)
        await d.wait("opening", lambda: d.states.get("State") == "Opening")
        await asyncio.sleep(2)
        await command(d, stop=True)
        await d.wait("stopped", lambda: d.states.get("State") == "Stopped" and d.states.get("Moving") is False)
        await d.wait("leaves read", lambda: 0 < (pos(d) or 0) < 90)
        assert d.raw["Gate"].position == OPEN and d.raw["Gate"].current_operation == IDLE, d.raw["Gate"]
        sent = await frames(d, sent, 6, "open, stop")
        ok(f"stop mid-travel: exact Stop -> stopped at {pos(d):.0f} % of the descriptor; the cover shows open (not closed)")

        # A Stop right behind an Open: the Open never reaches the wire.
        t = time.monotonic()
        await command(d, position=1.0)
        await command(d, stop=True)
        await asyncio.sleep(2)
        await d.wait("dropped", lambda: logged(d, "dropped by Stop", t))
        assert d.states["State"] == "Stopped" and "Opening" not in [v for x, n, v in d.history if n == "State" and x >= t]
        sent = await frames(d, sent, 2, "open then stop")  # the Stop and its 04/01
        ok("Open then Stop at once: the Open is dropped, only the Stop and its 04/01 go out")

        # Stop then Open at once (a script's two calls): the Open is newer than the Stop, it runs
        t = time.monotonic()
        await command(d, stop=True)
        await command(d, position=1.0)
        await d.wait("opening", lambda: d.states.get("State") == "Opening")
        await d.wait("open", lambda: d.states.get("State") == "Open", timeout=15)
        assert not logged(d, "dropped by Stop", t), logged(d, "dropped by Stop", t)
        sent = await settle(d)
        ok("Stop then Open at once: the Open is newer than the Stop and runs")

        t = time.monotonic()
        await press(d, "Partial open 2")
        await d.wait("refused", lambda: logged(d, "does not list this command", t))
        sent = await frames(d, sent, 0, "unlisted")
        ok("command 06 not in the unit's 04/08 list: refused with a message, nothing sent")

        # Partial open from closed: it ends in state 1 like a mid-travel Stop (spec 3.4): stopped, not closed.
        await command(d, position=0.0)
        await d.wait("closed", lambda: d.states.get("State") == "Closed", timeout=10)
        sent = await settle(d)
        await press(d, "Partial open 1")
        await d.wait("partial open runs", lambda: d.states.get("State") == "Opening")
        await d.wait("stopped", lambda: d.states.get("State") == "Stopped", timeout=10)
        await d.wait("leaves read", lambda: pos(d) == 30)
        assert d.raw["Gate"].position == OPEN and d.raw["Gate"].current_operation == IDLE, d.raw["Gate"]
        sent = await frames(d, sent, 4, "partial open")
        ok("partial open 1 (05): opening -> stopped at 30 %, the cover shows open and idle")

        # The unit falls silent while moving: the Stop's 04/01 gets no reply -> unavailable, an Open queued behind that
        # read is dropped; no polling; its next frame -> reconnect read.
        await command(d, position=0.0)
        await d.wait("closing", lambda: d.states.get("State") == "Closing")
        sent = await settle(d)
        t = time.monotonic()
        await d.call("control_unit", present=False, after_status=False)
        await asyncio.sleep(0.3)
        await command(d, stop=True)
        await asyncio.sleep(0.3)
        await command(d, position=1.0)
        await d.wait("unavailable", lambda: d.states.get("State") == "unavailable", timeout=6)
        assert pos(d) is None and d.states.get("Moving") is None and d.states["Last manoeuvre"] == "unavailable", d.states
        assert logged(d, "control unit status: no reply", t), d.logs[-8:]
        assert logged(d, "Open: dropped, the control unit is gone", t), d.logs[-8:]
        sent = await frames(d, sent, 4, "stop to a silent unit")  # Stop, 04/01 three times; the Open never
        await asyncio.sleep(2)
        assert tx(d) == sent, "frames sent while the control unit is gone"
        ok("control unit silent while moving: Stop, no reply to its 04/01 -> unavailable, the queued Open dropped")
        assert math.isnan(d.states["Pause time"]) and math.isnan(d.states["Maintenance counter"]), d.states
        assert d.states["Automatic close"] is None and d.states["Step-by-step mode"] is None, d.states
        t = time.monotonic()
        await d.switch("Automatic close", True)
        await d.wait("gone", lambda: logged(d, "04/80 Automatic close: the control unit is gone", t))
        await entity(d, "number_command", "Pause time", 30)
        await d.wait("gone", lambda: logged(d, "04/81 Pause time: the control unit is gone", t))
        sent = await frames(d, sent, 0, "write while gone")
        assert math.isnan(d.states["Pause time"]), d.states
        ok("control unit gone: register entities show no state, a write is refused and shows none, nothing sent")

        # Back for one 04/01, gone again before 04/0F: no reply there is no reply, not available.
        t = time.monotonic()
        await d.call("control_unit", present=True, after_status=True)
        await d.wait("go to position: no reply", lambda: logged(d, "control unit go to position: no reply", t), timeout=6)
        await d.wait("unavailable", lambda: d.states.get("State") == "unavailable")
        # 04/08 and 04/01 (a new connection reads them again), then 04/0F three times; no reply ends the chain
        sent = await frames(d, sent, 5, "lost after 04/01")
        ok("control unit lost after 04/01 (04/0F): unavailable again")

        await d.call("control_unit", present=True, after_status=False)  # it reports its state once: a frame from it
        await d.wait("available", lambda: d.states.get("State") == "Stopped" and pos(d) is not None, timeout=6)
        # 04/08, 04/01, 04/11's descriptor and both leaves, the menu, the registers: nothing read before counts
        sent = await frames(d, sent, 6 + MENU["swing"] + PARAMS["swing"], "reconnect")
        trace.append(("reconnect read after the unit's frame", sent))
        assert d.states["Pause time"] == 30 and d.states["Automatic close"] is False, d.states
        ok("its next frame -> reconnect read (04/08, 04/01, 04/11, menu, registers): stopped, as a unit that lost power")

        # A write the unit never acknowledges and whose read-back gets no reply: sent once, then gone.
        t = time.monotonic()
        await d.call("control_unit", present=False, after_status=False)
        await asyncio.sleep(0.3)
        await entity(d, "number_command", "Pause time", 25)
        await d.wait("unavailable", lambda: d.states.get("State") == "unavailable", timeout=8)
        assert logged(d, "04/81 Pause time: sent, no acknowledgement", t), d.logs[-8:]
        assert logged(d, "control unit 04/81 Pause time: no reply", t), d.logs[-8:]
        sent = await frames(d, sent, 4, "write to a silent unit")  # the SET once, its read-back three times
        assert math.isnan(d.states["Pause time"]), d.states
        await d.call("control_unit", present=True, after_status=False)
        await d.wait("back", lambda: d.states.get("Pause time") == 30, timeout=8)
        sent = await frames(d, sent, 6 + MENU["swing"] + PARAMS["swing"], "reconnect")
        ok("a SET without acknowledgement: never repeated, read back once; no reply -> gone, then the unit's own value")

        t = time.monotonic()
        await d.call("key", value=1)
        await d.wait("key", lambda: d.states.get("Last key") == "press 1")
        await d.wait("event", lambda: seen(d, "Remote", t)[:2] == ["press_mask_1", "release_mask_1"])
        ok("receiver keys in role tool: Mode I mask 01 -> on_key press, event press_mask_1 then release_mask_1")
        assert d.states.get("Receiver config reads") == 0 and d.states.get("Receiver config writes") == 0, d.states
        ok("no configuration switch: no 0A/40 GET or SET from this hub")
        await d.client.disconnect()
    finally:
        stop(proc)
    print("TX trace (swing):", "; ".join(f"{w}: {n}" for w, n in trace), flush=True)


async def other(program, port, fixture):
    proc = subprocess.Popen([str(program)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        d = Device(port)
        if fixture == "sliding":  # its 04/08 is refused once: only the Stop goes until it is read
            # WHO, INFO 04/08 refused, 04/01, INFO 04/11, 04/10 (type 25), 04/11, the menu, the registers
            sent = await boot(d, [], 7 + MENU[fixture] + PARAMS[fixture], True)
            assert logged(d, "control unit command list: refused by the device"), d.messages()
            assert d.states["Pause time"] == 30 and d.states["Automatic close"] is False, d.states
            assert d.states["Deceleration no index"] == 0.5, d.states  # type 25: 50 / the 04/10 ratio 100 (spec 4.5)
            assert logged(d, "no writes: not offered for editing in the menu (spec 4.6)"), d.logs[-12:]
            ok("sliding: a virtual position shown through 04/10 (0.5); 04/10 listed read-only by the menu: no writes")
            t = time.monotonic()
            await d.switch("Automatic close", True)
            await d.wait("not listed", lambda: logged(d, "04/80 Automatic close: command list not read yet", t))
            sent = await frames(d, sent, 0, "write before the list")
            ok("sliding: a write before the command list was read: refused, nothing sent")
            t = time.monotonic()
            await command(d, position=1.0)
            await d.wait("refused", lambda: logged(d, "Open: command list not read yet", t))
            await command(d, stop=True)
            await d.wait("stop sent", lambda: logged(d, "Stop: sent", t))
            # The Stop, its 04/01; its state event is a frame from the unit: a reconnect read, 04/08 again, 04/01, INFO
            # 04/11, 04/10, 04/11, the menu, the registers.
            sent = await frames(d, sent, 8 + MENU[fixture] + PARAMS[fixture], "stop without a list")
            ok("sliding: 04/08 refused -> Open refused (command list not read yet), the Stop goes")
            ok("sliding: the unit's next frame (the Stop's state event) -> 04/08 read again, then Open goes")
        else:
            sent = await boot(d, [], 6 + MENU[fixture] + PARAMS[fixture], False)  # WHO, 04/08, 04/01, 04/0F, INFO 04/11, 04/11, menu, registers
        if fixture == "sliding":  # one leaf: the SET carries FFFF in bytes 4-5 (spec 5.2)
            t = time.monotonic()
            w = writes(d)
            await command(d, position=0.5)
            await d.wait("goto sent", lambda: writes(d) == w + 1, timeout=6)
            sent = await frames(d, sent, 1, "go to position")
            assert logged(d, "go to position: sent, moving", t), d.logs[-8:]
            await d.wait("goto end", lambda: d.states.get("State") == "Stopped", timeout=10)
            assert abs(d.raw["Gate"].position - 0.5) > 0.01, d.raw["Gate"]
            ok("sliding: position 50 %: one SET 04/0F, FFFF for the second leaf")
        t = time.monotonic()
        await command(d, position=1.0)
        await d.wait("open", lambda: d.states.get("State") == "Open", timeout=10)
        assert d.raw["Gate"].position == OPEN, d.raw["Gate"]
        rising = seen(d, "Descriptor position", t)
        assert len(rising) >= 3 and rising == sorted(rising) and rising[-1] > rising[0], rising
        await frames(d, sent, 2, "open")  # 03, 04/01: movement events carry the position of a 04/11 without indexes
        if fixture == "sliding":
            ok(f"sliding: 2-byte virtual position, full-width descriptor -> {rising[0]:.2f} -> {rising[-1]:.2f} % of it")
        else:
            ok(f"barrier: 1-byte position 0..90 deg -> {rising[0]:.0f} -> {rising[-1]:.0f} %")
        await d.client.disconnect()
    finally:
        stop(proc)


def stub_yaml(tmp):
    """The example with tests/e2e/console_stub.h as the hub's BusUser, its control-unit hold as an action."""
    y = YAML.read_text(encoding="utf-8")

    def sub(old, new):
        nonlocal y
        assert y.count(old) == 1, f"the example changed: {old!r} not found"
        y = y.replace(old, new)

    repo = YAML.parents[1]
    sub("path: ../components", f"path: {repo / 'components'}")
    sub("esphome:\n  name: ${name}\n", f"""esphome:
  name: ${{name}}
  includes:
    - {repo / 'tests' / 'e2e' / 'console_stub.h'}
  on_boot:
    priority: 800
    then:
      - lambda: |-
          console_stub = new ConsoleStub(id(t4));
          id(t4).set_bus_user(console_stub);
""")
    sub("  actions:\n", """  actions:
    - action: console_hold
      then:
        - lambda: "console_stub->cu_hold = true;"
""")
    sub("binary_sensor:\n", """binary_sensor:
  - platform: template
    name: Stub busy
    lambda: "return console_stub && console_stub->cu_held.load();"
""")
    sub("\nsensor:\n", """
sensor:
  - platform: template
    name: Stub interleaved
    lambda: "return console_stub ? console_stub->cu_interleaved.load() : 0;"
    update_interval: 100ms
""")
    out = Path(tmp) / "gate-console-stub.yaml"
    out.write_text(y, encoding="utf-8")
    return out


async def console_holds(program, port):
    """The hub's half of the control-unit exclusion: while another BusUser's control-unit client runs, the hub refuses
    its register writes (busy), holds read_parameters and sends nothing to device 04 but commands; afterwards the reads
    run, and a value the other user read shows on the entity of that register."""
    proc = subprocess.Popen([str(program)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        d = Device(port)
        await boot(d, [], 7 + MENU["swing"] + PARAMS["swing"], True)
        w = writes(d)
        t = time.monotonic()
        await d.call("console_hold")
        await d.wait("held", lambda: d.states.get("Stub busy") is True, timeout=3)
        await entity(d, "number_command", "Pause time", 30)
        await d.wait("write refused", lambda: logged(d, "04/81 Pause time: busy, the Gate Console is using the control unit", t))
        await command(d, position=0.5)
        await d.wait("position refused", lambda: logged(d, "go to position: busy, the Gate Console is using the control unit", t))
        await d.call("read_parameters")
        await asyncio.sleep(0.5)
        assert d.states.get("Stub busy") is True, "the hold ended before the requests: make it longer"
        assert num(d, "Stub interleaved") == 0 and writes(d) == w, d.states
        await d.wait("released", lambda: d.states.get("Stub busy") is False, timeout=20)
        await d.wait("value handed over", lambda: 42 in seen(d, "Pause time", t), timeout=5)
        ok("console holds the control unit: write and go-to refused (busy, the Gate Console ...), nothing to device 04 "
           "meanwhile; a value it read shows on the entity")
        n = tx(d)
        await settle(d)
        assert tx(d) > n and writes(d) == w, d.states  # the held read_parameters ran afterwards
        assert d.states.get("Pause time") == 20, d.states  # and read the unit's own value again
        ok("read_parameters held while the console's client ran, then read")
        await d.client.disconnect()
    finally:
        stop(proc)


async def stop_before_discovery(program, port):
    """No control unit answers at boot; one joins and reports its state: a Stop during the new discovery goes to it."""
    proc = subprocess.Popen([str(program)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        d = Device(port)
        await d.connect()
        d.logs = []
        r = d.client.subscribe_logs(
            lambda m: d.logs.append((time.monotonic(), m.message.decode(errors="replace"))), log_level=LOG_LEVEL_INFO
        )
        if inspect.isawaitable(r):
            await r
        await d.wait("none answered", lambda: logged(d, "control unit: none answered"), timeout=15)
        sent = await settle(d)
        await asyncio.sleep(60)  # the unbound receiver searches every 10.5 s (spec 6.10): no WHO for that
        assert tx(d) == sent and sum("none answered" in m for _, m in d.logs) <= 1, (sent, tx(d), d.logs[-6:])
        ok("no control unit: 60 s of receiver traffic, no discovery after the boot one")
        t = time.monotonic()
        await command(d, stop=True)
        await d.wait("not sent", lambda: logged(d, "Stop: not sent, no control unit found", t))
        ok("Stop before discovery, no state event heard: not sent")
        t = time.monotonic()
        await d.call("control_unit", present=True, after_status=False)  # its state event, then a WHO of 700 ms
        await asyncio.sleep(0.2)
        await command(d, stop=True)
        await d.wait("sent", lambda: logged(d, "Stop: sent to 0003, heard before discovery", t))
        await d.wait("found", lambda: logged(d, "control unit at 0003", t))
        ok("Stop before discovery: sent to the one node whose state events are heard")
        await d.client.disconnect()
    finally:
        stop(proc)


def main():
    esphome = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("ESPHOME", "esphome")
    base = int(os.environ.get("BUST4_E2E_PORT", "16053")) + 10
    programs = {f: compile_(esphome, f"gate-host-sim-{f}", f, base + i, YAML) for i, f in enumerate(("swing", "sliding", "barrier"))}
    asyncio.run(swing(programs["swing"], base))
    asyncio.run(other(programs["sliding"], base + 1, "sliding"))
    asyncio.run(other(programs["barrier"], base + 2, "barrier"))
    with tempfile.TemporaryDirectory() as tmp:  # without ESPHOME_DATA_DIR the build lives next to the YAML
        stub = compile_(esphome, "gate-console-stub", "swing", base + 3, stub_yaml(tmp))
        asyncio.run(console_holds(stub, base + 3))
    alone = compile_(esphome, "gate-host-sim-alone", "true", base + 4, YAML)  # the receiver only at boot
    asyncio.run(stop_before_discovery(alone, base + 4))
    print(f"e2e: {len(passed)} scenarios passed")


if __name__ == "__main__":
    main()
