// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// The control-unit tabs: the gate's status and its commands, the settings of every device on the bus (a device table,
// then the picked device's menu walked one section at a time, and a receiver's own settings), the diagnostic pages
// and the dump. Names of states, commands, registers and diagnostic fields come from the device,
// worded as the protocol specification words them or, in the language table, as a clearer name for the same meaning;
// what the unit sends itself is shown as received.

const hex2 = n => n.toString(16).toUpperCase().padStart(2, '0');
const ago = s => t('cu.age', {s});
// Names the API sends in the spec's wording, through the language table (ui.js: tn). A state it sends without a name
// (the ambiguous 83/84) stays unnamed: the code is shown, not a movement guessed from it (spec 3.4).
const stateText = (code, name) => name == null ? null : tn('state.' + code, name);
const causeText = (code, name) => tn('cause.' + code, name);
const flashText = (code, name) => tn('flash.' + code, name);
const advancedText = (code, name) => tn('advanced.' + code, name);
const cmdText = (code, name) => tn('cmd.' + hex2(code), name);
const regText = (reg, name, dev = '04') => tn('reg.' + dev + '.' + reg, name);
const typeText = (code, name) => tn('type.' + code, name);
const unitText = (d) => tn('unit.' + hex2(d.unit), d.unit_name) || hex2(d.unit);
// A list's item: the command table for a command list (spec 4.5 unit F2), else the list's own table
const listKey = (d, code) => d.unit === 0xF2 ? 'cmd.' + hex2(code) : 'list.' + hex2(d.unit) + '.' + hex2(code);
// A register's wire value as shown, and back (spec 4.5: divide or multiply by the scale)
const shown = (d, w) => d.scale > 1 ? (d.divide ? w / d.scale : d.multiply ? w * d.scale : w) : w;
const wire = (d, v) => d.scale > 1 ? Math.round(d.divide ? v * d.scale : d.multiply ? v / d.scale : v) : v;
const leaf = (i, n) => n > 1 ? t('cu.leaf', {n: i + 1}) : '';
const noUnit = () => h('p', {class: 'muted'}, t('cu.none'));
// spec 7.4's obstruction codes: fault codes 3 and 10 (spec 7.3), advanced diagnostic 12, 13, 17, 18, 23, 24, 32
const obstruction = (fault, advanced) => [3, 10].includes(fault) || [12, 13, 17, 18, 23, 24, 32].includes(advanced);

