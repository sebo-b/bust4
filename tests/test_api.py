#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""The console's REST API from outside, against tests/console_host on the simulator: both roles, service mode and its
end, the gate on writes, raw send, the Stop path under a full request cap, the frame cursor, a code on every error,
the receiver pages (remote list and learning as jobs, remove, enable, configuration bits, PIN) with a receiver that
has remotes, one that refuses writes and one that answers nothing, the control-unit pages (status, commands, the menu
read section by section, register writes validated and read back, diagnostics, the dump) on the swing, sliding and
barrier fixtures.

    python3 tests/test_api.py <console_host executable> [page.html]
"""

import http.client
import json
from pathlib import Path
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

host_exe = sys.argv[1]
page = sys.argv[2] if len(sys.argv) > 2 else None
fails = 0
checks = 0


def check(name, ok, detail=""):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
        print(f"FAIL {name}  [{detail}]")


def unique(pairs):
    """A JSON object, each key once."""
    keys = [k for k, _ in pairs]
    if len(keys) != len(set(keys)):
        check("no duplicate keys", False, keys)
    return dict(pairs)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Server:
    def __init__(self, *args):
        self.port = free_port()
        cmd = [host_exe, "--port", str(self.port), *args] + (["--page", page] if page else [])
        self.proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True)
        self.proc.stdout.readline()  # its address, once it listens
        self.base = f"http://127.0.0.1:{self.port}"

    def call(self, method, path, body=None, header=True, form=None, **args):
        """form: the secrets, as an application/x-www-form-urlencoded body (as the page sends them)."""
        url = self.base + "/console/api/" + path + ("?" + urllib.parse.urlencode(args) if args else "")
        if form is not None:
            body = urllib.parse.urlencode(form).encode()
        req = urllib.request.Request(url, method=method, data=body)
        if form is not None:
            req.add_header("Content-Type", "application/x-www-form-urlencoded")
        if method == "POST" and header:
            req.add_header("X-Gate-Console", "1")
        try:
            with urllib.request.urlopen(req, timeout=20) as r:
                status, raw = r.status, r.read()
        except urllib.error.HTTPError as e:
            status, raw = e.code, e.read()
        j = json.loads(raw, object_pairs_hook=unique)
        # every answer: ok, a code, and on an error a text
        check(f"code on {method} {path}", isinstance(j.get("code"), str) and j["ok"] == (status < 400), j)
        if status >= 400:
            check(f"error text on {method} {path}", isinstance(j.get("error"), str) and j["error"], j)
        return status, j

    def raw(self, method, path, body=None, headers=None):
        """Status and body of a request the console may not claim (no JSON then)."""
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        c.request(method, path, body=body, headers=headers or {})
        r = c.getresponse()
        out = r.status, r.getheader("Content-Type") or "", r.read()
        c.close()
        return out

    def get(self, path, **a):
        return self.call("GET", path, **a)

    def post(self, path, **a):
        return self.call("POST", path, **a)

    def close(self):
        self.proc.kill()
        self.proc.wait()


def until(fn, limit=6.0):
    t0 = time.time()
    while time.time() - t0 < limit:
        v = fn()
        if v:
            return v
        time.sleep(0.05)
    return None


def tool_role():
    s = Server("--raw", "--service-ms", "3000")
    try:
        st, i = s.get("info")
        check("info", st == 200 and i["role"] == "tool" and i["raw_send"] and i["languages"] == ["en"], i)
        lib_version = json.loads((Path(__file__).resolve().parents[1] / "lib" / "library.json").read_text())["version"]
        check("info: the bust4 release", i["version"] == lib_version, (i["version"], lib_version))
        check("tool pages", i["pages"] == ["status", "parameters", "diagnostics", "remotes", "bus", "settings"], i)
        check("service in every response", i["service"] == {"on": False, "left_s": 0, "timeout_s": 3}, i)
        # the page and the redirects
        with urllib.request.urlopen(s.base + "/console/") as r:
            html = r.read().decode()
        check("page", "<title>Gate Console</title>" in html and ("I18N.en" in html or not page), html[:200])
        r = urllib.request.urlopen(s.base + "/")
        check("/ to the console", r.url.endswith("/console/"), r.url)
        # POST rules: answered and refused without the header (also as a form), with a body but no type, with a form
        # body that is not whole (NUL bytes: a short read on the device); not claimed with another Content-Type (the
        # server's 404). A form body over 1024 bytes: the server's own plain 400, before any handler (as the device's)
        hdr = {"X-Gate-Console": "1"}
        form = {"Content-Type": "application/x-www-form-urlencoded"}
        s.post("service", on=1, confirm=1)
        for name, body, headers, want in (
            ("without the header", None, {"Content-Length": "0"}, (403, "header")),
            ("with the header not 1", None, {"Content-Length": "0", "X-Gate-Console": "0"}, (403, "header")),
            ("as a form without the header", b"on=0", form, (403, "header")),
            ("with a body and no type", b"on=1", hdr, (400, "body")),
            ("with a form body not whole", b"on=0&\0\0", {**hdr, **form}, (400, "body")),
        ):
            st, typ, raw = s.raw("POST", "/console/api/service?on=0", body, headers)
            j = json.loads(raw) if "json" in typ else {}
            check(f"POST {name}: refused", (st, j.get("code")) == want and j.get("error"), (st, typ, raw))
        st, typ, _ = s.raw("POST", "/console/api/service?on=0", b"x" * 1025, {**hdr, **form})
        check("POST with a long form body: the server's 400", st == 400 and "json" not in typ, (st, typ))
        check("refused POSTs did nothing", s.get("service")[1]["code"] == "on")
        s.post("service", on=0)
        st, typ, _ = s.raw("POST", "/console/api/service?on=0", b"", {**hdr, "Content-Type": "application/json"})
        check("POST with a JSON type: not claimed", st == 404 and "json" not in typ, (st, typ))
        st, typ, _ = s.raw("POST", "/console/api/service?on=0", b"", {**hdr, "Content-Type": "application/x-www-form-urlencoded"})
        check("POST as a form without a body", st == 200 and "json" in typ, st)
        st, typ, _ = s.raw("POST", "/console/api/service?on=0", b"on=1", {**hdr, "Content-Type": "application/x-www-form-urlencoded"})
        check("POST with a form body", st == 200 and "json" in typ, st)
        check("GET with a body", s.call("GET", "service", body=b"on=1")[1]["code"] == "body")
        # Host: no login here, so only an IP literal or <name>.local (DNS rebinding): a GET to another name is not
        # claimed, a POST is refused (403 host)
        for host, ok in (("evil.example", False), ("console-host.local", True), ("127.0.0.1:1", True), ("10.1.2.3", True)):
            st, typ, _ = s.raw("GET", "/console/api/info", None, {"Host": host})
            check(f"GET with Host {host}", (st != 404) == ok and ("json" in typ) == ok, (st, typ))
            st, typ, raw = s.raw("POST", "/console/api/service?on=0", None, {**hdr, "Content-Length": "0", "Host": host})
            check(f"POST with Host {host}", st == 200 if ok else (st == 403 and json.loads(raw)["code"] == "host"), (st, raw))
        check("GET of an action", s.get("stop")[1]["code"] == "method")
        check("unknown", s.get("nope")[0] == 404)
        # who is on the bus: heard, then asked
        st, n = s.get("nodes")
        check("nodes before a scan", st == 200 and not n["scanned"], n)
        check("info: no scan yet", not s.get("info")[1]["scanned"])
        st, n = s.post("nodes", auto=1)
        kinds = {x["addr"]: x["kind"] for x in n["nodes"]}
        check("scan", st == 200 and n["found"] == 2 and kinds == {"0003": "control_unit", "000A": "receiver"}, n)
        check("scan: each node's product, hardware and firmware", all(x["product"] and x["hw"] and x["fw"] for x in n["nodes"]), n)
        check("control unit known", s.get("info")[1]["control_unit"] == {"found": True, "addr": "0003", "count": 1})
        check("the page's scan once", s.post("nodes", auto=1)[1]["code"] == "scanned_before")
        # service mode and the gate on writes
        st, r = s.post("raw", hex="0003 5090 08 045BA900013C")
        check("write refused without service mode", st == 403 and r["code"] == "service_off", r)
        check("on needs confirm", s.post("service", on=1)[1]["code"] == "confirm")
        st, r = s.post("service", on=1, confirm=1)
        check("service on", st == 200 and r["code"] == "on" and r["service"]["on"], r)
        st, r = s.post("raw", hex="0003 5090 08 045BA900013C")
        check("write in service mode", st == 200 and r["code"] == "sent" and r["replies"], r)
        # raw: the floor stays
        check("bootloader frame", s.post("raw", hex="FFFF 5090 08 00F0A90000")[1]["code"] == "never_send")
        check("F0 frame", s.post("raw", hex="F0 04 FF FF 02 00")[1]["code"] == "never_send")
        check("bad hex", s.post("raw", hex="xyz")[1]["code"] == "hex")
        st, r = s.post("raw", hex="FFFF 5090 08 0004990000", collect=1, wait_ms=700)
        check("broadcast, every answer", st == 200 and len(r["replies"]) >= 2, r)
        st, r = s.post("raw", hex="55 0D 00 03 50 90 08 06 CD 04 01 99 00 00 9C 0D")
        check("whole frame", st == 200 and not r["timeout"] and r["replies"][0]["text"], r)
        # frames: a cursor that moves on
        st, f = s.get("frames", since=0, n=4)
        check("frames from 0", st == 200 and [x["s"] for x in f["frames"]] == [0, 1, 2, 3] and f["next"] == 4, f)
        st, g = s.get("frames", since=f["next"], n=4)
        check("frames go on", g["frames"][0]["s"] == 4 and g["next"] == 8, g)
        check("frames decoded", any("WHO" in x["x"] for x in f["frames"]) and all(x["h"].startswith("55") for x in f["frames"]), f)
        check("frames bad n", s.get("frames", n="x")[1]["code"] == "args")
        check("frames n clamped", s.get("frames", since=0, n=500)[0] == 200)
        # the Stop path while the cap is full: four scans in flight, info refused, Stop answered at once
        st, r = s.post("raw", hex="0003 5090 01 01820364", wait_ms=0)  # Open
        check("open", st == 200, r)
        results = []

        def scan():
            results.append(s.post("nodes"))

        threads = [threading.Thread(target=scan) for _ in range(4)]
        for t in threads:
            t.start()
        time.sleep(0.3)
        st, r = s.get("info")
        check("over the cap: busy", st == 503 and r["code"] == "busy", r)
        t0 = time.time()
        st, r = s.post("stop")
        took = time.time() - t0
        check("Stop answered at once under a full cap", st == 200 and r["code"] == "queued" and took < 0.3, (r, took))
        n = r.get("stop", 0)
        for t in threads:
            t.join()
        check("the scans answered", len(results) == 4 and all(x[0] in (200, 409) for x in results), results)
        sent = until(lambda: (lambda i: i if i["stop"]["sent"] >= n and i["stop"]["stopped"] >= n else None)(s.get("info")[1]))
        check("Stop sent, gate stopped", sent and n >= 1, sent and sent["stop"])
        # a Stop answered on the connection's own thread is refused like any POST: nothing queued, nothing sent
        asked_sent = lambda: (lambda x: (x["asked"], x["sent"]))(s.get("info")[1]["stop"])
        before = asked_sent()
        for name, headers, want in (("without the header", {"Content-Length": "0"}, (403, "header")),
                                    ("with a foreign Host", {**hdr, "Content-Length": "0", "Host": "evil.example"}, (403, "host"))):
            st, typ, raw = s.raw("POST", "/console/api/stop", None, headers)
            check(f"Stop {name}: refused", (st, json.loads(raw).get("code") if "json" in typ else None) == want, (st, raw))
        time.sleep(0.2)
        check("refused Stops asked and sent nothing", asked_sent() == before, (before, asked_sent()))
        # service mode ends after its idle time (3 s here) and stays off; polling and refused writes do not keep it on
        t0 = time.time()
        while time.time() - t0 < 3.3:
            s.get("info")
            s.post("raw", hex="zz")
            time.sleep(0.25)
        st, r = s.get("service")
        check("service mode ended while polled", r["code"] == "off" and not r["service"]["on"], r)
        check("write refused again", s.post("raw", hex="0003 5090 08 045BA900013C")[1]["code"] == "service_off")
        s.post("service", on=1, confirm=1)
        check("off by request", s.post("service", on=0)[1]["code"] == "off")
    finally:
        s.close()


def raw_off_and_no_cu():
    s = Server()
    try:
        check("Stop before a control unit is known", s.post("stop")[1]["code"] == "no_control_unit")
        s.post("service", on=1, confirm=1)
        st, r = s.post("raw", hex="0003 5090 08 0401990000")
        check("raw send off", st == 404 and r["code"] == "raw_off", r)
        check("info says raw off", s.get("info")[1]["raw_send"] is False)
    finally:
        s.close()


def control_unit_role():
    s = Server("--role", "control_unit", "--listen-ms", "1500")
    try:
        st, i = s.get("info")
        check("control_unit role", i["role"] == "control_unit" and i["pages"] == ["remotes", "parameters", "bus", "settings"], i)
        check("listening first", not i["bus"]["may_transmit"], i)
        check("no scan in this role", s.post("nodes")[1]["code"] == "role")
        check("no control unit to stop", s.post("stop")[1]["code"] == "no_control_unit")
        check("bus opens after listening", until(lambda: s.get("info")[1]["bus"]["may_transmit"], 8))
        # the receiver searches for a control unit and the emulator answers (spec 6.10)
        heard = until(lambda: [x for x in s.get("nodes")[1]["nodes"] if x["kind"] == "receiver"], 15)
        check("receiver heard", heard, s.get("nodes")[1])
        # its settings: its information menu, read with its values (spec 6.1)
        st, m = s.post("cu/menu", addr="000A", auto=1)
        check("control_unit role: receiver menu", st == 200 and m["menu"]["dev"] == "00" and m["job"]["kind"] == "values", m)
        r = cu_job_end(s, addr="000A")
        check("control_unit role: receiver menu values", r and r["job"]["code"] == "complete", r)
        st, f = s.get("frames", since=0, n=128)
        check("our answers in the bus view", any(x["d"] == ">" for x in f["frames"]), f)
    finally:
        s.close()


def job_end(s, limit=40.0):
    """The remotes job once it no longer runs."""
    return until(lambda: (lambda r: r if r["job"] and not r["job"]["running"] else None)(s.get("remotes")[1]), limit)


def receiver_pages(s, role):
    """Remote list, learn, enable, remove, a bit, the PIN; service mode and validation first. s: service mode off."""
    st, r = s.get("remotes")
    check(f"{role}: remotes before a read", st == 200 and r["rows"] == [] and not r["listed"] and r["slots"] == 1024, r)
    check(f"{role}: remotes/read is a POST", s.get("remotes/read")[1]["code"] == "method")
    st, r = s.post("remotes/read")
    check(f"{role}: list read started without service mode", st == 200 and r["code"] == "started" and r["job"]["kind"] == "list", r)
    check(f"{role}: one job at a time", s.post("remotes/read")[1]["code"] == "job_running")
    r = job_end(s)
    check(f"{role}: list read", r and r["job"]["code"] == "done" and r["listed"] and r["job"]["read"] == 9, r)  # slot 0, then the 8-slot empty run
    rows = r["rows"] if r else []
    check(f"{role}: the stored remote", rows and rows[0]["slot"] == 0 and rows[0]["serial"] == "000101" and rows[0]["key"] == 0
          and rows[0]["cmd"] == 0 and not rows[0]["disabled"] and rows[0]["function"] is None, rows)
    # writes: service mode first, before anything goes out
    st0, f0 = s.get("frames", n=1)
    for path, a in (("remotes/learn", {}), ("remotes/remove", {"slot": 0, "serial": "000101"}),
                    ("remotes/enable", {"slot": 0, "serial": "000101", "on": 0}), ("receiver/bit", {"bit": 9, "on": 1}),
                    ("receiver/pin", {"form": {"value": 1234, "value2": 1234}}), ("remotes/erase", {"what": "01", "confirm": "01"})):
        st, r = s.post(path, **a)
        check(f"{role}: {path} needs service mode", st == 403 and r["code"] == "service_off", r)
    check(f"{role}: nothing sent for them", s.get("frames", n=1)[1]["head"] == f0["head"])
    st, r = s.get("receiver")
    check(f"{role}: GET receiver sends nothing", st == 200 and not r["read"] and r["pin"] is None
          and s.get("frames", n=1)[1]["head"] == f0["head"], r)
    st, r = s.post("receiver/read")
    check(f"{role}: receiver word", st == 200 and r["word"] == "FFFD" and r["pin"] == {"managed": False, "value": None, "unknown": False}
          and {b["bit"] for b in r["bits"]} == {0, 1, 2, 3, 4, 8, 9, 10, 11, 12, 13, 14}
          and [b["active"] for b in r["bits"] if b["bit"] == 1] == [True], r)
    s.post("service", on=1, confirm=1)
    check(f"{role}: PIN value in service mode", s.post("receiver/read")[1]["pin"] == {"managed": False, "value": 0, "unknown": False})
    for path, a, c in (("remotes/remove", {"slot": 3, "serial": "000101"}, "not_listed"),
                       ("remotes/remove", {"slot": 0}, "args"), ("receiver/bit", {"bit": 8, "on": 1}, "args"),
                       ("receiver/bit", {"bit": 7, "on": 1}, "args"),
                       ("receiver/pin", {"form": {"value": 2 ** 32, "value2": 2 ** 32}}, "args"),
                       ("receiver/pin", {"form": {"value": 1234}}, "confirm"), ("remotes/learn", {"cmd": 16}, "args"),
                       ("receiver/pin", {"form": {"value": 1234, "value2": 1235}}, "confirm"),
                       ("receiver/pin", {"confirm": 1, "form": {"value": 0}}, "confirm"),
                       ("receiver/pin", {"value": 1234, "value2": 1234}, "secret_in_query"),
                       ("remotes/erase", {"what": "00", "confirm": "00"}, "args"), ("remotes/erase", {"what": "FF"}, "confirm"),
                       ("remotes/erase", {"what": "02", "confirm": "01"}, "confirm")):
        st, r = s.post(path, **a)
        check(f"{role}: {path} {a} refused: {c}", st >= 400 and r["code"] == c, r)
    # one bit, read back
    st, r = s.post("receiver/bit", bit=9, on=1)
    check(f"{role}: bit 9 on", st == 200 and r["code"] == "set" and r["word"] == "FDFD", r)
    check(f"{role}: bit 9 read", [b["active"] for b in s.get("receiver")[1]["bits"] if b["bit"] == 9] == [True])
    check(f"{role}: bit 9 off", s.post("receiver/bit", bit=9, on=0)[1]["word"] == "FFFD")
    # PIN set, read back, cleared (spec 6.5)
    st, r = s.post("receiver/pin", form={"value": 4321, "value2": 4321})
    check(f"{role}: PIN set", st == 200 and r["code"] == "pin_set" and r["word"] == "FEFD", r)
    check(f"{role}: PIN read back", s.get("receiver")[1]["pin"] == {"managed": True, "value": 4321, "unknown": False})
    st, r = s.post("receiver/pin", confirm="clear", form={"value": 0})
    check(f"{role}: PIN cleared", st == 200 and r["code"] == "pin_cleared" and r["word"] == "FFFD", r)
    check(f"{role}: PIN clear read back", s.post("receiver/read")[1]["pin"] == {"managed": False, "value": 0, "unknown": False})
    # the PIN's value in the bus view only in service mode (spec 6.5): 4321 is 00 00 10 E1 (big-endian)
    s.post("service", on=0)
    frames = [x for n in range(0, 2000, 64) for x in s.get("frames", since=n, n=64)[1]["frames"]]
    texts = " ".join(x["h"] + " " + x["x"] for x in frames)
    check(f"{role}: PIN hidden in the bus view", "00 00 10 E1" not in texts and "PIN = (hidden)" in texts, texts[-300:])
    s.post("service", on=1, confirm=1)
    texts = " ".join(x["h"] + " " + x["x"] for n in range(0, 2000, 64) for x in s.get("frames", since=n, n=64)[1]["frames"])
    check(f"{role}: PIN shown in service mode", "00 00 10 E1" in texts)
    # disable, enable
    st, r = s.post("remotes/enable", slot=0, serial="000101", on=0)
    check(f"{role}: disabled", st == 200 and r["code"] == "disabled", r)
    check(f"{role}: shown disabled", s.get("remotes")[1]["rows"][0]["disabled"])
    check(f"{role}: enabled", s.post("remotes/enable", slot=0, serial="000101", on=1)[1]["code"] == "enabled")
    # learn: the first remote reported, stored; the list read again shows it
    st, r = s.post("remotes/learn", seconds=30)
    check(f"{role}: learn started", st == 200 and r["code"] == "started" and r["job"]["kind"] == "learn", r)
    check(f"{role}: no write while it runs", s.post("remotes/remove", slot=0, serial="000101")[1]["code"] == "job_running")
    r = job_end(s)
    check(f"{role}: learned", r and r["job"]["code"] == "stored" and r["job"]["reports"][0]["serial"] == "0A0B0C"
          and r["job"]["reports"][0]["stored"], r)
    s.post("remotes/read")
    r = job_end(s)
    check(f"{role}: the new remote listed", r and [x["serial"] for x in r["rows"]] == ["000101", "0A0B0C"], r)
    # remove it again
    st, r = s.post("remotes/remove", slot=1, serial="0A0B0C")
    check(f"{role}: removed", st == 200 and r["code"] == "removed", r)
    check(f"{role}: gone from the list", [x["slot"] for x in s.get("remotes")[1]["rows"]] == [0])
    # typed: refused before any frame, then stored in an empty slot, edited, removed (spec 6.3, 6.7)
    check(f"{role}: typed add refused", s.post("remotes/add", serial="123456", key=2, counter=1)[1]["code"] == "args")
    st, r = s.post("remotes/add", serial="123456", key=0, counter=331, slot=1)
    check(f"{role}: typed add", st == 200 and r["code"] == "stored" and r["slot"] == 1, r)
    st, r = s.post("remotes/edit", slot=1, serial="123456", key=1, cmd=4, counter=332)
    check(f"{role}: edited", st == 200 and r["code"] == "edited", r)
    row = [x for x in s.get("remotes")[1]["rows"] if x["slot"] == 1]
    check(f"{role}: edit listed", row and row[0]["key"] == 1 and row[0]["cmd"] == 4 and row[0]["counter"] == 332, row)
    check(f"{role}: typed removed", s.post("remotes/remove", slot=1, serial="123456")[1]["code"] == "removed")
    # learn cancelled
    st, r = s.post("remotes/learn", seconds=60)
    st, r = s.post("remotes/cancel")
    check(f"{role}: learn cancelled", st == 200 and r["code"] == "cancelled", r)
    r = job_end(s)
    check(f"{role}: cancelled before a report", r and r["job"]["code"] in ("cancelled", "stored"), r)
    check(f"{role}: cancel with nothing running", s.post("remotes/cancel")[1]["code"] == "idle")
    s.post("service", on=0)


def receiver_tool():
    s = Server("--learn-serial", "0A0B0C", "--service-ms", "120000")
    try:
        receiver_pages(s, "tool")
    finally:
        s.close()


def receiver_control_unit():
    s = Server("--role", "control_unit", "--listen-ms", "1500", "--learn-serial", "0A0B0C", "--service-ms", "120000")
    try:
        st, r = s.post("remotes/read")
        check("control_unit: no read while listening", st == 409 and r["code"] == "bus_closed", r)
        check("control_unit: bus opens", until(lambda: s.get("info")[1]["bus"]["may_transmit"], 8))
        receiver_pages(s, "control_unit")
    finally:
        s.close()


def receiver_refusing_and_silent():
    s = Server("--receiver", "refusing")
    try:
        s.post("service", on=1, confirm=1)
        st, r = s.post("receiver/bit", bit=10, on=1)
        check("refusing: bit", st == 502 and r["code"] == "device_refused", r)
        st, r = s.post("receiver/pin", form={"value": 99, "value2": 99})
        check("refusing: PIN", st == 502 and r["code"] == "device_refused", r)
        s.post("remotes/read")
        job_end(s)
        st, r = s.post("remotes/remove", slot=0, serial="000101")
        check("refusing: remove", st == 502 and r["code"] == "device_refused", r)
        check("refusing: PIN unchanged", s.post("receiver/read")[1]["pin"]["value"] == 0)
    finally:
        s.close()
    s = Server("--receiver", "silent")
    try:
        st, r = s.post("receiver/read")
        check("silent: receiver", st == 504 and r["code"] == "no_reply", r)
        s.post("remotes/read")
        r = job_end(s, 30)
        check("silent: list", r and r["job"]["code"] == "no_reply" and r["job"]["unread"] == 5 and not r["listed"], r)
    finally:
        s.close()


def cu_job_end(s, limit=60.0, **a):
    """The control-unit pages' job once it no longer runs (a, addr: another node's)."""
    return until(lambda: (lambda r: r if r["job"] and not r["job"]["running"] else None)(s.get("cu/menu", **a)[1]), limit)


def cu_params(s, section):
    """Every register of a section, every page of them."""
    out, nxt = [], None
    while True:
        r = s.get("cu/params", section=section, **({"from": nxt} if nxt is not None else {}))[1]
        out += r["params"]
        nxt = r["next"]
        if nxt is None:
            return out


def cu_all(s):
    """The menu read, every section read, every register by its number."""
    st, m = s.post("cu/menu")
    check("cu: menu", st == 200 and m["menu"]["read"] and m["menu"]["sections"], m)
    regs = {}
    for sec in m["menu"]["sections"]:
        s.post("cu/section", n=sec["n"])
        r = cu_job_end(s)
        check(f"cu: section {sec['n']} read", r and r["job"]["code"] == "complete", r)
        regs.update({p["reg"]: p for p in cu_params(s, sec["n"])})
    return regs


def cu_pages(fixture):
    """The control-unit pages on one simulated unit: nothing before the bus was asked, then status and commands (free),
    the menu and its registers, writes only in service mode and validated before any frame, never offered where the
    menu does not offer them, read back after a refusal too (spec 3.1-3.5, 4.3-4.6, 8.1, 9.1)."""
    s = Server("--fixture", fixture, "--service-ms", "120000")
    try:
        st, r = s.get("cu")
        check(f"{fixture}: nothing known before a scan", st == 200 and not r["found"], r)
        check(f"{fixture}: no read without a unit", s.post("cu/read")[1]["code"] == "no_control_unit")
        s.post("nodes")
        st, r = s.post("cu/read")
        check(f"{fixture}: read", st == 200 and r["identity"]["product"] == "SIM-" + fixture.upper() and r["status"]["state"] == 5, r)
        check(f"{fixture}: product", r["identity"]["product_kind"] == ("ho7124" if fixture == "ho7124" else "other") and
              r["identity"]["product_label"] == ("HO7124" if fixture == "ho7124" else "Other"), r["identity"])
        # spec 5.1, 8.1: bits 1, 3, 4 decoded only for HO7124; the simulated flags are FF
        if fixture == "ho7124":
            check("ho7124: status flags", r["status"]["ho7124"] ==
                  {"positions_valid": True, "no_search": True, "parameters_ok": True}, r["status"])
        else:
            check(f"{fixture}: status flags raw", r["status"]["ho7124"] is None, r["status"])
        check(f"{fixture}: commands listed", {c["code"] for c in r["commands"]} == {1, 2, 3, 4, 5, 17, 18} and
              all(c["free"] for c in r["commands"]), r["commands"])
        pos = r["positions"]["values"]
        check(f"{fixture}: positions by the descriptor", pos and all("text" in p for p in pos), pos)
        g = r["goto"]
        check(f"{fixture}: 04/0F read", g and g["read"] and g["supported"] == (fixture != "barrier") and
              (fixture == "barrier" or g["single"] == (fixture == "sliding")), g)
        regs = cu_all(s)
        p81 = regs.get("81")
        check(f"{fixture}: pause time read", p81 and p81["writable"] and p81["desc"]["kind"] == "range", p81)
        st, r = s.post("cu/param", dev="04", e=p81["e"], reg="81", value=30)
        check(f"{fixture}: write needs service mode", st == 403 and r["code"] == "service_off", r)
        s.post("service", on=1, confirm=1)
        st, r = s.post("cu/param", dev="04", e=p81["e"], reg="81", value=251)
        check(f"{fixture}: out of range refused", st == 400 and r["code"] == "invalid", r)
        st, r = s.post("cu/param", dev="04", e=p81["e"], reg="81", value=30)
        check(f"{fixture}: write, read back", st == 200 and r["code"] == "set" and r["value"][0]["num"] == 30, r)
        check(f"{fixture}: the section shows it", next(p for p in cu_params(s, 0) if p["reg"] == "81")["values"][0]["num"] == 30)
        p11 = regs.get("11")
        st, r = s.post("cu/param", dev="04", e=p11["e"], reg="11", value=0, **({"index": 0} if p11["desc"]["indexes"] else {}))
        check(f"{fixture}: position not offered", st == 403 and r["code"] == "not_writable" and not p11["writable"], r)
        # a run command, free; the live state; the Stop
        s.post("service", on=0)
        st, r = s.post("cu/command", cmd="03")
        check(f"{fixture}: open", st == 200 and r["code"] == "sent", r)
        ev = until(lambda: (lambda c: c if c["event"] and c["event"]["state"] in (2, 4) else None)(s.get("cu")[1]))
        check(f"{fixture}: opening heard", ev, s.get("cu")[1])
        check(f"{fixture}: not listed", s.post("cu/command", cmd="06")[1]["code"] == "not_offered")
        check(f"{fixture}: Stop", s.post("cu/command", cmd="02")[1]["code"] == "queued")
        st, r = s.post("cu/hold", action="01", confirm="01")
        check(f"{fixture}: hold-to-run needs service mode", st == 403 and r["code"] == "service_off", r)
        check(f"{fixture}: the status read after the command over", until(lambda: not s.get("cu")[1]["busy"]["console"]))
        return s, regs
    except Exception:
        s.close()
        raise


def cu_swing():
    s, regs = cu_pages("swing")
    try:
        s.post("service", on=1, confirm=1)
        # indexed, by-index list, F2 taken (spec 4.3, 4.4)
        p24 = regs["24"]
        check("swing: index required", s.post("cu/param", dev="04", e=p24["e"], reg="24", value=20)[1]["code"] == "bad_index")
        st, r = s.post("cu/param", dev="04", e=p24["e"], reg="24", value=20, index=1)
        check("swing: leaf 2 written", st == 200 and r["code"] == "set", r)
        check("swing: by index, off the list", s.post("cu/param", dev="04", e=regs["8E"]["e"], reg="8E", value=2)[1]["code"] == "invalid")
        st, r = s.post("cu/param", dev="04", e=regs["85"]["e"], reg="85", value=9)
        check("swing: F2 read back", st == 502 and r["code"] == "device_refused" and r["read_back"] and r["match"], r)
        # a trigger the menu offers: the typed value again
        b4 = regs["B4"]
        check("swing: trigger needs the value again", b4["confirm"] and s.post("cu/param", dev="04", e=b4["e"], reg="B4", value=1)[1]["code"] == "confirm")
        st, r = s.post("cu/param", dev="04", e=b4["e"], reg="B4", value=1, confirm=1)
        check("swing: trigger confirmed", st == 200 and r["code"] == "not_read_back", r)
        # position learning (spec 9.1): the menu's action like any other, the value typed again, 1 only (00 would abort it
        # and erase the positions)
        check("swing: position search needs the value again", s.post("cu/param", dev="04", e=regs["0B"]["e"], reg="0B", value=1)[1]["code"] == "confirm")
        check("swing: position search 1 only", s.post("cu/param", dev="04", e=regs["0B"]["e"], reg="0B", value=0, confirm=0)[1]["code"] == "invalid")
        st, r = s.post("cu/param", dev="04", e=regs["0B"]["e"], reg="0B", value=1, confirm=1)
        check("swing: position search confirmed", st == 200 and r["sent"], r)
        check("swing: never read", regs["0B"]["values"] == [] and regs["B4"]["values"] == [], regs["0B"])
        st, r = s.post("cu/hold", action="01", confirm="01")
        check("swing: hold-to-run in service mode", st == 200 and r["code"] == "sent", r)
        # diagnostics (spec 8.2-8.5)
        st, r = s.post("cu/diag", page="io")
        check("swing: io", st == 200 and any(f["name"] == "STOP input type" and f["text"] == "NO" for f in r["page"]["fields"]), r)
        st, r = s.post("cu/diag", page="hw")
        check("swing: hw", any(f["word"] == 1 and f["v"] == 20 for f in r["page"]["fields"]), r)
        st, r = s.post("cu/diag", page="log")
        check("swing: log", len(r["page"]["entries"]) == 8 and r["page"]["entries"][0]["v"] == 3, r)
        st, r = s.post("cu/diag", page="bluebus")
        check("swing: bluebus", sum(d["installed"] for d in r["page"]["devices"]) == 2, r)
        st, r = s.post("cu/diag", page="selftest")
        check("swing: selftest page", st == 200 and r["page"]["result"] == 0, r)
        check("swing: diag cached", len(s.get("cu/diag")[1]["pages"]) == 5)
        check("swing: selftest needs confirm", s.post("cu/selftest")[1]["code"] == "confirm")
        # the dump
        st, r = s.post("cu/dump")
        check("swing: dump started", st == 200 and r["code"] == "started", r)
        r = cu_job_end(s, 90)
        check("swing: dump read", r and r["job"]["code"] == "complete", r)
        st, typ, body = s.raw("GET", "/console/api/cu/dump")
        d = body.decode()
        check("swing: dump text", st == 200 and "text/plain" in typ and "04/81 Pause time: 30 s" in d and "live:" in d, d[:400])
        check("swing: dump keeps secrets out", "04/0B: never read" in d, d)
    finally:
        s.close()


def cu_other(fixture):
    s, regs = cu_pages(fixture)
    try:
        s.post("service", on=1, confirm=1)
        if fixture == "sliding":  # 04/10 listed read-only by the menu; positions through the ratio (spec 4.5)
            check("sliding: one leaf, leaf 2 must be FFFF", s.post("cu/goto", leaf1=500, leaf2=500, confirm=500)[1]["code"] == "args")
            st, r = s.post("cu/goto", leaf1=500, leaf2=65535, confirm=500)
            check("sliding: goto sent", st == 200 and r["code"] == "sent" and r["moved"] and r["acked"], r)
            st, r = s.post("cu/param", dev="04", e=regs["10"]["e"], reg="10", value=1)
            check("sliding: ratio not offered", r["code"] == "not_writable", r)
            check("sliding: position unit", regs["21"]["desc"]["type"] == 0x25, regs["21"])
            st, r = s.post("cu/diag", page="io")
            check("sliding: no io page", st == 502 and r["code"] == "device_refused", r)
        else:  # a 1-byte level 10..100 (spec 4.5)
            check("barrier: goto not supported", s.post("cu/goto", leaf1=500, leaf2=65535, confirm=500)[1]["code"] == "goto_unsupported")
            check("barrier: below range", s.post("cu/param", dev="04", e=regs["42"]["e"], reg="42", value=5)[1]["code"] == "invalid")
            st, r = s.post("cu/param", dev="04", e=regs["42"]["e"], reg="42", value=60)
            check("barrier: set", st == 200 and r["code"] == "set", r)
    finally:
        s.close()


def cu_ho7124():
    """The swing unit with spec 5.1's HO7124 identity: the console names the product and decodes 04/01's HO7124 bits;
    go to position needs service mode and its confirmation (spec 5.2)."""
    s, regs = cu_pages("ho7124")
    try:
        check("ho7124: goto needs service mode", s.post("cu/goto", leaf1=500, leaf2=500, confirm=500)[1]["code"] == "service_off")
        s.post("service", on=1, confirm=1)
        check("ho7124: goto needs its target again", s.post("cu/goto", leaf1=500, leaf2=500, confirm=501)[1]["code"] == "confirm")
        check("ho7124: goto out of range", s.post("cu/goto", leaf1=1001, leaf2=500, confirm=1001)[1]["code"] == "args")
        check("ho7124: goto needs both targets", s.post("cu/goto", leaf1=500, leaf2=500, confirm=500)[1]["code"] == "confirm")
        st, r = s.post("cu/goto", leaf1=500, leaf2=500, confirm="500,500")
        check("ho7124: goto sent and moved", st == 200 and r["code"] == "sent" and r["sent"] and r["acked"] and r["moved"], r)
    finally:
        s.close()


def cu_control_unit_role():
    s = Server("--role", "control_unit", "--listen-ms", "1500")
    try:
        for method, path in (("GET", "cu"), ("POST", "cu/read"), ("POST", "cu/menu"), ("POST", "cu/command")):
            st, r = s.call(method, path, **({"cmd": "03"} if path == "cu/command" else {}))
            check(f"control_unit role: {path}", (path == "cu" and st == 200 and not r["found"]) or r["code"] == "role", r)
    finally:
        s.close()


def devices():
    """Every node's settings: the control unit's by default, a power supply's and a second receiver's by address, a
    write through the editor on the power supply, never the receiver's own registers there, the dump per node, the
    receiver pages of the second receiver (spec 4.4-4.6, 5.3, 6.1, 6.6)."""
    s = Server("--devices", "--service-ms", "120000")
    try:
        st, n = s.post("nodes")
        kinds = {x["addr"]: x["kind"] for x in n["nodes"]}
        check("devices: scan", n["found"] == 4 and kinds == {"0003": "control_unit", "000A": "receiver", "0011": "device",
                                                               "000B": "receiver"}, n)
        st, m = s.post("cu/menu", auto=1)
        check("devices: the control unit by default", st == 200 and m["addr"] == "0003" and m["job"] is None, m)
        check("devices: the same by address", s.get("cu/menu", addr="0003")[1]["menu"]["entries"] == m["menu"]["entries"])
        check("devices: an unknown node", s.post("cu/menu", addr="0022")[1]["code"] == "unknown_node")
        st, m = s.post("cu/menu", addr="0011", auto=1)
        check("devices: psu menu", st == 200 and m["menu"]["dev"] == "11" and m["menu"]["entries"] == 6 and m["job"]["kind"] == "values", m)
        r = cu_job_end(s, addr="0011")
        check("devices: psu values", r and r["job"]["code"] == "complete" and r["menu"]["sections"][0]["read"] == 6, r)
        ps = {p["reg"]: p for p in s.get("cu/params", addr="0011", section=0)[1]["params"]}
        check("devices: psu registers", ps["15"]["writable"] and not ps["02"]["writable"] and ps["15"]["name"] == "Battery type", ps)
        check("devices: psu write needs service mode", s.post("cu/param", addr="0011", dev="11", e=5, reg="15", value=3)[1]["code"] == "service_off")
        s.post("service", on=1, confirm=1)
        st, r = s.post("cu/param", addr="0011", dev="11", e=5, reg="15", value=3)
        check("devices: psu write", st == 200 and r["code"] == "set" and r["match"], r)
        check("devices: psu list checked", s.post("cu/param", addr="0011", dev="11", e=5, reg="15", value=7)[1]["code"] == "invalid")
        st, r = s.post("cu/psu", addr="0011")
        regs = {x["reg"]: x for x in r.get("regs", [])}
        check("devices: psu page", st == 200 and regs["02"]["text"] == "Charged" and regs["12"]["text"] is None
              and "08" not in regs and regs["12"]["hex"] == "0D7A0CE4", r)
        check("devices: psu page cached", s.get("cu/psu", addr="0011")[1]["regs"] == r["regs"])
        check("devices: psu page of a receiver", s.post("cu/psu", addr="000A")[1]["code"] == "not_psu")
        st, m = s.post("cu/menu", addr="000B", auto=1)
        check("devices: second receiver's information menu", st == 200 and m["menu"]["dev"] == "00", m)
        cu_job_end(s, addr="000B")
        st, r = s.post("cu/param", addr="000B", dev="00", e=0, reg="09", value=1, confirm=1)
        check("devices: a receiver's menu not through the editor", st == 403 and r["code"] == "not_writable", r)
        check("devices: dev must match the menu", s.post("cu/param", addr="0011", dev="04", e=5, reg="15", value=3)[1]["code"] == "stale")
        s.post("cu/dump", addr="0011")
        check("devices: psu dump read", (cu_job_end(s, addr="0011") or {}).get("job", {}).get("code") == "complete")
        st, ctype, body = s.raw("GET", "/console/api/cu/dump?addr=0011")
        check("devices: psu dump", st == 200 and b"device 11 at 0011" in body and b"diagnostics:" not in body, body)
        st, r = s.post("receiver/read", addr="000B")
        check("devices: second receiver read", st == 200 and r["addr"] == "000B" and r["word"] == "FFFF", r)
        check("devices: the host's receiver shown again", s.get("receiver")[1]["addr"] == "000A")
    finally:
        s.close()


def firmware_upload(s):
    """The upload is claimed only with the header, the raw image type and service mode, decided before any body byte;
    POST /update is closed before its body: a slow body never reaches an uploader or holds the server."""
    # an app image's first bytes: magic E9, the app descriptor's magic word at offset 32 (ESP-IDF image format)
    image = bytes([0xE9]) + bytes(31) + bytes([0x32, 0x54, 0xCD, 0xAB]) + bytes(range(256)) * 400
    hdr = {"X-Gate-Console": "1", "Content-Type": "application/octet-stream"}
    # refused: the answer (here 403 upload_refused, the reading side shut) comes while the announced body has not been
    # sent; on the device ESPHome's server finds the reading side shut and answers a bare 400 itself (README)
    for name, h in (("service mode off", hdr), ("no header", {"Content-Type": "application/octet-stream"}),
                    ("multipart", {"X-Gate-Console": "1", "Content-Type": "multipart/form-data; boundary=x"})):
        with socket.create_connection(("127.0.0.1", s.port), timeout=5) as c:
            head = "".join(f"{k}: {v}\r\n" for k, v in h.items())
            c.sendall(f"POST /console/api/ota HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 1000000\r\n{head}\r\n".encode())
            check(f"upload refused: {name}", c.recv(64).startswith(b"HTTP/1.1 403"))
    s.post("service", on=1, confirm=1)
    st, typ, body = s.raw("POST", "/console/api/ota", body=image, headers=hdr)
    check("upload in service mode", st == 200 and json.loads(body) == {"ok": True, "code": "updated", "bytes": len(image)}, body)
    # service mode ends while the image comes in: checked again before the image is taken, refused, nothing switched
    with socket.create_connection(("127.0.0.1", s.port), timeout=5) as c:
        head = "".join(f"{k}: {v}\r\n" for k, v in hdr.items())
        c.sendall(f"POST /console/api/ota HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: {len(image)}\r\n{head}\r\n".encode())
        c.sendall(image[: len(image) // 2])
        s.post("service", on=0)
        c.sendall(image[len(image) // 2:])
        answer = b""
        while chunk := c.recv(4096):  # the server closes after its answer
            answer += chunk
        check("upload: service mode ended during it", answer.startswith(b"HTTP/1.1 403") and b"upload_refused" in answer, answer)
    s.post("service", on=1, confirm=1)
    st, typ, body = s.raw("POST", "/console/api/ota", body=bytes([0xFF]) * 4096, headers=hdr)
    check("upload: not an app image", st == 400 and json.loads(body)["code"] == "ota_image", body)
    s.post("service", on=0)
    # /update: closed after the headers, while the body is still coming slowly
    with socket.create_connection(("127.0.0.1", s.port), timeout=5) as c:
        c.sendall(b"POST /update HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/octet-stream\r\nContent-Length: 1000000\r\n\r\n")
        t0 = time.time()
        got = b""
        try:
            for _ in range(20):
                c.sendall(b"x" * 10)
                time.sleep(0.05)
            got = c.recv(64)
        except OSError:
            pass  # reset: the server stopped reading
        check("/update closed before its body", (got == b"" or got.startswith(b"HTTP/1.1 403")) and time.time() - t0 < 4, got)


def settings_tab():
    """The Device tab on a pretend network: no password in any answer, every write needs service mode, the rules."""
    s = Server("--net")
    try:
        st, r = s.get("settings")
        check("settings: managed", st == 200 and r["managed"] and r["ap_default"] and r["first_boot"] and not r["lan_login"], r)
        check("settings: connection signal", r.get("link", {}).get("rssi") == -61, r)
        check("settings: networks", r["networks"][1] == {"ssid": 'Guest "open"', "rssi": -70, "lock": False}, r)
        check("settings: banner", s.get("info")[1]["ap_warn"] is True)
        writes = {"wifi": {"ssid": "Home", "form": {"psk": "sekret-wifi"}},
                  "login": {"user": "owner", "form": {"password": "sekret-login"}},
                  "ap": {"form": {"password": "sekret-ap-pw"}}, "fallback": {"on": 0}, "language": {"lang": "en"},
                  "reset": {"confirm": "reset"}}
        for what, a in writes.items():
            check(f"settings/{what} needs service mode", s.post("settings/" + what, **a)[1]["code"] == "service_off")
        s.post("service", on=1, confirm=1)
        check("settings: fallback needs a changed password", s.post("settings/fallback", on=1)[1]["code"] == "ap_default")
        check("settings: short ap password", s.post("settings/ap", form={"password": "short"})[1]["code"] == "args")
        for what, a in (("wifi", {"ssid": "Home", "psk": "sekret-wifi"}), ("login", {"user": "owner", "password": "sekret-login"}),
                        ("ap", {"password": "sekret-ap-pw"})):
            check(f"settings/{what}: secret in the query refused", s.post("settings/" + what, **a)[1]["code"] == "secret_in_query")
        for what, a in writes.items():
            if what != "reset":
                st, r = s.post("settings/" + what, **a)
                check(f"settings/{what}", st == 200 and r["code"] == "accepted", r)
        check("settings: fallback now", s.post("settings/fallback", on=1)[1]["code"] == "accepted")
        check("settings: language not built in", s.post("settings/language", lang="pl")[1]["code"] == "args")
        # ordinary arguments in the form body too; a missing one is refused, not taken as empty
        check("settings: language in the body", s.post("settings/language", form={"lang": "en"})[1]["code"] == "accepted"
              and s.get("settings")[1]["language"] == "en")
        check("settings: language missing", s.post("settings/language", body=b"")[1]["code"] == "args"
              and s.get("settings")[1]["language"] == "en")
        check("settings: language explicitly empty", s.post("settings/language", form={"lang": ""})[1]["code"] == "accepted"
              and s.get("settings")[1]["language"] == "")
        st, r = s.get("settings")
        check("settings: stored", r["lan_login"] and not r["ap_default"] and r["fallback"] and r["wifi"]["ssid"] == "Home", r)
        # passwords travel in the form body of a POST only: never in an answer
        for path in ("settings", "info"):
            st, raw = s.raw("GET", "/console/api/" + path)[0], s.raw("GET", "/console/api/" + path)[2]
            check(f"settings: no password in {path}", b"sekret" not in raw and b"gate_admin" not in raw and b"password" not in raw, raw)
        check("settings: reset confirm", s.post("settings/reset", confirm="yes")[1]["code"] == "confirm")
        check("settings: reset", s.post("settings/reset", confirm="reset")[1]["code"] == "resetting")
        st, r = s.get("settings")
        check("settings: after reset", r["ap_default"] and not r["fallback"] and not r["lan_login"] and r["wifi"]["ssid"] is None, r)
    finally:
        s.close()
    s = Server()
    try:
        firmware_upload(s)
        st, r = s.get("settings")
        check("settings: not managed", r["managed"] is False)
        check("settings: connection in a plain build", r.get("link") == {"connected": True, "ssid": "HomeNet", "ip": "192.0.2.10", "rssi": -61}, r)
        check("settings: no writes", s.post("settings/ap", form={"password": "12345678"})[1]["code"] == "not_managed")
    finally:
        s.close()


tool_role()
raw_off_and_no_cu()
control_unit_role()
receiver_tool()
receiver_control_unit()
receiver_refusing_and_silent()
cu_swing()
cu_other("sliding")
cu_other("barrier")
cu_ho7124()
cu_control_unit_role()
devices()
settings_tab()
print(f"test_api: {checks - fails} of {checks} checks passed" if not fails else f"test_api: {fails} FAILED")
sys.exit(1 if fails else 0)
