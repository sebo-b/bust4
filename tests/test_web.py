#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""The console page, checked without a browser: every text the page shows comes from the English table (web/i18n/en.js),
every key the scripts ask for and every code the API answers with is in it, no text is written straight into the page,
the scripts parse, and the generator builds the page.

    python3 tests/test_web.py
"""

from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parent.parent
WEB = REPO / "web"
sys.path.insert(0, str(REPO / "tools"))
import embed_web  # noqa: E402

fails = []
en = (WEB / "i18n" / "en.js").read_text(encoding="utf-8")
keys = set(re.findall(r"^\s*'([\w.]+)':", en, re.M))
scripts = {p.name: p.read_text(encoding="utf-8") for p in WEB.glob("*.js")}

# Polish: every English key, plus our own wording for the tables the API sends in the spec's English (state, command,
# register, diagnostic field names, ...). English has a few, where a clearer name says what the spec says.
pl = (WEB / "i18n" / "pl.js").read_text(encoding="utf-8")
plkeys = set(re.findall(r"^\s*'([\w.]+)':", pl, re.M))
TABLE = ("state.", "cause.", "flash.", "advanced.", "cmd.", "reg.", "type.", "unit.", "list.", "io.", "hw.", "bb.", "product.")


def texts(js):
    return {k: v for k, v in re.findall(r"^\s*'([\w.]+)':\s*'(.*)',?\s*$", js, re.M)}


def placeholders(s):
    return set(re.findall(r"\{(\w+)\}", s))


entexts, pltexts = texts(en), texts(pl)
for k in sorted(keys - plkeys):
    fails.append(f"pl.js lacks {k}")
for k in sorted(keys & plkeys):
    if placeholders(entexts.get(k, "")) != placeholders(pltexts.get(k, "")):
        fails.append(f"pl.js {k}: placeholders differ")

# The table keys the API can send, from the generated tables and the console's diagnostic field names
tables = (REPO / "lib/src/proto/tables.inc").read_text(encoding="utf-8")


def codes(name):
    body = re.search(r"const CodeName " + name + r"\[\] = \{(.*?)\};", tables, re.S)[1]
    return re.findall(r'\{0x([0-9A-F]{2}), "', body)


want_tables = {f"state.{int(c, 16)}" for c in codes("STATES")}
want_tables |= {f"cause.{int(c, 16)}" for c in codes("CAUSES")}
want_tables |= {f"flash.{int(c, 16)}" for c in codes("FLASH")}
want_tables |= {f"advanced.{int(c, 16)}" for c in codes("ADVANCED")}
want_tables |= {f"cmd.{c}" for c in codes("COMMANDS")}
want_tables |= {f"unit.{c}" for c in codes("UNITS")}
for name in re.findall(r"\{0x(F3|F4|F5), \w+,", tables):
    unit = {"F3": "COMMAND_MODES", "F4": "OUTPUTS", "F5": "FUNCTION_MODES"}[name]
    want_tables |= {f"list.{name}.{c}" for c in codes(unit)}
want_tables |= {f"type.{t}" for t in range(1, 6)}  # 04/00 (spec 5.2)
want_tables |= {f"product.{p}" for p in ("ho7124", "ho7124_old", "spop7124", "other")}  # spec 5.1
regs = re.search(r"const RegRow REGS\[\] = \{(.*?)\};", tables, re.S)[1]
want_tables |= {f"reg.{d}.{r}" for d, r in re.findall(r"\{0x([0-9A-F]{2}), 0x([0-9A-F]{2}),", regs)}
want_tables |= set(re.findall(r'"((?:io|hw|bb)\.[\w.]+)"', cu_source := (REPO / "lib/src/console/cu.cpp").read_text(encoding="utf-8")))
# Help only for a register the spec names (help.<dev>.<reg>), a configuration bit it names (rxhelp.<bit>, spec 6.6),
# a module mask bit (module.<bit>, spec 8.1)
spec_regs = {f"{d}.{r}" for d, r in re.findall(r"\{0x([0-9A-F]{2}), 0x([0-9A-F]{2}),", regs)}
_bits = re.search(r"CONFIG_BITS\[\] = \{(.*?)\};", tables, re.S)[1]
for k in sorted(keys):
    if k.startswith("help.") and k[5:] not in spec_regs:
        fails.append(f"en.js {k}: help for a register the spec does not name")
    if k.startswith("rxhelp.") and f"0x{int(k[7:]):02X}" not in _bits:
        fails.append(f"en.js {k}: help for a configuration bit the spec does not name")
    if k.startswith("module.") and k[7:] not in {str(b) for b in range(4)} | {"x"}:
        fails.append(f"en.js {k}: not a module mask bit (spec 8.1)")
for k in sorted(want_tables - plkeys):
    fails.append(f"pl.js lacks table key {k}")
for k in sorted(plkeys - keys - want_tables):
    fails.append(f"pl.js has a key no table or English key has: {k}")

# Keys asked for by name
for name, js in scripts.items():
    for key in re.findall(r"\bt\(\s*'([^']+)'\s*[,)]", js):
        if key not in keys:
            fails.append(f"{name}: t('{key}') is not in en.js")
    # keys built from a prefix: every value the prefix can take is checked below
    for prefix in re.findall(r"\bt\(\s*'([\w.]+\.)'\s*\+", js):
        if prefix not in ("tab.", "role.", "kind.", "code.", "rxbit.", "rxhelp.", "help.", "module."):
            fails.append(f"{name}: t('{prefix}' + ...) has no check here")

# What the API sends that the page shows by key: pages, roles, node kinds, codes
console = (REPO / "lib/src/console/console.cpp").read_text(encoding="utf-8")
receiver = (REPO / "lib/src/console/receiver.cpp").read_text(encoding="utf-8")
cu = (REPO / "lib/src/console/cu.cpp").read_text(encoding="utf-8")
sources = console + receiver + cu + (REPO / "lib/src/console/raw.cpp").read_text(encoding="utf-8")
sources += (REPO / "components/gate_console/gate_console.cpp").read_text(encoding="utf-8")
pages = set()
for body in re.findall(r"static const char \*const (?:TOOL|CU)\[\] = \{([^}]*)\}", console):
    pages |= set(re.findall(r'"(\w+)"', body))
kinds = set(re.findall(r'"(\w+)"', re.search(r"const char \*kind = (.*?);", console, re.S)[1]))
codes = set(re.findall(r'(?:fail_|error)\(\s*\d+,\s*"(\w+)"', sources))  # fail_(403, "code", ...), error(...)
codes |= set(re.findall(r'\{&\w+, "(\w+)", \d+\}', sources))  # transport errors
codes |= set(re.findall(r'return "(\w+)";\s*// the safety floor', sources))
for first in re.findall(r"reply_\(([^,]*?(?:\?[^,]*:[^,]*?)?),", sources):  # reply_("ok", ...), reply_(x ? "on" : "off", ...)
    codes |= set(re.findall(r'"(\w+)"', first))
codes |= set(re.findall(r'\\?"code\\?":\\?"(\w+)', sources))  # JSON written out whole
# receiver jobs and results: j->code = "...", const char *done = ..., the receiver's own refusal, the default code
for expr in re.findall(r"(?:->code = |->note = |const char \*done = |fail_\(\d+, )([^;]*?)(?:;|, p\.error)", receiver):
    codes |= set(re.findall(r'"(\w+)"', expr))
codes |= set(re.findall(r'return "(\w+)";', receiver))
codes |= set(re.findall(r'err_code\([^)]*"(\w+)", \d+\)', sources))
# control-unit pages: the job's end, the write's outcome (over("..."), reply_(a ? "x" : b ? "y" : "z", ...), code = ... ? "x")
for line in cu.splitlines():
    if re.search(r'\bover\(|reply_\(|\bcode = |^\s*: w\.error ==', line):
        codes |= {c for c in re.findall(r'"(\w+)"', line) if c != "failed" or "code" in line}
# receiver configuration bits by number, from the spec's table (spec 6.6)
tables = (REPO / "lib/src/proto/tables.inc").read_text(encoding="utf-8")
rxbits = {str(int(b, 16)) for b in re.findall(r"\{0x([0-9A-F]{2}), \"", re.search(r"CONFIG_BITS\[\] = \{(.*?)\};", tables, re.S)[1])}
for group, values in (("tab", pages), ("role", {"tool", "control_unit"}), ("kind", kinds), ("code", codes), ("rxbit", rxbits)):
    for v in values:
        if f"{group}.{v}" not in keys:
            fails.append(f"en.js lacks {group}.{v}")
if len(pages) < 4 or len(kinds) < 4 or len(codes) < 40 or len(rxbits) != 12:
    fails.append(f"the API scan found too little: {len(pages)} pages, {len(kinds)} kinds, {len(codes)} codes")

# A go-to is one POST, never retried past a Stop; the page drops a pending one when Stop is pressed
if "postWhenFree('cu/goto'" in scripts.get("cu.js", ""):
    fails.append("cu.js: cu/goto uses the retry loop")
if "state.gotoAbort.abort()" not in scripts.get("app.js", ""):
    fails.append("app.js: the Stop does not abort a pending go-to")

# The page as the reference describes it (docs/reference/gate_console.md): the Stop is never behind a dialog, what
# cannot be undone is confirmed by what the operator types, and nothing the operator is using is redrawn away.
app_js, bus_js, cu_js = (scripts.get(p, "") for p in ("app.js", "bus.js", "cu.js"))
ui_js, settings_js = scripts.get("ui.js", ""), scripts.get("settings.js", "")
if "showModal" in ui_js:
    fails.append("ui.js: a modal dialog makes the Stop inert")
if "c.free ? null : hex2(c.code)" not in cu_js:
    fails.append("cu.js: a special run command is not confirmed by typing its code")
if "t('hold.send'), hex2(a)" not in cu_js:
    fails.append("cu.js: hold-to-run is not confirmed by typing its action code")
if "goto1.value.trim() === ''" not in cu_js:
    fails.append("cu.js: a cleared go-to target is not refused")
if "shown(dd, w) !== Number(input.value)" not in cu_js:
    fails.append("cu.js: a value the scale cannot represent is not refused")
if "name == null ? null" not in cu_js:
    fails.append("cu.js: an unnamed state is translated anyway (spec 3.4)")
if "r.stale ? h(" not in cu_js:
    fails.append("cu.js: a stale diagnostic page carries no warning")
if "const typing" not in ui_js or "typing(" not in cu_js or "typing(" not in scripts.get("receiver.js", ""):
    fails.append("polling may rebuild a control the operator is using")
if "input.dataset.drawn" not in cu_js or "draw(true)" in cu_js or "f.input && !dirty(f)" not in cu_js:
    fails.append("cu.js: a fetch may overwrite an editor's unsaved value")
if "row.fields.some(dirty)" not in cu_js or "row.fields = Array.from({length: n}" not in cu_js:
    fails.append("cu.js: only a register's first field is watched for unsaved edits")
if "rows.set(key, paramRow(p, ctx))" not in cu_js or "const place = " not in cu_js or "fill(list," in cu_js \
        or "fill(top," in cu_js or "focusout" in cu_js:
    fails.append("cu.js: a redraw rebuilds rows, sections or the header, moving the focused control or racing a Save")
if "s < row.setDone" not in cu_js or "g !== row.gen" not in cu_js or "clearTimeout(row.timer)" not in cu_js:
    fails.append("cu.js: a superseded save's retry or a stale fetch may replace a newer value or edit")
if "row.submitted[i] ?? readValue(i)" not in cu_js or "restore(i);" not in cu_js:
    fails.append("cu.js: Cancel does not restore the field to the submitted or last read value")
if "rows.get(key).fail(g)" not in cu_js or "ctx.refresh(key, g, true)" not in cu_js or "t('param.unverified')" not in cu_js:
    fails.append("cu.js: a write whose read-back fetch failed shows the pre-write value as current, or is never retried")
if "for (const r of rows.values()) { clearTimeout(r.timer); if (r.asking) r.asking.cancel(); }" not in cu_js \
        or "rows.delete(k); if (r.asking) r.asking.cancel();" not in cu_js:
    fails.append("cu.js: closing the settings view or dropping a row leaves its retry running or its confirmation open")
if "if (r.busy && !(job && job.running)) timer = setTimeout(poll, 1000);" not in scripts.get("receiver.js", ""):
    fails.append("receiver.js: the 'device is using the receiver' banner stays after the device's own work ended")
if "if (row.busy || reshaped()) return;" not in cu_js or "f.btn.disabled = row.busy || reshaped()" not in cu_js \
        or "finally { row.busy = false; lock(); }" not in cu_js or "row.inflight" in cu_js:
    fails.append("cu.js: a row can have two writes out at once, or its Write buttons stay off after one settles")
_dispatch = cu_js.find("row.submitted[i] = sent; f.input.dataset.drawn = sent;")
if _dispatch < 0 or _dispatch > cu_js.find("postWhenFree('cu/param'") or "setField(f, sent)" in cu_js:
    fails.append("cu.js: the submitted value is captured on the write's answer, or written into the field, so an edit "
                 "made during the confirmation or the write is overwritten")
# Nothing goes on the wire from stale state: the row and its form are checked after the confirmation and before every
# try of the retry loop, also against a form fetched while the write is out
if "t('param.reshaped')" not in cu_js or "if (!current(form)) return toast(t('param.not_sent')" not in cu_js \
        or "postWhenFree('cu/param', args, () => current(form)" not in cu_js \
        or "ctx.rows.get(key) === row && row.shape === form && !reshaped()" not in cu_js \
        or "if (row.posting) { row.next = q; return lock(); }" not in cu_js \
        or "const reshaped = () => row.shape !== shape(latest());" not in cu_js \
        or "if (row.next) { row.p = row.next; row.next = null; }" not in cu_js \
        or "notice.querySelector('button').disabled = row.posting;" not in cu_js or "row.seen" in cu_js \
        or "if (gen !== viewGen || (ok && !ok())) return undefined;" not in scripts.get("receiver.js", "") \
        or "if (!reshaped()) for" not in cu_js:
    fails.append("cu.js: controls built for another form of a register, or a row the view dropped, can still write")
if "(q.values || []).length" not in cu_js or "(row.p.values || [])[i]" not in cu_js or "text((q.values || [])[i])" not in cu_js:
    fails.append("cu.js: an unread register (no values in the API answer) breaks the row or keeps its old value")
if "if (asked) asked(null);" not in ui_js or "p.cancel = " not in ui_js or "done(null);" not in ui_js:
    fails.append("ui.js: a second confirmation leaves the first one's caller waiting, or a confirmation cannot be cancelled")
# The header and its Stop stay above an open dialog (not modal, so the Stop is never behind it, ui.js)
_css = (WEB / "style.css").read_text()
_hz, _dz = (re.search(r"%s\{[^}]*z-index:(\d+)" % k, _css) for k in (r"\nheader", r"dialog\[open\]"))
if not _hz or not _dz or int(_hz.group(1)) <= int(_dz.group(1)):
    fails.append("style.css: an open dialog can cover the header's Stop")
# A narrow phone: the header wraps (its Stop never past the right edge) and an open dialog sits below it as it is
if "flex-wrap:wrap" not in _css.split("\nheader{", 1)[-1].split("}", 1)[0] or "var(--hdr" not in _css \
        or "hdrHeight();  // now" not in (WEB / "ui.js").read_text():
    fails.append("style.css/ui.js: the header does not wrap on a phone, or a dialog opens under a tall header")
# A mistyped word keeps the dialog open and says so (not a silent Cancel); the word is trimmed as the input is; text
# typed for another form of a register does not carry into the new one
if "toast(t('dialog.mismatch'" not in ui_js or "d.show();\n        return inp.focus();" not in ui_js:
    fails.append("ui.js: a mistyped confirmation word drops the operator's edit without telling them")
if "word = String(word ?? '').trim() || String(value);" not in cu_js:
    fails.append("cu.js: a confirmation word with spaces around it can never be typed, or an empty one skips the check")
if "if (row.shape !== undefined && row.shape !== shape(q)) row.submitted = [];" not in cu_js:
    fails.append("cu.js: text written in an old form of a register is shown as clean in its new form")
# A confirmation the page closed (another row's ask(), the view left) is not the operator's Cancel: the draft stays and
# no "not sent" toast follows; the word to type is what the operator entered, not the wire value
_quiet = cu_js.find("if (yes == null) return;")
if _quiet < 0 or _quiet > cu_js.find("if (!current(form)) return toast(t('param.not_sent')") \
        or "t('param.write'), word);" not in cu_js or "input.selectedOptions[0].textContent);" not in cu_js \
        or "save(i, w, input.value, input.value);" not in cu_js:
    fails.append("cu.js: a closed confirmation drops the draft or toasts, or the operator types the wire value")
_stale = cu_js.find("if (s < (applied[n] || 0)) return;")
if _stale < 0 or _stale > cu_js.find("params[n] = got;"):
    fails.append("cu.js: an older section fetch answering last can overwrite the cache or rows of a newer one")
if "r.lost" not in bus_js:
    fails.append("bus.js: lost frames are not shown or exported")
if "evicted" not in bus_js:
    fails.append("bus.js: frames evicted from the view are not counted or exported")
if not re.search(r"post\('raw',[^;]*undefined,\s*\{hex:", bus_js):
    fails.append("bus.js: the raw frame is not sent in the form body")
if "was && !s.on && state.tab" not in app_js:
    fails.append("app.js: service mode ending does not rebuild the tab")
if "location.hash = p" not in app_js:
    fails.append("app.js: a tab click shows the tab twice")
if "id: 'store-failed'" not in settings_js or "$('store-failed')" not in app_js:
    fails.append("settings.js: the store warning does not follow /info polls while the tab is open")
if "viewGen++" not in app_js or "gen !== viewGen" not in scripts.get("receiver.js", ""):
    fails.append("a retry loop is not tied to the tab that started it")
if "hashchange" not in app_js:
    fails.append("app.js: browser history does not switch tabs")
if not re.search(r"fill\(main\);\s+banner\(\);", app_js):
    fails.append("app.js: the banner is not rebuilt on a tab change")
if "info.motion" in settings_js or "ota.motion" in settings_js:
    fails.append("settings.js: the upload still has the motion preflight")
if "x.status ? t('settings.ota.refused') : t('settings.ota.lost')" not in settings_js:
    fails.append("settings.js: a lost upload is reported as a device refusal")

# No text straight into the page: literals as element text, toasts, dialogs, titles, placeholders
LITERAL = r"""(['"`])(?=[^'"`]*[A-Za-z]{2})[^'"`]*\1"""
patterns = [
    rf"\bh\('\w+',\s*(?:\{{[^{{}}]*\}}|null)\s*,\s*{LITERAL}",
    rf"textContent\s*=\s*{LITERAL}",
    rf"\b(?:toast|ask)\(\s*{LITERAL}",
    rf"\b(?:placeholder|title):\s*{LITERAL}",
]
for name, js in scripts.items():
    for p in patterns:
        for m in re.finditer(p, js):
            fails.append(f"{name}: text not through t(): {m[0][:80]}")
# Text from the bus or the device reaches the page as text only: no HTML sink, nothing evaluated
SINKS = r"\b(?:innerHTML|outerHTML|insertAdjacentHTML|document\.write|eval|Function|setHTMLUnsafe|createContextualFragment)\b"
for name, js in scripts.items():
    for m in re.finditer(SINKS, js):
        fails.append(f"{name}: an HTML or code sink: {m[0]}")
html = (WEB / "index.html").read_text(encoding="utf-8")
body = re.sub(r"<(script|style|title)\b.*?</\1>", "", html, flags=re.S)
for text in re.findall(r">([^<]+)<", body):
    if text.strip():
        fails.append(f"index.html: text not through t(): {text.strip()!r}")

# The scripts parse, the page builds with its tables, in order
# node --check, or bun's transpiler where node is bun's
node, bun = shutil.which("node"), shutil.which("bun")
check = [bun, "build", "--no-bundle"] if bun else [node, "--check"] if node else None
if check:
    for p in sorted(WEB.rglob("*.js")):
        r = subprocess.run(check + [str(p)], capture_output=True, text=True)
        if r.returncode:
            fails.append(f"{p.name}: {r.stderr.strip()[:300]}")
# The Device tab's own checks. Its Wi-Fi limits are the device's (lib/src/console/settings.cpp), run on cases at
# each edge; a Wi-Fi watch that ends when the tab is left or a newer save starts, also after a read under way; a first
# boot that opens on the Device tab.
rules = (REPO / "lib/src/console/settings.cpp").read_text(encoding="utf-8")
for text in ("!s.empty() && s.size() <= 32", "if (s.empty()) return true;", "if (s.size() == 64)",
             "s.size() >= 8 && s.size() <= 63 && printable(s)", "c >= 0x20 && c <= 0x7E"):
    if text not in rules:
        fails.append(f"settings.cpp: the Wi-Fi rule {text!r} changed: check wifiBad in settings.js")
WIFI_CASES = [("", "", "ssid"), ("x" * 32, "", None), ("x" * 33, "", "ssid"), ("\u00e9" * 16, "", None),
              ("\u00e9" * 17, "", "ssid"), ("a\u0000b", "", "ssid"), ("Home", "1234567", "psk"),
              ("Home", "12345678", None), ("Home", "p" * 63, None), ("Home", "p" * 64, "psk"),
              ("Home", "aF" * 32, None), ("Home", "aG" * 32, "psk"), ("Home", "pass\u00e9word", "psk"),
              ("Home", "pass\tword", "psk"), ("Home", "pass word~", None)]
settings_js = scripts["settings.js"]
runner = shutil.which("node") or shutil.which("bun")
if runner:
    cases = ",".join(f"[{name!r},{psk!r}]" for name, psk, _ in WIFI_CASES)
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / "wifi.js").write_text(settings_js + f"\nconsole.log(JSON.stringify([{cases}].map(c => wifiBad(...c))));\n")
        r = subprocess.run([runner, str(Path(d) / "wifi.js")], capture_output=True, text=True)
    got = r.stdout.strip()
    want = "[" + ",".join("null" if w is None else f'"{w}"' for _, _, w in WIFI_CASES) + "]"
    if got != want:
        fails.append(f"settings.js wifiBad: {got or r.stderr.strip()[:300]} != {want}")
for text in ("if (my !== watchGen) return;", "return stopWatch;", "wifiSection.replaceWith(next)", "++n < 25"):
    if text not in settings_js:
        fails.append(f"settings.js: the Wi-Fi watch lacks {text!r}")
if "i.setup ? 'settings'" not in scripts["app.js"]:
    fails.append("app.js: a unit still to set up does not open on the Device tab")

page = embed_web.build_page(["en"])
if "<script src=" in page or 'href="style.css"' in page or "I18N.en = {" not in page:
    fails.append("embed_web: the page still refers to separate files")
both = embed_web.build_page(["en", "pl"])
if "I18N.en = {" not in both or "I18N.pl = {" not in both or '<select id="lang"' not in both:
    fails.append("embed_web: the page does not build with English and Polish")
with tempfile.TemporaryDirectory() as d:
    (Path(d) / "x.js").write_text("const s = '</SCRIPT>';")
    try:
        embed_web.inline(Path(d) / "x.js", "script")
        fails.append("embed_web: a source with </script inlined")
    except ValueError:
        pass
if page.index("const I18N") > page.index("I18N.en = {") or page.index("I18N.en = {") > page.index("function viewBus"):
    fails.append("embed_web: scripts out of order")

for f in fails:
    print("FAIL", f)
assert not fails, f"{len(fails)} web checks failed"
print(f"test_web: {len(keys)} keys, {len(codes)} codes, {len(pages)} pages, {len(kinds)} kinds, {len(rxbits)} bits checked")