function viewStatus(root) {
  let alive = true, timer, autoRead = true, single = false, lastEv = null;
  const gate = h('section'), cmds = h('section'), gotoBox = h('section'), ident = h('section');
  const goto1 = h('input', {type: 'number', min: 0, max: 1000, step: 1, value: 500});
  const goto2 = h('input', {type: 'number', min: 0, max: 65535, step: 1, value: 1000});
  const read = async extra => { const r = await guard(() => postWhenFree('cu/read', extra)); if (r) draw(r); };

  // Ordinary commands are free; the others need service mode and the code typed again. Any of them can move the gate.
  const command = async c => {
    const name = cmdText(c.code, c.name) || hex2(c.code);
    if (!(await ask(t('cmd.ask.title', {name}), t(c.free ? 'cmd.ask.text' : 'cmd.ask.service'), name,
      c.free ? null : hex2(c.code)))) return;
    const r = await guard(() => post('cu/command', c.free ? {cmd: hex2(c.code)} : {cmd: hex2(c.code), confirm: hex2(c.code)}));
    if (r) toast(codeText(r.code));
  };
  const hold = async a => {
    if (!(await ask(t('hold.ask.title'), t('hold.ask.text'), t('hold.send'), hex2(a)))) return;
    const r = await guard(() => post('cu/hold', {action: hex2(a), confirm: hex2(a)}));
    if (r) toast(codeText(r.code));
  };
  // 04/0F (spec 5.2): a target in tenths of a percent, confirmed by typing it; the unit's GET decides whether it shows
  const goGoto = async () => {
    const target = Number(goto1.value);
    const l2 = single ? 0xFFFF : Number(goto2.value);
    // A cleared field reads as 0: refuse it rather than offer a zero target
    if (goto1.value.trim() === '' || (!single && goto2.value.trim() === '') ||
        !Number.isInteger(target) || target < 0 || target > 1000 ||
        (!single && (!Number.isInteger(l2) || l2 < 0 || l2 > 1000))) return toast(t('code.args'));
    const want = single ? String(target) : target + ',' + l2;  // the confirmation repeats every target
    if (!(await ask(t('goto.ask.title', {target: want}), t('goto.ask.text'), t('goto.send'), want))) return;
    // One POST, no retry: a busy answer is shown and the user asks again. A Stop drops it before the Stop goes out.
    const ac = new AbortController();
    state.gotoAbort = ac;
    try {
      const r = await post('cu/goto', {leaf1: target, leaf2: l2, confirm: want}, ac.signal);
      toast(r.moved ? t('goto.moved') : t('goto.not_moved'), r.moved ? 4000 : 10000);
    } catch (e) {
      if (e.name !== 'AbortError') toast(e.message, 7000);
    } finally {
      if (state.gotoAbort === ac) state.gotoAbort = null;
    }
  };
  const drawGoto = c => {
    const g = c.goto;
    gotoBox.hidden = !(g && g.supported);
    if (gotoBox.hidden) return;
    single = g.single;
    goto2.disabled = single;
    if (single) goto2.value = 65535;
    fill(gotoBox, h('h2', {}, t('goto.title')), h('p', {class: 'muted'}, t('goto.text')),
      h('p', {class: 'muted mono'}, t('goto.raw', {hex: g.raw})),
      h('p', {class: 'warn'}, t('goto.untested')),
      h('div', {class: 'row svc'},
        h('label', {class: 'row muted'}, t('goto.leaf1'), goto1),
        single ? null : h('label', {class: 'row muted'}, t('goto.leaf2'), goto2),
        h('button', {class: 'danger', onclick: goGoto}, t('goto.send'))),
      single ? h('p', {class: 'muted'}, t('goto.single')) : null);
  };
  const row = (label, value, cls) => value == null ? null : h('tr', {}, h('th', {}, label), h('td', {class: cls || ''}, value));
  const named = (code, name, text) => text ? text + ' (' + code + ')' : t('cu.code', {code});
  const yesNo = b => b ? t('diag.yes') : t('diag.no');
  // A module mask's bits by name (spec 8.1: 0 control unit, 1 motor board, 2 radio, 3 Wi-Fi, 4-7 expansion), with the
  // mask after them
  const modules = m => [[0, 1, 2, 3, 4, 5, 6, 7].filter(b => m & (1 << b)).map(b => b < 4 ? t('module.' + b) : t('module.x', {bit: b}))
    .join(', ') || t('cu.modules.none'), ' (', hex2(m), ')'].join('');

  function draw(c) {
    if (!c.found) {
      fill(gate, h('h2', {}, t('cu.title')), noUnit());
      fill(cmds);
      fill(gotoBox);
      gotoBox.hidden = true;
      fill(ident);
      return;
    }
    const s = c.status, e = c.event, m = c.movement, p = c.positions, d = c.diagnostic;
    fill(gate, h('div', {class: 'row spread'}, h('h2', {style: 'margin:0'}, t('cu.title')),
      h('button', {class: 'small', onclick: () => read()}, t('cu.read'))),
      c.busy.host ? h('p', {class: 'muted'}, t('code.cu_busy')) : null,
      !s && !e ? h('p', {class: 'muted'}, t('cu.unread')) : null,
      h('table', {},
        e ? row(t('cu.event'), [named(e.state, e.state_name, stateText(e.state, e.state_name)), ', ', t('cu.cause'), ' ',
          named(e.cause, e.cause_name, causeText(e.cause, e.cause_name)),
          e.flash ? [', ', named(e.flash, e.flash_name, flashText(e.flash, e.flash_name))] : null, ' · ', ago(e.age_s)]) : null,
        // the last event with a fault code, or a failure, error or warning state (spec 7.1, 7.3)
        d ? row(t('cu.diagnostic'), [named(d.state, d.state_name, stateText(d.state, d.state_name)), ', ', t('cu.cause'), ' ',
          named(d.cause, d.cause_name, causeText(d.cause, d.cause_name)),
          d.flash ? [', ', named(d.flash, d.flash_name, flashText(d.flash, d.flash_name))] : null, ' · ', ago(d.age_s)], 'warn') : null,
        m ? row(t('cu.movement'), [named(m.state, m.state_name, stateText(m.state, m.state_name)), ', ',
          t('cu.raw', {v: m.position}), ' · ', ago(m.age_s)]) : null,
        s ? [row(t('cu.state'), e && e.age_s < s.age_s ? [named(e.state, e.state_name, stateText(e.state, e.state_name)), ' · ', ago(e.age_s), ' ', t('cu.state.event')]
          : [named(s.state, s.state_name, stateText(s.state, s.state_name)), ' · ', ago(s.age_s)]),
          row(t('cu.last'), s.last == null ? null : named(s.last, s.last_name, flashText(s.last, s.last_name)), s.last ? 'warn' : ''),
          row(t('cu.advanced'), s.advanced == null ? null : named(s.advanced, s.advanced_name, advancedText(s.advanced, s.advanced_name)), s.advanced ? 'warn' : ''),
          // spec 7.4: the obstruction codes, with fault codes 3 and 10 (spec 7.3): a grouping of codes, so a hint, not a reading
          obstruction(s.last, s.advanced) ? row(t('cu.obstruction'), t('cu.obstruction.hint'), 'warn') : null,
          // spec 8.1: bits 1, 3 and 4 are HO7124's own; the API sends them only for that product
          s.ho7124 ? [row(t('cu.positions_valid'), yesNo(s.ho7124.positions_valid), s.ho7124.positions_valid ? '' : 'warn'),
            row(t('cu.no_search'), yesNo(s.ho7124.no_search), s.ho7124.no_search ? '' : 'warn'),
            row(t('cu.parameters_ok'), yesNo(s.ho7124.parameters_ok), s.ho7124.parameters_ok ? '' : 'warn')] : null,
          row(t('cu.flags'), s.flags == null ? null : [hex2(s.flags), ' — ',
            [s.battery ? t('cu.battery') : null, s.builtin_radio ? t('cu.radio') : null, s.modular ? t('cu.modular') : null]
              .filter(Boolean).join(', ') || t('cu.flags.none')]),
          s.modules ? row(t('cu.modules'), t('cu.modules.v', {i: modules(s.modules.installed), e: modules(s.modules.error), b: modules(s.modules.boot)}),
            s.modules.error ? 'warn' : '') : null,
          row(t('cu.raw.status'), s.raw, 'mono')] : null,
        p ? p.values.map((v, i) => row(t('cu.position') + ' ' + leaf(i, p.values.length), [v.text || codeText(v.error), ' · ', ago(p.age_s)])) : null),
      h('p', {class: 'muted'}, t('cu.flags.note')));
    // Polling must not take away what the operator is using: an open disclosure or a field being typed in stays.
    if (!typing(cmds) && !cmds.querySelector('details[open]'))
      fill(cmds, h('h2', {}, t('cmd.title')),
      !c.commands.length ? h('p', {class: 'muted'}, t('cmd.unread')) : h('div', {class: 'row'},
        // The header's Stop here too, where the other commands are: the same path (app.js), never a command of its own
        h('button', {class: 'stop', onclick: () => $('stop').click()}, t('stop.button')),
        c.commands.filter(x => x.code !== 2).map(x => h('button', {class: x.free ? '' : 'danger svc', onclick: () => command(x)},
          cmdText(x.code, x.name) || hex2(x.code)))),
      h('p', {class: 'muted'}, t('cmd.note')),
      h('details', {}, h('summary', {}, t('hold.title')),
        h('div', {style: 'padding:0 14px 14px'}, h('p', {class: 'muted'}, t('hold.text')),
          [1, 2].map(motor => h('div', {class: 'row svc', style: 'margin-top:6px'}, h('span', {}, t('hold.motor', {n: motor})),
            [[t('hold.open'), 1], [t('hold.close'), 2], [t('hold.stop'), 0]].map(([label, a]) => h('button', {class: 'small danger', onclick: () => hold((motor - 1) * 16 + a)}, label)))))));
    const i = c.identity;
    fill(ident, h('h2', {}, t('ident.title')), !i ? h('p', {class: 'muted'}, t('cu.unread')) : h('table', {},
      row(t('ident.product'), i.product), row(t('ident.product_kind'), tn('product.' + i.product_kind, i.product_label)),
      row(t('ident.maker'), i.maker), row(t('ident.hw'), i.hw), row(t('ident.fw'), i.fw),
      row(t('ident.description'), i.description), row(t('ident.code'), i.product_code || null),
      row(t('ident.type'), named(i.automation_type, i.automation_name, typeText(i.automation_type, i.automation_name)))),
      h('button', {class: 'small', onclick: () => read({identity: 1})}, t('ident.read')));
    if (!typing(gotoBox)) drawGoto(c);
  }
  const poll = async () => {
    clearTimeout(timer);
    if (!alive) return;
    try {
      const c = await get('cu');
      if (!alive) return;
      draw(c);
      // Opening the tab reads the unit once, if nothing was read yet (a read the user started by opening it)
      if (autoRead && c.found && !c.status) { autoRead = false; read(); }
      // Positions are not broadcast (spec 3.4: a state event has none), so while the tab is shown: one read
      // after each new state event, and one per poll while the newest state says the gate moves (until a read or an
      // event says it stopped). An idle gate gets no read from here.
      else if (c.found && c.status && !document.hidden) {
        const e = c.event, s = c.status;
        const fresh = !!e && lastEv !== null && e.n !== lastEv;
        const newest = e && e.age_s < s.age_s ? e : s;
        if (fresh || newest.moving) {
          const r = await post('cu/read').catch(() => null);  // one try: the next poll asks again
          if (r && alive) draw(r);
        }
      }
      if (c.event) lastEv = c.event.n;
    } catch (e) { if (e.code !== 'busy') toast(e.message, 7000); }
    timer = setTimeout(poll, 2000);
  };
  root.append(gate, cmds, gotoBox, ident);
  fill(gate, h('p', {class: 'muted'}, t('cu.loading')));
  poll();
  return () => { alive = false; clearTimeout(timer); };
}

