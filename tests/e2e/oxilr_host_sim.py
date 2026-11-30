# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""End to end: examples/oxilr-host-sim.yaml on the ESPHome host platform, driven over the native API.

Builds the example twice (the receiver alone, and with a simulated control unit present), runs each program and checks
the scenarios below against the component's entities and messages. The simulator shares the library's reading of the
spec, so a pass shows the parts agree with each other, not with real hardware.

    python3 tests/e2e/oxilr_host_sim.py <esphome executable>   (run with the Python of that ESPHome's venv)
"""

import asyncio
import inspect
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

import aioesphomeapi

REPO = Path(__file__).resolve().parents[2]
YAML = REPO / "examples" / "oxilr-host-sim.yaml"
LISTEN_S = 12  # the emulator's listen window


class Device:
    def __init__(self, port):
        self.port = port
        self.client = aioesphomeapi.APIClient("127.0.0.1", port, None)
        self.states = {}   # entity name -> latest state, None while it has none
        self.raw = {}      # entity name -> latest state message
        self.history = []  # (time, name, state)
        self.keys = {}
        self.services = {}
        self.options = {}

    async def connect(self, deadline_s=20):
        end = time.monotonic() + deadline_s
        while True:
            try:
                await self.client.connect(login=True)
                break
            except Exception:  # the program is still starting
                if time.monotonic() > end:
                    raise
                await asyncio.sleep(0.2)
        await self.refresh()

        def on_state(s):
            name = self.names.get(s.key)
            # an event entity's state is the type of its last event
            st = None if getattr(s, "missing_state", False) else getattr(s, "state", getattr(s, "event_type", None))
            self.states[name] = st
            self.raw[name] = s
            self.history.append((time.monotonic(), name, st))

        self.client.subscribe_states(on_state)

    async def refresh(self):
        ents, svcs = await self.client.list_entities_services()
        self.names = {e.key: e.name for e in ents}
        self.keys = {e.name: e.key for e in ents}
        self.options = {e.name: list(getattr(e, "options", [])) for e in ents}
        self.info = {e.name: e for e in ents}
        self.services = {s.name: s for s in svcs}

    async def call(self, name, **data):
        r = self.client.execute_service(self.services[name], data)
        if inspect.isawaitable(r):
            await r

    async def switch(self, name, state):
        r = self.client.switch_command(self.keys[name], state)
        if inspect.isawaitable(r):
            await r

    def events(self, name, since):
        return [s for t, n, s in self.history if n == name and t >= since]

    async def select(self, name, option):
        r = self.client.select_command(self.keys[name], option)
        if inspect.isawaitable(r):
            await r

    def messages(self, since=0.0):
        return [s for t, n, s in self.history if n == "Message" and t >= since]

    async def wait(self, what, pred, timeout=10.0):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if pred():
                return
            await asyncio.sleep(0.05)
        raise AssertionError(f"{what}: timed out; states {self.states}; messages {self.messages()[-8:]}")


def compile_(esphome, name, sim, port, yaml=YAML):
    cmd = [esphome, "-s", "name", name, "-s", "sim", sim, "-s", "api_port", str(port), "compile", str(yaml)]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
    data = Path(os.environ.get("ESPHOME_DATA_DIR", yaml.parent / ".esphome"))
    return data / "build" / name / ".pioenvs" / name / "program"


passed = []


def ok(text):
    passed.append(text)
    print("PASS", text, flush=True)


def num(d, name):
    v = d.states.get(name)
    return 0 if v is None or v != v else v  # nan before the first publish


def stop(proc):
    """SIGTERM: the program shuts down (the bus task stopped and joined) and exits 0."""
    proc.terminate()
    code = proc.wait(timeout=10)
    assert code == 0, f"exit code {code}"


async def receiver_alone(program, port):
    t0 = time.monotonic()
    proc = subprocess.Popen([str(program)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        d = Device(port)
        await d.connect()
        await d.call("set_state", state=5)  # gate closed; the emulator holds it until it runs

        # A learn during the listen window is refused, not queued.
        t = time.monotonic()
        await d.call("learn", command=1, duration_ms=60000)
        await d.wait("learn refused", lambda: "add: not ready, the bus is being checked for a control unit" in d.messages(t))
        assert d.states.get("Learning") is False, d.states
        assert d.states.get("Repeater") is None and d.states.get("Stop on release") is None, d.states
        await d.switch("Repeater", True)
        await d.wait("setting refused", lambda: "setting: not read yet" in d.messages(t))

        # Listen window: nothing from the control unit's address before 12 s; then the boot list read.
        await d.wait("boot list read", lambda: d.states.get("Remote list"), timeout=LISTEN_S + 10)
        first_list = next(t for t, n, s in d.history if n == "Remote list" and s)
        assert first_list - t0 >= LISTEN_S, f"list read {first_list - t0:.1f} s after start"
        assert all(s == -1 for t, n, s in d.history if n == "Receiver heard state" and t - t0 < LISTEN_S - 0.5)
        assert d.states["Remote list"] == "000101 [all keys]|", d.states["Remote list"]
        await d.wait("first frame from 00 03", lambda: num(d, "First control unit frame") > 0)
        first_cu = num(d, "First control unit frame")
        assert first_cu >= LISTEN_S * 1000, f"first frame from 00 03 at {first_cu} ms"
        ok(f"listen window: first frame from 00 03 on the wire at {first_cu:.0f} ms, list read after the window")
        await asyncio.sleep(0.5)
        assert num(d, "Receiver arms") == 0 and d.states.get("Learning") is False, d.states
        ok("listen window: a learn asked for during it is refused (not ready) and never arms the receiver; a switch: not read yet")

        # Configuration switches: the word read once after the window, FFFD (bit 1 enabled, spec 6.6); nothing written.
        await d.wait("word read", lambda: d.states.get("Stop on release") is not None)
        first_word = next(t for t, n, s in d.history if n == "Stop on release" and s is not None)
        assert first_word - t0 >= LISTEN_S, f"word read {first_word - t0:.1f} s after start"
        assert d.states["Stop on release"] is True and d.states["Repeater"] is False, d.states
        assert num(d, "Receiver config reads") == 1 and num(d, "Receiver config writes") == 0, d.states
        ok("config switches: 0A/40 read once after the listen window: stop on release on, repeater off; no write")

        t = time.monotonic()
        await d.switch("Repeater", True)
        await d.wait("repeater on", lambda: d.states.get("Repeater") is True)
        await d.wait("message", lambda: "Radio repeater: on" in d.messages(t))
        await asyncio.sleep(0.5)
        # read, SET, read back (the switch shows the word read back)
        assert num(d, "Receiver config writes") == 1 and num(d, "Receiver config reads") == 3, d.states
        assert d.states["Stop on release"] is True, d.states
        ok("config switch on: one SET of 0A/40 (read, write, read back), switch on, the other bit unchanged")

        t = time.monotonic()
        await d.call("receiver_config", refuse=True, apply=False, silent_ms=0)
        await d.switch("Repeater", False)
        await d.wait("refused", lambda: any(m.startswith("setting: ") for m in d.messages(t)))
        await d.wait("read again", lambda: num(d, "Receiver config reads") == 5)  # its read, then the word again
        await asyncio.sleep(0.5)
        assert d.states["Repeater"] is True and num(d, "Receiver config writes") == 2, d.states
        ok(f"config switch, write refused: {[m for m in d.messages(t) if m.startswith('setting')][0]!r}, switch back on")

        # Refused, yet acted on (spec 4.3): the word read again shows the change.
        t = time.monotonic()
        await d.call("receiver_config", refuse=True, apply=True, silent_ms=0)
        await d.switch("Repeater", False)
        await d.wait("read again", lambda: num(d, "Receiver config reads") == 7)
        await d.wait("applied value shown", lambda: d.states.get("Repeater") is False)
        await asyncio.sleep(0.5)
        assert "setting: refused by the device" in d.messages(t), d.messages(t)
        assert num(d, "Receiver config writes") == 3, d.states
        await d.call("receiver_config", refuse=False, apply=False, silent_ms=0)
        ok("config switch, write refused but applied: the word read again, the switch shows the applied value (off)")

        # The receiver's next search is answered: type, then the state (closed, 05).
        await d.wait("state 05 heard", lambda: d.states.get("Receiver heard state") == 5, timeout=15)
        await d.call("set_state", state=4)
        await d.wait("state 04 heard", lambda: d.states.get("Receiver heard state") == 4, timeout=3)
        await d.call("set_state", state=5)
        await d.wait("state 05 heard", lambda: d.states.get("Receiver heard state") == 5, timeout=3)
        ok("state: 05 after the type request, then 04 and 05 on change reach the receiver")

        # Keys: Mode I tap, Mode II hold, key 3 in both modes, a key with no function.
        t = time.monotonic()
        await d.call("key", value=1, mode2=False, hold_ms=400)
        await d.wait("mode I press", lambda: num(d, "Key 1 presses") == 1)
        await d.wait("mode I release", lambda: "release after 0.4 s" in d.messages(t))
        assert "press mask 01" in d.messages(t), d.messages(t)
        assert num(d, "Key 1 holds") == 0
        await d.wait("events", lambda: d.events("Remote", t) == ["press_mask_1", "release_mask_1"])
        assert d.events("Remote keys 1 3", t) == ["press_mask_1", "release_mask_1"], d.events("Remote keys 1 3", t)
        ok("key: Mode I mask 01 tap -> press, release after 0.4 s, no hold; events press_mask_1, release_mask_1")

        t = time.monotonic()
        await d.call("key", value=1, mode2=True, hold_ms=2500)
        await d.wait("mode II hold", lambda: num(d, "Key 1 holds") == 1, timeout=4)
        await d.wait("mode II release", lambda: any(m.startswith("release after 2.") for m in d.messages(t)), timeout=4)
        assert num(d, "Key 1 presses") == 2, d.states
        assert d.messages(t)[:2] == ["press cmd 01", "hold"], d.messages(t)
        assert 2400 <= num(d, "Last release") <= 2700, d.states
        assert d.events("Remote", t) == ["press_cmd_1", "hold_cmd_1", "release_cmd_1"], d.events("Remote", t)
        ok("key: Mode II cmd 01 held 2.5 s -> one press, hold, release (repeats are one press); the same as events")

        t = time.monotonic()
        await d.call("key", value=3, mode2=True, hold_ms=400)
        await d.wait("mode II key 3", lambda: num(d, "Key 3 presses") == 1)
        await asyncio.sleep(3.2)  # past the new-press gap
        await d.call("key", value=4, mode2=False, hold_ms=400)
        await d.wait("mode I key 3", lambda: num(d, "Key 3 presses") == 2)
        await asyncio.sleep(3.2)
        await d.call("key", value=2, mode2=False, hold_ms=400)
        await asyncio.sleep(1)
        assert num(d, "Key 1 presses") == 2 and num(d, "Key 3 presses") == 2, d.states
        ok("key: cmd 03 and mask 04 -> key 3; mask 02 -> no function")
        want = ["press_cmd_3", "release_cmd_3", "press_mask_4", "release_mask_4", "press_mask_2", "release_mask_2"]
        assert d.events("Remote", t) == want, d.events("Remote", t)
        assert d.events("Remote keys 1 3", t) == ["press_cmd_3", "release_cmd_3"], d.events("Remote keys 1 3", t)
        ok("event filter keys [1, 3]: cmd 3 passes, masks 4 and 2 do not; the unfiltered event has all three")

        # The receiver stops answering 0A/40 GETs for a while: the failed write leaves the switch as it was and arms a
        # read again on the receiver's next frame, once at once, then at most once a minute; a word read that goes
        # through ends it.
        reads = num(d, "Receiver config reads")
        await d.call("receiver_config", refuse=False, apply=False, silent_ms=9000)
        silent_end = time.monotonic() + 9
        await d.switch("Repeater", True)
        await d.wait("write failed", lambda: num(d, "Receiver config reads") == reads + 6, timeout=6)  # 2 reads, 3 tries each
        await asyncio.sleep(0.5)
        assert d.states["Repeater"] is False and num(d, "Receiver config writes") == 3, d.states
        await d.call("key", value=2, mode2=False, hold_ms=100)  # a frame from the receiver: one read at once
        await d.wait("read at once", lambda: num(d, "Receiver config reads") == reads + 9, timeout=4)
        await asyncio.sleep(2)
        await d.call("key", value=2, mode2=False, hold_ms=100)  # within the minute: no read
        await asyncio.sleep(2)
        assert num(d, "Receiver config reads") == reads + 9, d.states
        await asyncio.sleep(max(0, silent_end - time.monotonic()) + 0.5)
        await d.switch("Repeater", True)
        await d.wait("written", lambda: d.states.get("Repeater") is True and num(d, "Receiver config reads") == reads + 11)
        await d.call("key", value=2, mode2=False, hold_ms=100)  # the word was read: nothing more
        await asyncio.sleep(1.5)
        assert num(d, "Receiver config reads") == reads + 11 and num(d, "Receiver config writes") == 4, d.states
        ok("config word unanswered: switch unchanged, one read on the receiver's next frame, none on the one after; "
           "a write that reads the word ends the retries")

        # Learn: timeout with no remote, then a Mode II and a Mode I remote stored.
        t = time.monotonic()
        await d.call("learn", command=1, duration_ms=3000)
        await d.wait("learn timeout", lambda: "add: timed out" in d.messages(t), timeout=8)
        ok("learn: no remote within the duration -> add: timed out")

        # Learn, stop, learn again at once: the second session runs and learning() stays true for it.
        arms = num(d, "Receiver arms")
        await d.call("learn", command=1, duration_ms=60000)
        await d.call("learn_stop")
        await d.call("learn", command=1, duration_ms=60000)
        await d.wait("second session armed", lambda: num(d, "Receiver arms") > arms)
        await asyncio.sleep(1)
        assert d.states.get("Learning") is True, d.states
        await d.call("learn_stop")
        await d.wait("stopped", lambda: d.states.get("Learning") is False)
        ok("learn, stop, learn: the second session arms and learning() stays true until its own stop")

        # A remote is ready to press 3 s into learn mode; the stop comes first: nothing stored.
        t = time.monotonic()
        sets = num(d, "Receiver slot writes")
        await d.call("next_remote", serial=0x654321)
        await d.call("learn", command=1, duration_ms=60000)
        await asyncio.sleep(1)
        await d.call("learn_stop")
        await asyncio.sleep(4)
        assert not any(m.startswith("add") for m in d.messages(t)), d.messages(t)
        assert num(d, "Receiver slot writes") == sets and d.states.get("Learning") is False, d.states
        ok("learn: learn_stop before the remote's press: no message, no slot write, no 'added'")

        t = time.monotonic()
        await d.call("next_remote", serial=0x123456)
        await d.call("learn", command=1, duration_ms=60000)
        await d.wait("learned", lambda: "added 123456 key 1" in d.messages(t), timeout=10)
        await d.wait("list re-read", lambda: "123456 [key 1]" in (d.states.get("Remote list") or ""))
        assert num(d, "Learned slot") == -1
        ok("learn: Mode II command 1 -> added 123456 key 1, stored at first free, list re-read")

        t = time.monotonic()
        await d.call("next_remote", serial=0x0A0B0C)
        await d.call("learn", command=0, duration_ms=60000)
        await d.wait("learned mode I", lambda: "added 0A0B0C all keys" in d.messages(t), timeout=10)
        want = "000101 [all keys]|0A0B0C [all keys]|123456 [key 1]|"
        await d.wait("list", lambda: d.states.get("Remote list") == want)
        await d.refresh()
        assert d.options["Remotes"] == want.split("|")[:-1], d.options["Remotes"]
        ok(f"list labels: select options {d.options['Remotes']}")

        # A command from a lambda outside 0-15: refused at run time, nothing armed.
        t = time.monotonic()
        arms = num(d, "Receiver arms")
        for bad in (20, 256, -1):  # 256 would be 0 (Mode I) if narrowed to a byte first
            t = time.monotonic()
            await d.call("learn", command=bad, duration_ms=60000)
            await d.wait("command refused", lambda: f"add: command {bad} is not 0-15, nothing sent" in d.messages(t))
        await asyncio.sleep(0.5)
        assert num(d, "Receiver arms") == arms and d.states.get("Learning") is False, d.states
        ok("learn: command 20, 256 or -1 from a lambda -> refused, no arm")

        # The receiver refuses learn-off (it takes the arm, then refuses every SET): the remote is not stored.
        t = time.monotonic()
        sets = num(d, "Receiver slot writes")
        await d.call("receiver_sets", budget=1)
        await d.call("next_remote", serial=0x777777)
        await d.call("learn", command=1, duration_ms=60000)
        await d.wait("not stored", lambda: "add: learn mode not confirmed off, nothing stored" in d.messages(t), timeout=15)
        await d.wait("learning over", lambda: d.states.get("Learning") is False)
        await d.call("receiver_sets", budget=-1)
        await d.call("next_remote", serial=0)
        await asyncio.sleep(0.5)
        assert num(d, "Receiver slot writes") == sets and not any("added" in m for m in d.messages(t)), d.messages(t)
        ok("learn: learn-off not acknowledged -> nothing stored, no slot write")

        # Disable, enable, remove the selected row.
        t = time.monotonic()
        await d.select("Remotes", "123456 [key 1]")
        await d.wait("selected", lambda: d.states.get("Remotes") == "123456 [key 1]")
        await d.call("toggle")
        await d.wait("disabled", lambda: "123456 [key 1, disabled]" in (d.states.get("Remote list") or ""))
        assert "toggled 123456 [key 1]" in d.messages(t), d.messages(t)
        await d.wait("selection kept", lambda: d.states.get("Remotes") == "123456 [key 1, disabled]")
        await d.call("toggle")
        await d.wait("enabled", lambda: d.states.get("Remotes") == "123456 [key 1]")
        ok("disable/enable: toggled, label gets/loses ', disabled', selection kept by slot")

        # Toggle twice without waiting for the list: each reads the receiver, so the second undoes the first.
        t = time.monotonic()
        toggled = lambda: d.messages(t).count("toggled 123456 [key 1]")  # noqa: E731
        await d.call("toggle")
        await d.wait("first toggle", lambda: toggled() == 1)
        await d.call("toggle")
        await d.wait("second toggle", lambda: toggled() == 2)
        await d.wait("list after the toggles", lambda: any(n == "Remote list" for x, n, v in d.history if x >= t))
        await asyncio.sleep(2)  # a read asked for during the first one runs after it
        assert d.states.get("Remote list") == want, d.states
        ok("toggle twice without waiting for the list: back to enabled")

        # Remove while a learn runs: refused as busy, nothing written.
        t = time.monotonic()
        sets = num(d, "Receiver slot writes")
        await d.call("learn", command=1, duration_ms=60000)
        await d.wait("learning", lambda: d.states.get("Learning") is True)
        await d.call("remove")
        await d.wait("remove busy", lambda: "remove: busy" in d.messages(t))
        await d.call("learn_stop")
        await d.wait("stopped", lambda: d.states.get("Learning") is False)
        await asyncio.sleep(0.5)
        assert num(d, "Receiver slot writes") == sets, d.states
        ok("remove during a learn: remove: busy, no slot write")

        t = time.monotonic()
        await d.call("remove")
        await d.wait("removed", lambda: d.states.get("Remote list") == "000101 [all keys]|0A0B0C [all keys]|")
        assert "removed 123456 [key 1]" in d.messages(t), d.messages(t)
        ok("remove: removed 123456 [key 1], list re-read without it")

        # A control unit appears during a learn: refused, and nothing more from 00 03 to the receiver.
        await d.call("learn", command=1, duration_ms=60000)
        await d.wait("learning", lambda: d.states.get("Learning") is True)
        await d.call("control_unit_appears")
        await d.wait("refused", lambda: d.states.get("Refused") == "refused")
        await asyncio.sleep(1)
        arms, sets = num(d, "Receiver arms"), num(d, "Receiver slot writes")
        assert d.states.get("Learning") is False, d.states
        await asyncio.sleep(11)  # past a re-arm
        assert (num(d, "Receiver arms"), num(d, "Receiver slot writes")) == (arms, sets), d.states
        ok("refusal during a learn: learning ends, no arm or slot write after it")
        await d.client.disconnect()
    finally:
        stop(proc)
    ok("shutdown: SIGTERM stops the bus task, exit code 0")


async def control_unit_present(program, port):
    t0 = time.monotonic()
    proc = subprocess.Popen([str(program)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        d = Device(port)
        await d.connect()
        await d.call("set_state", state=5)
        await d.wait("refused", lambda: d.states.get("Refused") == "refused", timeout=LISTEN_S)
        took = time.monotonic() - t0
        # The refusal comes ~50 ms after boot, usually before the API client: its message may be overwritten already.
        # The list and word reads are dropped together; the Message entity keeps the last message of a loop.
        dropped = ("read: not sent, a control unit is on the bus", "settings: not sent, a control unit is on the bus")
        await d.wait("boot reads dropped", lambda: any(m in dropped for m in d.messages()))
        await asyncio.sleep(max(0, LISTEN_S + 11 - (time.monotonic() - t0)))  # past a receiver search after the window
        assert d.states.get("Receiver heard state") == -1, d.states
        assert not d.states.get("Remote list"), d.states
        assert d.states.get("Receiver config reads") == 0 and d.states.get("Receiver config writes") == 0, d.states
        assert d.states.get("Repeater") is None, d.states
        ok(f"refusal: a control unit answers the probe -> on_refused after {took:.1f} s, no state, list or word read")
        await d.client.disconnect()
    finally:
        stop(proc)


async def refusal_during_config(program, port):
    proc = subprocess.Popen([str(program)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        d = Device(port)
        await d.connect()
        await d.wait("word read", lambda: d.states.get("Repeater") is not None, timeout=LISTEN_S + 10)
        await d.call("receiver_config", refuse=False, apply=False, silent_ms=10000)
        await d.switch("Repeater", True)  # its GET of 0A/40 waits for a reply
        await asyncio.sleep(0.3)
        await d.call("control_unit_appears")
        await d.wait("refused", lambda: d.states.get("Refused") == "refused")
        await asyncio.sleep(0.5)
        reads = d.states.get("Receiver config reads")
        await asyncio.sleep(3)
        assert d.states.get("Receiver config reads") == reads and d.states.get("Receiver config writes") == 0, d.states
        assert d.states.get("Repeater") is False, d.states
        ok(f"refusal during a configuration write: no 0A/40 GET or SET after it ({reads:.0f} GETs before), switch unchanged")
        await d.client.disconnect()
    finally:
        stop(proc)


def stub_yaml(tmp):
    """The example with tests/e2e/console_stub.h as the hub's BusUser, its hold as an action and its counts as sensors."""
    y = YAML.read_text(encoding="utf-8")

    def sub(old, new):
        nonlocal y
        assert y.count(old) >= 1, f"the example changed: {old!r} not found"
        y = y.replace(old, new, 1)

    sub("path: ../components", f"path: {REPO / 'components'}")
    sub("esphome:\n  name: ${name}\n", f"""esphome:
  name: ${{name}}
  includes:
    - {REPO / 'tests' / 'e2e' / 'console_stub.h'}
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
        - lambda: "console_stub->hold = true;"
""")
    sub("binary_sensor:\n", """binary_sensor:
  - platform: template
    name: Stub busy
    lambda: "return console_stub && console_stub->busy.load();"
""")
    sub("sensor:\n  - platform: template\n    id: key1_presses", """sensor:
  - platform: template
    name: Stub interleaved
    lambda: "return console_stub ? console_stub->interleaved.load() : 0;"
    update_interval: 200ms
  - platform: template
    name: Stub slot 0 reads
    lambda: "return console_stub ? console_stub->slot0_reads.load() : 0;"
    update_interval: 200ms
  - platform: template
    id: key1_presses""")
    out = Path(tmp) / "oxilr-console-stub.yaml"
    out.write_text(y, encoding="utf-8")
    return out


async def console_holds(program, port):
    """The hub's half of the receiver exclusion: while another BusUser's receiver client runs, the hub refuses its
    receiver writes (busy), holds its list read and puts nothing on the wire to the receiver; afterwards it reads its
    list again when told the memory changed."""
    proc = subprocess.Popen([str(program)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        d = Device(port)
        await d.connect()
        await d.wait("boot list read", lambda: d.states.get("Remote list"), timeout=LISTEN_S + 10)
        await d.wait("word read", lambda: d.states.get("Repeater") is not None)
        await d.wait("selected", lambda: d.states.get("Remotes") == "000101 [all keys]")
        await asyncio.sleep(1)
        reads, arms, sets, words = (num(d, "Stub slot 0 reads"), num(d, "Receiver arms"), num(d, "Receiver slot writes"),
                                    num(d, "Receiver config writes"))
        t = time.monotonic()
        await d.call("console_hold")
        await d.wait("held", lambda: d.states.get("Stub busy") is True, timeout=3)
        busy = "busy, the Gate Console is using the receiver"
        for action, text in (("learn", "add"), ("remove", "remove")):
            await (d.call(action, command=1, duration_ms=60000) if action == "learn" else d.call(action))
            await d.wait(f"{text} refused", lambda: f"{text}: {busy}" in d.messages(t))
        await d.switch("Repeater", not d.states["Repeater"])
        await d.wait("setting refused", lambda: f"setting: {busy}" in d.messages(t))
        await d.call("read_remotes")
        await asyncio.sleep(0.5)
        assert d.states.get("Stub busy") is True, "the hold ended before the requests: make it longer"
        assert num(d, "Stub slot 0 reads") == reads, d.states
        await d.wait("released", lambda: d.states.get("Stub busy") is False, timeout=20)
        await d.wait("list read after the hold", lambda: num(d, "Stub slot 0 reads") > reads, timeout=10)
        await asyncio.sleep(1)
        assert num(d, "Stub interleaved") == 0, d.states
        assert (num(d, "Receiver arms"), num(d, "Receiver slot writes"), num(d, "Receiver config writes")) == (
            arms, sets, words), d.states
        assert d.states.get("Learning") is False, d.states
        ok("console holds the receiver: add, remove, setting refused (busy, the Gate Console ...), the list read waits "
           "for the hold, nothing from the hub on the wire meanwhile")

        reads = num(d, "Stub slot 0 reads")
        await d.call("console_hold")
        await d.wait("held", lambda: d.states.get("Stub busy") is True, timeout=3)
        await d.wait("released", lambda: d.states.get("Stub busy") is False, timeout=20)
        await d.wait("list read again", lambda: num(d, "Stub slot 0 reads") == reads + 1, timeout=10)
        assert num(d, "Stub interleaved") == 0, d.states
        ok("the console's memory write reported: the hub reads its list again once the console is done")
        await d.client.disconnect()
    finally:
        stop(proc)


def main():
    esphome = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("ESPHOME", "esphome")
    base = int(os.environ.get("BUST4_E2E_PORT", "16053"))
    alone = compile_(esphome, "oxilr-host-sim", "true", base)
    with_cu = compile_(esphome, "oxilr-host-sim-cu", "with_control_unit", base + 1)
    with tempfile.TemporaryDirectory() as tmp:  # without ESPHOME_DATA_DIR the build lives next to the YAML
        stub = compile_(esphome, "oxilr-console-stub", "true", base + 2, stub_yaml(tmp))
        asyncio.run(receiver_alone(alone, base))
        asyncio.run(control_unit_present(with_cu, base + 1))
        asyncio.run(refusal_during_config(alone, base))
        asyncio.run(console_holds(stub, base + 2))
    print(f"e2e: {len(passed)} scenarios passed")


if __name__ == "__main__":
    main()