// One register's row, built once and kept: a fetch updates its value cells and the fields the operator has not
// changed; a field changed here (dirty) is never overwritten. One write per row at a time: its Write buttons are off
// from the click until its read-back fetch settles. A sent value is the field's clean value (submitted) until read
// back; a write whose read-back failed is marked and fetched again. Nothing goes out from stale state: before every
// try the row must still be the view's row, in the form it was clicked in. ctx: the view's fetch counter (seq),
// refresh(key, gen, quiet), alive() and rows.
function paramRow(p, ctx) {
  const key = p.e + '/' + p.reg;
  const el = h('div', {class: 'param', 'data-key': key});
  const row = {el, p, gen: 0, busy: false, posting: false, setDone: 0, timer: null, pending: false, failed: false, submitted: [], fields: []};
  const d = () => row.p.desc;
  const name = () => (regText(row.p.reg, row.p.name, ctx.dev()) || t('cu.unnamed')) + ' ';
  // A list's item in this language; anything else as the unit's own formatted text
  const text = v => {
    const dd = d();
    if (!v) return '–';
    if (dd && dd.kind === 'list' && v.num != null) {
      const it = dd.items.find(x => x.v === v.num);
      if (it) return tn(listKey(dd, it.c), it.l) || hex2(it.c);
    }
    return v.text || v.hex;
  };
  // What the field shows for the last value read
  const readValue = i => {
    const v = (row.p.values || [])[i], cur = v && v.num;  // an unread register has no values
    return cur == null ? '' : String(d().kind === 'list' ? cur : shown(d(), cur));
  };
  const setField = (f, v) => { f.input.value = v; f.input.dataset.drawn = f.input.value; };
  const dirty = f => f.input && f.input.value !== f.input.dataset.drawn;
  // Cancel: back to the write still waiting for its read-back, else to the value last read
  const restore = i => { const f = row.fields[i]; if (f.input) setField(f, row.submitted[i] ?? readValue(i)); };
  const head = h('div'), status = h('div', {class: 'warn'}), mark = h('div', {class: 'warn unverified'}, t('param.unverified'));
  // The register's help, where this language has one (help.<dev>.<reg>): shown and hidden by its ? button
  const helpKey = () => 'help.' + ctx.dev() + '.' + row.p.reg;
  const helpBox = h('div', {class: 'muted', hidden: true});
  const helpBtn = () => !known(helpKey()) ? null : h('button', {class: 'small help', title: t('param.help'), 'aria-expanded': String(!helpBox.hidden),
    onclick: () => { helpBox.textContent = t(helpKey()); helpBox.hidden = !helpBox.hidden; paint(); }}, '?');
  const shape = q => JSON.stringify([q.read, q.writable, q.confirm, (q.values || []).length, q.desc]);
  // Controls built for another form of the register (rebuild deferred while the operator uses them) never write.
  // row.next: the newest answer, kept whole while a write is out (its values may predate the write)
  const latest = () => row.next || row.p;
  const reshaped = () => row.shape !== shape(latest());
  const current = form => ctx.alive() && ctx.rows.get(key) === row && row.shape === form && !reshaped();
  const notice = h('div', {class: 'warn'}, t('param.reshaped') + ' ', h('button', {class: 'small', onclick: () => { if (!row.posting) build(); }}, t('param.reshaped.show')));
  const lock = () => {
    for (const f of row.fields) if (f.btn) f.btn.disabled = row.busy || reshaped();
    notice.hidden = !reshaped();
    notice.querySelector('button').disabled = row.posting;
  };

  // sent: the field's text, word: what the operator confirms (what they entered or picked), value: the wire value
  const save = async (i, value, sent, word) => {
    word = String(word ?? '').trim() || String(value);  // ask() compares the trimmed input; an empty word would skip it
    const q = row.p, form = row.shape, args = {e: q.e, dev: ctx.dev(), reg: q.reg, value, ...ctx.at};
    if (row.busy || reshaped()) return;
    row.busy = true;
    lock();
    try {
      if (q.desc.indexes) args.index = i;
      if (q.confirm) {
        // The unit's actions that spec 9.1 lists: what they do, in the question itself
        const cu = ctx.dev() === '04';
        const warn = !cu ? '' : q.reg === '0A' ? t('param.warn.0A') + ' ' : q.reg === '0B' ? t('param.warn.0B') + ' ' : q.reg === '0C' ? t('param.warn.0C') + ' ' : '';
        row.asking = ask(t('param.confirm.title', {name: name()}), warn + t('param.confirm.text'), t('param.write'), word);
        const yes = await row.asking;
        row.asking = null;
        if (yes == null) return;  // superseded by another confirmation or the view closed: not the operator's Cancel
        // The register changed or was read again while asking: not from these controls
        if (!current(form)) return toast(t('param.not_sent'), 9000);
        if (!yes) return restore(i);  // the edit is dropped
        args.confirm = value;
      }
      // A newer save supersedes the older one's retry; a fetch begun before this write ends is not this write's read-back
      const g = ++row.gen;
      clearTimeout(row.timer);
      // The sent value is the field's clean value from here, the field itself untouched: an edit made while confirming
      // or during the write stays dirty
      const f = row.fields[i], was = f && f.input ? [row.submitted[i], f.input.dataset.drawn] : null;
      if (was && sent != null) { row.submitted[i] = sent; f.input.dataset.drawn = sent; }
      row.posting = true;
      lock();
      const gen = viewGen;
      let stale = false;
      const r = await guard(() => postWhenFree('cu/param', args, () => current(form) || (stale = true, false)));
      row.posting = false;
      lock();
      row.setDone = ++ctx.seq;
      if (gen !== viewGen || !ctx.alive()) return;  // another tab is shown: do not read this one's register into it
      if (stale) {  // refused busy, then the form changed: nothing was written; the draft stays, the new form is fetched
        if (was) [row.submitted[i], f.input.dataset.drawn] = was;
        toast(t('param.not_sent'), 9000);
        return ctx.refresh(key);
      }
      if (r) toast(codeText(r.code) + (r.value && r.value[0] ? ': ' + text(r.value[0]) : ''), r.code === 'set' ? 4000 : 9000);
      row.pending = true;
      await ctx.refresh(key, g, false);
    } finally { row.busy = false; lock(); }
  };
  const editor = i => {
    const dd = d();
    if (dd.kind === 'trigger') {
      const btn = h('button', {class: 'small danger', onclick: () => save(i, 1, null)}, t('param.run'));
      return {btn, nodes: btn};
    }
    let input;
    if (dd.kind === 'list') {
      input = h('select', {}, dd.items.map(it => h('option', {value: it.v}, tn(listKey(dd, it.c), it.l) || hex2(it.c))));
    } else {
      input = h('input', {type: 'number', min: shown(dd, dd.min), max: shown(dd, dd.max), step: shown(dd, dd.step)});
    }
    // The value from the descriptor these controls were built for; save() refuses them once the form changed
    const btn = h('button', {class: 'small' + (row.p.confirm ? ' danger' : ''), onclick: () => {
      if (input.value === '') return toast(t('param.empty'));
      if (dd.kind === 'list') return save(i, Number(input.value), input.value, input.selectedOptions[0].textContent);
      const w = wire(dd, Number(input.value));
      // A value the scale cannot represent (1.25 on a tenths register) would become another setting: refuse it
      if (shown(dd, w) !== Number(input.value)) return toast(t('param.step'));
      save(i, w, input.value, input.value);
    }}, t('param.write'));
    return {input, btn, nodes: [input, btn]};
  };
  // Head, status and value cells: text only, nothing the operator can focus
  const paint = () => {
    const q = row.p, dd = q.desc;
    fill(head, h('strong', {}, name()), h('span', {class: 'muted mono'}, ctx.dev() + '/' + q.reg), helpBtn(),
      dd && dd.kind === 'range' ? h('span', {class: 'muted'}, ' ' + t('param.range', {min: shown(dd, dd.min), max: shown(dd, dd.max), unit: dd.unit_name ? unitText(dd) : ''})) : null,
      perms(q.flags) ? h('div', {class: 'muted', title: t('param.perm.note')}, perms(q.flags)) : null);
    const s = q.error ? codeText(q.error) : q.no_read ? t('param.no_read') : q.status ? t('param.status', {s: hex2(q.status)}) : null;
    status.textContent = s || '';
    status.hidden = !s;
    mark.hidden = !(row.pending && row.failed);
    row.fields.forEach((f, i) => { f.span.textContent = text((q.values || [])[i]); });
    lock();
  };
  // Who may read and set the entry, as the menu 00/10's flag bits say (spec 4.6); an information menu's are not decoded
  const perms = f => f == null || ctx.dev() === '00' ? '' : [[0x10, 'param.perm.ir'], [0x20, 'param.perm.is'], [0x40, 'param.perm.ur'], [0x80, 'param.perm.us']]
    .filter(([b]) => f & b).map(([, k]) => t(k)).join(', ');
  // Always from the newest answer; never while a write is out (the notice's button is off then)
  const build = () => {
    if (row.next) { row.p = row.next; row.next = null; }
    const q = row.p, dd = q.desc;
    // Text typed for another form means another value in this one (a new scale): it does not carry over
    if (row.shape !== undefined && row.shape !== shape(q)) row.submitted = [];
    row.shape = shape(q);
    if (!q.read) { row.fields = []; paint(); return fill(el, head, helpBox, h('div', {class: 'muted'}, t('param.unread'))); }
    // Nothing to show for an entry never read that cannot be written either: only its name and why
    const n = q.no_read && !q.writable ? 0 : Math.max(q.values.length, dd && dd.indexes ? dd.indexes : 1);
    row.fields = Array.from({length: n}, (_, i) => ({span: h('span', {class: 'mono'}), ...(q.writable ? editor(i) : {})}));
    for (const [i, f] of row.fields.entries()) if (f.input) setField(f, row.submitted[i] ?? readValue(i));
    paint();
    fill(el, head, helpBox, status, notice, row.fields.map((f, i) => h('div', {class: 'row' + (q.writable ? ' svc' : '')},
      leaf(i, n) ? h('span', {class: 'muted'}, leaf(i, n)) : null, f.span, f.nodes)),
      q.confirm && q.writable ? h('div', {class: 'muted'}, t('param.danger')) : null, mark);
  };
  // A fetched value. A fetch that began before this row's last write ended may predate it: it changes nothing here.
  row.update = (q, s) => {
    if (s < row.setDone) return;
    if (row.posting) { row.next = q; return lock(); }  // a write still out checks its form before every try
    row.p = q;
    row.next = null;
    row.pending = row.failed = false;
    row.submitted = [];
    clearTimeout(row.timer);
    // Another shape (menu re-read, new descriptor) rebuilds the row, unless the operator is using it: then Write is off
    if (reshaped() && !row.fields.some(dirty) && !el.contains(document.activeElement)) return build();
    if (!reshaped()) for (const [i, f] of row.fields.entries()) if (f.input && !dirty(f)) setField(f, readValue(i));
    paint();
  };
  // The read-back of write g failed: marked, and fetched again until a fetch succeeds or a newer write supersedes it
  row.fail = g => {
    if (g !== row.gen || !row.pending) return;
    row.failed = true;
    paint();
    clearTimeout(row.timer);
    row.timer = setTimeout(() => { if (ctx.alive() && g === row.gen) ctx.refresh(key, g, true); }, 3000);
  };
  build();
  return row;
}

// The Settings tab: the devices on the bus, the picked one's settings below. The control unit is picked first; the pick
// is remembered in this browser only. A receiver shows its own settings (configuration bits, PIN) above its menu.
function viewParameters(root) {
  let alive = true, cleanup = null;
  const table = h('div'), panel = h('div');
  const pick = (nodes, addr) => {
    if (cleanup) cleanup(true);
    cleanup = null;
    try { localStorage.setItem('device', addr); } catch (e) { /* the pick lasts this visit */ }
    for (const tr of table.querySelectorAll('tr[data-addr]')) tr.classList.toggle('picked', tr.dataset.addr === addr);
    const n = nodes.find(x => x.addr === addr), cu = state.info && state.info.control_unit;
    fill(panel);
    if (!n) return;
    // The control unit the Stop and the commands go to keeps the default: no addr
    const own = cu && cu.found && cu.addr === addr;
    const parts = [];
    if (n.kind === 'receiver') parts.push(receiverPanel(panel, addr));
    else if (n.kind === 'control_unit' && !own) panel.append(h('p', {class: 'muted'}, t('dev.other_cu', {addr: (state.info && state.info.stop_to) || (cu && cu.addr) || '–'})));
    // A control unit and a power supply have a menu 00/10, a receiver its information menu 00/0F (spec 4.6, 6.1)
    parts.push(menuPanel(panel, own ? null : addr, n.kind !== 'device' || n.type === 0x11));
    cleanup = leave => parts.forEach(f => f && f(leave));
  };
  const load = async () => {
    await pollInfo();  // the host's control unit may have been found since the shell loaded
    await state.scan;  // the console's first scan reads each node's product
    const r = await guard(() => get('nodes'));
    if (!r || !alive) return;
    const nodes = r.nodes.filter(n => n.kind !== 'unknown'), cu = state.info && state.info.control_unit;
    // The control unit the host knows, also before anything of it was heard
    if (cu && cu.found && !nodes.some(n => n.addr === cu.addr)) nodes.unshift({addr: cu.addr, kind: 'control_unit', product: '', hw: '', fw: ''});
    // Where the bus speaks as the control unit, the receiver it serves, also before it was heard
    const rx = state.info && state.info.role === 'control_unit' && state.info.receiver;
    if (rx && !nodes.some(n => n.addr === rx)) nodes.unshift({addr: rx, kind: 'receiver', product: '', hw: '', fw: ''});
    if (!nodes.length) return fill(table, h('section', {}, h('h2', {}, t('dev.title')), h('p', {class: 'muted'}, t('dev.none'))));
    fill(table, h('section', {}, h('h2', {}, t('dev.title')), h('div', {class: 'scroll'}, h('table', {class: 'pick'},
      h('tr', {}, [t('nodes.addr'), t('nodes.kind'), t('nodes.product'), t('nodes.hw'), t('nodes.fw')].map(x => h('th', {}, x))),
      nodes.map(n => {
        const tr = h('tr', {onclick: () => pick(nodes, n.addr)}, h('td', {class: 'mono'}, n.addr), h('td', {}, t('kind.' + n.kind)),
          [n.product, n.hw, n.fw].map(v => h('td', {class: 'mono'}, v || '–')));
        tr.dataset.addr = n.addr;
        return tr;
      })))));
    let saved = null;
    try { saved = localStorage.getItem('device'); } catch (e) { /* none remembered */ }
    const first = nodes.find(n => n.addr === saved) || nodes.find(n => cu && n.addr === cu.addr) || nodes[0];
    pick(nodes, first.addr);
  };
  root.append(table, panel);
  load();
  return () => { alive = false; if (cleanup) cleanup(); };
}

// A device's menu (spec 4.6): its sections read one at a time, every register's descriptor and value, the editor, Read
// everything and its Download. addr null: the control unit's (the API's default). Opening it reads the menu once, and a
// short one's values with it (auto: the device decides what is short).
function menuPanel(root, addr, hasMenu = true) {
  let alive = true, timer, menu = null, wasRunning = false, autoMenu = hasMenu;
  const at = addr ? {addr} : {};
  const params = {};  // section -> its registers as last fetched
  const rows = new Map();  // e/reg -> its row, kept across redraws
  const boxes = new Map();  // section -> its disclosure, kept across redraws
  const open = new Set();
  const dev = () => (menu && menu.menu && menu.menu.dev) || '04';
  const ctx = {seq: 0, alive: () => alive, rows, at, dev};
  const applied = {};  // section -> the number of its fetch last applied
  const fetchSection = async n => {
    const out = [];
    for (let from = null; ;) {
      const r = await get('cu/params', from == null ? {section: n, ...at} : {section: n, from, ...at});
      out.push(...r.params);
      if (r.next == null) return out;
      from = r.next;
    }
  };
  // A fetch updates the rows it holds. One that fails after a write (key, its generation g) marks that row and retries
  // quietly, so the row never shows the value from before the write as current.
  const refresh = async (n, key, g, quiet) => {
    const s = ++ctx.seq;
    const got = quiet ? await fetchSection(n).catch(() => null) : await guard(() => fetchSection(n));
    if (!alive) return;
    if (got) {
      if (s < (applied[n] || 0)) return;  // a newer fetch of this section answered first: this one is out of date
      applied[n] = s;
      params[n] = got;
      for (const p of got) { const r = rows.get(p.e + '/' + p.reg); if (r) r.update(p, s); }
    } else if (key && rows.get(key)) rows.get(key).fail(g);
    draw();
  };
  ctx.refresh = (key, g, quiet) => { for (const [n, ps] of Object.entries(params)) if (ps.some(p => p.e + '/' + p.reg === key)) return refresh(n, key, g, quiet); };
  const start = async (path, args) => { if (await guard(() => postWhenFree(path, {...args, ...at}, () => alive))) { wasRunning = true; poll(); } };
  // The menu's group headings, each through the register names in this language (spec 4.6)
  const sectionTitle = s => s.parts && s.parts.length
    ? s.parts.map(x => regText(x.reg, x.name, dev())).join(' / ')
    : s.title || t('param.general');
  const running = () => !!(menu && menu.job && menu.job.running);

  const readMenu = async (auto = false) => {
    const r = await guard(() => postWhenFree('cu/menu', {...at, ...(auto ? {auto: 1} : {})}, () => alive));
    if (r) { menu = r; for (const k in params) delete params[k]; draw(); }
    if (r && r.job && r.job.running) { wasRunning = true; poll(); }
  };
  // The header is built once: its buttons keep their nodes (and the focus) and change only labels and state.
  // Read everything = the dump (identity, menu, every register, diagnostics): it fills every section here too.
  const topBtn = h('button', {class: 'small', onclick: () => running() ? start('cu/cancel') : readMenu()});
  const allBtn = h('button', {class: 'small', title: t('dump.text'), onclick: () => start('cu/dump')}, t('dump.read'));
  const dlBtn = h('button', {class: 'small', onclick: async () => {
    const r = await fetch('api/cu/dump' + (addr ? '?addr=' + addr : ''));
    if (!r.ok) return toast(codeText((await r.json().catch(() => ({}))).code) || t('error.http', {status: r.status}));
    download(addr ? 'gate-dump-' + addr + '.txt' : 'gate-dump.txt', await r.text());
  }}, t('dump.download'));
  const topInfo = h('div');
  // Find a setting: a filter over what was read (name, register, value shown), here in the page; nothing is read for it
  const search = h('input', {type: 'search', placeholder: t('param.search'), style: 'flex:1;min-width:140px', oninput: () => filter()});
  const top = h('section', {}, h('div', {class: 'row spread'}, h('h2', {style: 'margin:0'}, t('param.title')),
    h('div', {class: 'row'}, topBtn, allBtn, dlBtn)), h('div', {class: 'row', style: 'margin-top:8px'}, search), topInfo);
  const filter = () => {
    const q = search.value.trim().toLowerCase();
    for (const b of boxes.values()) {
      let any = false;
      for (const el of b.body.querySelectorAll('.param')) {
        const shown = [el.firstElementChild, ...el.querySelectorAll('span.mono')].map(x => x ? x.textContent : '').join(' ');
        const hit = !q || shown.toLowerCase().includes(q);
        el.hidden = !hit;
        any = any || hit;
      }
      b.box.hidden = !!q && !any;
      if (q && any) b.box.open = true;
    }
  };
  const list = h('div');
  // Sets el's children to kids, unless they already are: moving a node would take the focus from it
  const place = (el, kids) => { if (kids.length !== el.children.length || kids.some((k, i) => el.children[i] !== k)) el.replaceChildren(...kids); };
  const section = s => {
    let b = boxes.get(s.n);
    if (!b) {
      b = {count: h('span', {class: 'muted'}), title: document.createTextNode(''), body: h('div', {style: 'padding:0 14px 14px'})};
      b.btn = h('button', {class: 'small', onclick: () => start('cu/section', {n: b.s.n})});
      b.box = h('details', {open: open.has(s.n)}, h('summary', {}, b.title, b.count), b.body);
      b.box.addEventListener('toggle', () => {
        if (b.box.open) { open.add(b.s.n); if (!params[b.s.n] && b.s.read) refresh(b.s.n); } else open.delete(b.s.n);
      });
      boxes.set(s.n, b);
    }
    b.s = s;
    b.title.textContent = sectionTitle(s) + ' ';
    b.count.textContent = s.skip ? t('param.count.skip', {read: s.read - s.skip, n: s.count - s.skip, skip: s.skip})
      : t('param.count', {read: s.read, n: s.count});
    b.btn.disabled = running();
    b.btn.textContent = s.read ? t('param.section.reread') : t('param.section.read');
    place(b.body, [b.btn, ...(params[s.n] || []).map(p => {
      const key = p.e + '/' + p.reg;
      if (!rows.has(key)) rows.set(key, paramRow(p, ctx));
      return rows.get(key).el;
    })]);
    return b.box;
  };

  function draw() {
    const m = menu && menu.menu, job = menu && menu.job;
    topBtn.textContent = running() ? t('job.cancel') : m && m.read ? t('param.menu.reread') : t('param.menu.read');
    topBtn.hidden = !hasMenu && !running();
    allBtn.hidden = dlBtn.hidden = running();
    fill(topInfo, running() ? h('p', {class: 'muted'}, t('param.reading', {done: job.done, total: job.total}), bar(job.done, job.total)) : null,
      !hasMenu ? h('p', {class: 'muted'}, t('param.menu.none')) : !m || !m.read ? h('p', {class: 'muted'}, t('param.menu.unread')) : null,
      m && m.stale ? h('p', {class: 'warn'}, t('code.stale')) : null,
      h('p', {class: 'muted'}, t('param.note')));
    const sections = m && m.read ? m.sections : [];
    place(list, sections.map(section));
    const live = new Set(sections.flatMap(s => (params[s.n] || []).map(p => p.e + '/' + p.reg)));
    // Rows and sections the menu no longer holds go, with their retries and open confirmations
    for (const [k, r] of rows) if (!live.has(k)) { clearTimeout(r.timer); rows.delete(k); if (r.asking) r.asking.cancel(); }
    for (const n of boxes.keys()) if (!sections.some(s => s.n === n)) boxes.delete(n);
    filter();
  }
  const poll = async () => {
    clearTimeout(timer);
    if (!alive) return;
    try { menu = await get('cu/menu', at); } catch (e) { if (e.code !== 'busy') toast(e.message, 7000); }
    if (!alive) return;
    const job = menu && menu.job;
    // Opening the device reads its menu once, if it was never read (a read the user started by opening it)
    if (autoMenu && menu && menu.menu && !menu.menu.read && !running()) { autoMenu = false; draw(); return readMenu(true); }
    // A menu of one section (a small device's) opens with its registers shown
    if (autoMenu && menu && menu.menu && menu.menu.sections.length === 1) open.add(menu.menu.sections[0].n);
    if (menu) autoMenu = false;
    if (job && job.running) {
      wasRunning = true;
      timer = setTimeout(poll, 1000);
    } else if (wasRunning) {
      wasRunning = false;
      if (job) toast(job.kind !== 'dump' && job.code === 'complete' ? t('param.section.done') : codeText(job.code, job.error), job.code === 'complete' ? 4000 : 9000);
      // every entry read at once: the sections show their registers
      if (job && job.kind === 'values') for (const s of (menu.menu.sections || [])) { open.add(s.n); const b = boxes.get(s.n); if (b) b.box.open = true; }
      for (const n of open) await refresh(n);
    }
    draw();
  };
  root.append(top, list);
  poll();
  return leave => {
    // Another device picked: this one's job ends, so the next one's reads are not kept waiting behind it
    if (leave && alive && running()) post('cu/cancel', at).catch(() => {});
    alive = false; clearTimeout(timer); for (const r of rows.values()) { clearTimeout(r.timer); if (r.asking) r.asking.cancel(); }
  };
}

function viewDiagnostics(root) {
  let alive = true;
  const pagesBox = h('div');
  const yes = b => b ? t('diag.yes') : t('diag.no');
  // The bits of an undecoded byte that are set, by number (b0 the lowest)
  const bitsOn = u => {
    const v = parseInt(u.hex, 16) & parseInt(u.bits, 16), on = [];
    for (let b = 0; b < 8; b++) if (v & (1 << b)) on.push('b' + b);
    return on.join(' ') || t('diag.none_set');
  };
  const body = p => {
    if (!p.read) return h('p', {class: 'muted'}, t('diag.unread'));
    if (p.error || p.status) return h('p', {class: 'warn'}, p.error ? codeText(p.error) : t('param.status', {s: hex2(p.status)}));
    const raw = h('p', {class: 'muted mono'}, t('diag.raw', {hex: p.hex}), p.desc_hex ? ' · ' + t('diag.desc', {hex: p.desc_hex}) : '');
    if (p.short) return [h('p', {class: 'warn'}, t('diag.short')), raw];
    const table = (heads, rows) => h('div', {class: 'scroll'}, h('table', {}, h('tr', {}, heads.map(x => h('th', {}, x))), rows));
    let out;
    if (p.page === 'log')
      out = table([t('diag.entry'), t('diag.fault')], (p.entries || []).map(e => h('tr', {}, h('td', {}, e.i === 0 ? t('diag.latest') : '−' + e.i),
        h('td', {class: e.v ? 'warn' : ''}, (tn('flash.' + e.v, e.name) || t('cu.code', {code: e.v})) + (e.v ? ' (' + e.v + ')' : ''),
          obstruction(e.v) ? h('div', {class: 'muted'}, t('cu.obstruction') + ': ' + t('diag.obstruction.hint')) : null))));
    else if (p.page === 'io')
      out = [table([t('diag.field'), t('diag.value')], [(p.fields || []).map(f => h('tr', {}, h('td', {}, tn(f.key, f.name)),
        h('td', {}, f.on !== undefined ? (f.on ? t('diag.set') : t('diag.clear')) : f.text ? f.text + ' (' + f.v + ')' : hex2(f.v)))),
        (p.undecoded || []).map(u => h('tr', {}, h('td', {}, t('diag.byte', {n: u.byte}) + (u.spec ? ': ' + u.spec : '')),
          h('td', {class: 'mono'}, u.hex + ' · ' + bitsOn(u))))]),
        h('p', {class: 'muted'}, t('diag.io.note'))];
    else if (p.page === 'hw')
      out = [table([t('diag.field'), t('diag.value')], (p.fields || []).map(f => h('tr', {}, h('td', {}, tn(f.key, f.name)),
        h('td', {}, f.converter ? t('diag.converter', {pct: f.pct, v: f.v}) : f.scaled ? t('diag.scaled', {v: f.v}) : String(f.v))))),
        h('p', {class: 'muted'}, t('diag.hw.note'))];
    else if (p.bus)
      out = [h('p', {}, [t('diag.bb.phototest'), ': ', yes(p.bus.phototest_failed), ' · ', t('diag.bb.standby'), ': ', yes(p.bus.standby_all),
        ' · ', t('diag.bb.service'), ': ', yes(p.bus.service_test_failed), ' · ', t('diag.bb.photos_standby'), ': ', yes(p.bus.photos_standby)]),
        table([t('diag.device'), t('diag.status'), t('diag.installed'), t('diag.not_working'), t('diag.state')], p.devices.map(d => h('tr', {class: d.installed ? '' : 'muted'},
          h('td', {}, tn(d.key, d.name)),
          h('td', {class: ['not_working', 'error'].includes(d.status) ? 'warn' : ''}, d.status === 'state' ? tn(d.state_key, d.state_name) : devStatus[d.status] || d.status || ''),
          h('td', {}, yes(d.installed)), h('td', {class: d.not_working ? 'warn' : ''}, yes(d.not_working)),
          h('td', {}, d.clear !== undefined ? (d.group === 'edge' ? (d.clear ? t('diag.edge.free') : t('diag.edge.active')) : d.clear ? t('diag.clear.beam') : t('diag.interrupted')) + (d.assumed ? ' ' + t('diag.assumed') : '') : d.count !== undefined ? t('diag.count', {v: d.count}) : d.state !== undefined ? tn(d.state_key, d.state_name) : ''))))];
    else if (p.page === 'selftest' && p.stages)  // spec 5.2: MC800, one byte per stage, not decoded
      out = h('p', {}, t('selftest.stages', {v: p.stages.join(' · ')}));
    else if (p.page === 'selftest')
      out = h('p', {class: p.result === 3 ? 'warn' : p.result === 2 ? 'good' : ''}, selftest[p.result] || p.name);
    return [out, p.page === 'hw' && p.undecoded && p.undecoded.length ? h('p', {class: 'muted mono'}, t('diag.undecoded'), ' ',
        p.undecoded.map(u => `w${u.word}: ${u.v}`).join(', ')) : null, raw];
  };
  // spec 8.3: one status per device
  const devStatus = {absent: t('diag.st.absent'), standby: t('diag.st.standby'), not_working: t('diag.st.not_working'),
    error: t('diag.st.error'), on: t('diag.st.on'), off: t('diag.st.off'), unreported: t('diag.st.unreported')};
  // spec 5.2: the self-test's states
  const selftest =[t('selftest.0'), t('selftest.1'), t('selftest.2'), t('selftest.3')];
  // A SET of 04/DE, then its result read until it is in (the unit holds the test back while a manoeuvre runs)
  const startTest = async () => {
    if (!(await ask(t('selftest.ask.title'), t('selftest.ask.text'), t('selftest.start'), t('selftest.word')))) return;
    if (!(await guard(() => post('cu/selftest', {confirm: 'DE'})))) return;
    toast(t('selftest.started'));
    for (let i = 0; i < 12 && alive; i++) {
      await pause(1500);
      const r = await postWhenFree('cu/diag', {page: 'selftest'}, () => alive).catch(() => null);
      if (r && alive) load();
      if (r && r.page && (r.page.result === 2 || r.page.result === 3)) return;
    }
  };
  // The API marks every page stale after a disconnect or a replaced unit: cached values must say so
  const titles = {log: t('diag.log'), io: t('diag.io'), hw: t('diag.hw'), bluebus: t('diag.bluebus'), selftest: t('diag.selftest')};
  const draw = r => fill(pagesBox, r.stale ? h('p', {class: 'warn'}, t('code.stale')) : null, r.pages.map(p => h('section', {},
    h('div', {class: 'row spread'}, h('h2', {style: 'margin:0'}, titles[p.page]),
      h('div', {class: 'row svc'},
        p.page === 'selftest' ? h('button', {class: 'small danger', onclick: startTest}, t('selftest.start')) : null,
        h('button', {class: 'small', onclick: async () => { if (await guard(() => postWhenFree('cu/diag', {page: p.page}))) load(); }}, p.read ? t('diag.reread') : t('diag.read')))),
    p.page === 'selftest' ? h('p', {class: 'muted'}, t('selftest.note')) : null,
    p.read ? h('p', {class: 'muted'}, ago(p.age_s)) : null, body(p))));
  const load = async () => { const r = await guard(() => get('cu/diag')); if (r && alive) draw(r); };

  root.append(h('section', {}, h('p', {class: 'muted'}, t('diag.note'))), pagesBox, psuPanel(() => alive));
  load();
  return () => { alive = false; };
}

// The power supplies heard on the bus (WHO 11): their registers read on request (spec 5.3).
function psuPanel(alive) {
  const box = h('div');
  const status = [t('psu.status.0'), t('psu.status.1'), t('psu.status.2'), t('psu.status.3')];
  const value = x => {
    if (!x.read) return h('span', {class: 'muted'}, '–');
    if (x.error || x.status) return h('span', {class: 'warn'}, x.error ? codeText(x.error) : t('param.status', {s: hex2(x.status)}));
    const named = x.list == null ? x.text : x.reg === '02' ? status[x.list] : x.reg === '15' && x.list === 0 ? t('psu.type.0') : x.text;
    return [named != null ? named + ' ' : '', h('span', {class: 'muted mono'}, x.hex ? '(' + x.hex + ')' : '')];
  };
  const one = (addr, r) => h('section', {},
    h('div', {class: 'row spread'}, h('h2', {style: 'margin:0'}, t('psu.title', {addr})),
      h('button', {class: 'small', onclick: async () => {
        const got = await guard(() => postWhenFree('cu/psu', {addr}, alive));
        if (got && alive()) fill(box.querySelector(`[data-psu="${addr}"]`) || box, one(addr, got));
      }}, r && r.regs.some(x => x.read) ? t('diag.reread') : t('diag.read'))),
    h('p', {class: 'muted'}, t('psu.note')),
    r ? h('div', {class: 'scroll'}, h('table', {}, h('tr', {}, h('th', {}, t('diag.field')), h('th', {}, t('diag.value'))),
      r.regs.map(x => h('tr', {}, h('td', {}, regText(x.reg, x.name, '11')), h('td', {}, value(x)))))) : null);
  (async () => {
    const n = await get('nodes').catch(() => null);
    if (!alive()) return;
    const psus = n ? n.nodes.filter(x => x.type === 0x11) : [];
    if (!psus.length) return fill(box, h('section', {}, h('h2', {}, t('psu.title', {addr: ''})), h('p', {class: 'muted'}, t('psu.none'))));
    const parts = [];
    for (const p of psus) {
      const r = await get('cu/psu', {addr: p.addr}).catch(() => null);
      const slot = h('div');
      slot.dataset.psu = p.addr;
      fill(slot, one(p.addr, r));
      parts.push(slot);
    }
    if (alive()) fill(box, parts);
  })();
  return box;
}
