// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// The receiver: its remote list (read, add by learning or by serial, edit, enable/disable, remove), on its own tab with a receiver picker
// where more than one is known, and its own settings (configuration bits, PIN) in the Settings tab's receiver panel.
// Long operations run on the device as one job at a time, which this page polls.

// A record's key nibble (spec 6.3): 0 the whole remote (Mode I), 1, 2, 4 channel 1, 2, 3 in Mode II
const KEY_CHANNEL = {1: 1, 2: 2, 4: 3};
const remoteFunction = r => r.function || (r.key === 0 && r.cmd === 0 ? t('remote.mode1') : t('remote.cmd', {n: r.cmd}));
const keyText = k => k === 0 ? t('remote.whole') : KEY_CHANNEL[k] ? t('remote.channel', {n: KEY_CHANNEL[k]}) : String(k);
// A code's text, and the device's own text after it where it says more
const codeText = (c, e) => {
  const text = c && known('code.' + c) ? t('code.' + c) : '';
  return text && e ? text + ' (' + e + ')' : text || e || c || '';
};
const pause = ms => new Promise(res => setTimeout(res, ms));

// A POST that waits while the device's own receiver or control-unit operation runs (it reads its list again after a
// change here), or one of this console's: these refusals come before anything is sent, so asking again repeats nothing.
// The loop belongs to the tab that started it: showing another tab ends it, so nothing starts after the operator left.
// ok: checked before every try; false sends nothing more (the caller's state the request was made from is gone).
const RETRY = ['receiver_busy', 'cu_busy', 'in_progress'];
async function postWhenFree(path, args, ok = null, tries = 10) {
  const gen = viewGen;
  for (let i = 0; ; i++) {
    if (gen !== viewGen || (ok && !ok())) return undefined;
    try { return await post(path, args); } catch (e) {
      if (!RETRY.includes(e.code) || i + 1 >= tries) throw e;
      await pause(1500);
    }
  }
}

// More than one receiver known: a picker, the pick remembered in this browser only; one: the device's own, as before.
async function receiverPick() {
  const r = await get('nodes').catch(() => null);
  const list = r ? r.nodes.filter(n => n.kind === 'receiver') : [];
  if (list.length < 2) return {at: {}, picker: null};
  let saved = null;
  try { saved = localStorage.getItem('receiver'); } catch (e) { /* none remembered */ }
  const own = state.info && state.info.receiver;  // the device's own receiver first, as with one
  const addr = (list.find(n => n.addr === saved) || list.find(n => n.addr === own) || list[0]).addr;
  const sel = h('select', {onchange: () => { try { localStorage.setItem('receiver', sel.value); } catch (e) { /* this visit */ } show(state.tab); }},
    list.map(n => h('option', {value: n.addr, selected: n.addr === addr}, n.addr + (n.product ? ' ' + n.product : ''))));
  return {at: {addr}, picker: h('section', {}, h('label', {class: 'row'}, t('remotes.receiver'), sel))};
}

// A record's fields as a form (spec 6.3, 6.7): the key (the whole remote in Mode I, or channel 1-3 in Mode II), the Mode
// II command, by the device's names where it has them, and the rolling counter. v: the starting values. read() gives
// the API's arguments, or null (with a toast) when a field is not valid; the device checks them again.
function recordForm(v, commands) {
  const key = h('select', {}, [0, 1, 2, 4].map(k => h('option', {value: k, selected: k === (v.key || 0)},
    k ? t('remote.mode2', {n: KEY_CHANNEL[k]}) : t('learn.mode1'))));
  const name = c => (commands.find(x => x.cmd === c) || {}).name;
  const cmd = h('select', {}, Array.from({length: 15}, (_, i) => i + 1).map(c => h('option', {value: c, selected: c === (v.cmd || 1)},
    name(c) && name(c) !== 'cmd ' + c ? c + ' · ' + name(c) : String(c))));
  const cmdLabel = h('label', {class: 'row muted', hidden: !v.key}, t('learn.cmd'), cmd);
  key.addEventListener('change', () => { cmdLabel.hidden = key.value === '0'; });
  const counter = h('input', {type: 'number', min: 0, max: 65535, value: v.counter ?? 0, title: t('remote.counter.warn')});
  return {
    nodes: [key, cmdLabel, h('label', {class: 'row muted'}, t('remote.counter'), counter)],
    read: () => {
      const c = counter.value.trim();
      if (!/^\d+$/.test(c) || Number(c) > 65535) { toast(t('remote.counter.bad')); return null; }
      const k = Number(key.value);
      return {key: k, cmd: k ? Number(cmd.value) : 0, counter: Number(c)};
    },
  };
}

function viewRemotes(root) {
  let alive = true, timer, wasLearn = false, wasRunning = false, autoList = true, at = {};
  let last = null, editing = null, heard = [], commands = null, storedNow = [];  // the last answer, the row being edited, remotes heard
  const listBox = h('section');
  const learnBox = h('section');
  const heardBox = h('section', {hidden: true});
  const addBox = h('section');
  const eraseBox = h('section');
  const status = h('p', {class: 'muted'});

  // every page of rows, 32 per response, by slot
  const fetchAll = async () => {
    const first = await get('remotes', at);
    for (let next = first.next_slot; next != null;) {
      const more = await get('remotes', {from_slot: next, ...at});
      first.rows.push(...more.rows);
      next = more.rows.length ? more.next_slot : null;
    }
    return first;
  };
  const poll = async () => {
    clearTimeout(timer);
    if (!alive) return;
    let r;
    try { r = await fetchAll(); } catch (e) {
      // a busy device or a lost answer: try again while a job may still run
      if (e.code !== 'busy') toast(e.message, 7000);
      if (alive && wasRunning) timer = setTimeout(poll, 2000);
      return;
    }
    if (!alive) return;
    last = r;
    draw(r);
    const job = r.job;
    // Opening the tab reads the list once, if it was never read (a read the user started by opening it)
    if (autoList && !r.listed && !r.busy && !(job && job.running)) { autoList = false; return start('remotes/read'); }
    autoList = false;
    if (job && job.running) {
      wasRunning = true;
      wasLearn = job.kind === 'learn';
      timer = setTimeout(poll, 1000);
    } else if (wasRunning) {
      wasRunning = false;
      if (job) toast(codeText(job.code, job.error), ['done', 'stored', 'heard', 'erased'].includes(job.code) ? 4000 : 9000);
      // the remotes a listening session heard stay here to be stored one by one, until another session
      if (wasLearn && job && job.listen) { heard = job.reports.map(x => ({...x})); drawHeard(); }
      // a stored remote: read the list again so it shows; an erase: so the list shows what is left
      if ((wasLearn && job && job.code === 'stored') || (job && job.kind === 'erase')) start('remotes/read');
    }
    // the device's own receiver work (its list re-read after a write) ends without a console job: ask until it does
    if (r.busy && !(job && job.running)) timer = setTimeout(poll, 1000);
  };
  const start = async (path, args) => { if (await guard(() => postWhenFree(path, {...args, ...at}))) { wasRunning = true; poll(); } };

  const act = async (path, args) => {
    const r = await guard(() => post(path, {...args, ...at}));
    if (r) toast(codeText(r.code));
    poll();
    return r;
  };
  // After a store at the first free slot the list lacks it: read it again, unless remotes heard still wait to be stored
  const stored = r => {
    toast(r.slot == null ? t('code.stored') : t('remote.stored.at', {slot: r.slot}));
    if (r.slot == null && !heard.some(x => !x.stored)) start('remotes/read');
    else poll();
  };
  // A remote already stored (in the last list, or stored here since, which that list may lack) is said before it is
  // sent: at the first free slot Mode I replaces its other slots and Mode II its Mode I record (spec 9.5); at a chosen
  // slot it is stored twice. done: what the caller marks before the list is read again
  const add = async (serial, f, slot, done = () => {}) => {
    const same = x => x.serial.toUpperCase() === serial.toUpperCase();
    const rows = (last ? last.rows : []).filter(same).concat(storedNow.filter(same));
    const why = !rows.length ? null : slot !== '' ? 'remote.add.dup' : f.key === 0 ? 'remote.add.replace'
      : rows.some(x => x.key === 0) ? 'remote.add.replace2' : null;
    if (why && !(await ask(t('remote.add.title'), t(why, {serial, slots: rows.map(x => x.slot ?? t('remote.slot.first')).join(', ')}), t('remote.add')))) return null;
    const r = await guard(() => post('remotes/add', {serial, ...f, ...(slot === '' ? {} : {slot}), ...at}));
    if (r) { storedNow.push({serial, key: f.key, slot: r.slot}); done(); stored(r); }
    return r;
  };

  function listStatus(r) {
    const job = r.job, list = job && job.kind === 'list';
    if (list && job.running) return [t('remotes.reading', {slot: job.at, read: job.read}), job.all ? bar(job.read, r.slots) : bar()];
    if (list && job.code === 'partial') return t('remotes.lost', {n: job.lost, slot: job.at});
    if (!r.listed) return r.rows.length ? t('remotes.partial') : t('remotes.unread');
    // a standard read that stopped on the empty run before the last slot
    if (list && !job.all && job.at < r.slots - 1) return t('remotes.count', {n: r.rows.length}) + ' ' + t('remotes.upto', {slot: job.at, n: r.empty_run});
    return t('remotes.count', {n: r.rows.length});
  }

  // A row's edit form: key, command and counter of the record (spec 6.3, 6.7), the slot read again before the write
  const editRow = x => {
    const f = recordForm(x, commands || []);
    return h('tr', {}, h('td', {colspan: 5}, h('div', {class: 'row svc'}, f.nodes,
      h('button', {class: 'small primary', onclick: async () => {
        const v = f.read();
        if (!v) return;
        if (await act('remotes/edit', {slot: x.slot, serial: x.serial, ...v})) editing = null;
      }}, t('settings.save')),
      h('button', {class: 'small', onclick: () => { editing = null; draw(last); }}, t('dialog.cancel'))),
      h('p', {class: 'muted'}, t('remote.counter.warn'))));
  };

  function draw(r) {
    const job = r.job, running = job && job.running;
    if (!commands || (!commands.length && r.commands && r.commands.length)) { commands = r.commands || []; drawAdd(); }
    fill(status, listStatus(r));
    // Polling must not take away a field the operator is typing in
    if (!typing(listBox))
      fill(listBox,
      h('div', {class: 'row spread'}, h('h2', {style: 'margin:0'}, t('remotes.title')),
        running ? h('button', {class: 'small', onclick: () => act('remotes/cancel', {})}, t('job.cancel'))
          : h('div', {class: 'row'},
            h('button', {class: 'small', onclick: () => start('remotes/read')}, r.listed ? t('remotes.reread') : t('remotes.read')),
            h('button', {class: 'small', title: t('remotes.all.hint'), onclick: () => start('remotes/read', {all: 1})}, t('remotes.all')))),
      status,
      r.busy ? h('p', {class: 'warn'}, t('code.receiver_busy')) : null,
      r.learn_on ? h('p', {class: 'warn'}, t('code.learn_on')) : null,
      r.rows.length ? h('div', {class: 'scroll'}, h('table', {},
        h('tr', {}, [t('remote.serial'), t('remote.function'), t('remote.counter'), t('remote.slot'), t('remote.actions')].map(x => h('th', {}, x))),
        r.rows.map(x => [h('tr', {class: x.disabled ? 'muted' : ''},
          h('td', {class: 'mono'}, x.serial),
          h('td', {}, remoteFunction(x), x.key ? h('div', {class: 'muted'}, keyText(x.key)) : null,
            x.disabled ? h('div', {class: 'warn'}, t('remote.disabled')) : null),
          h('td', {}, x.counter),
          h('td', {}, x.slot),
          h('td', {class: 'row svc'},
            h('button', {class: 'small', disabled: running || !(x.key === 0 || x.key in KEY_CHANNEL), onclick: () => { editing = editing === x.slot ? null : x.slot; draw(last); }}, t('remote.edit')),
            h('button', {class: 'small', disabled: running, onclick: () => act('remotes/enable', {slot: x.slot, serial: x.serial, on: x.disabled ? 1 : 0})},
              x.disabled ? t('remote.enable') : t('remote.disable')),
            h('button', {class: 'small danger', disabled: running, onclick: async () => {
              if (!(await ask(t('remote.remove.title'), t('remote.remove.text', {serial: x.serial, slot: x.slot}), t('remote.remove')))) return;
              act('remotes/remove', {slot: x.slot, serial: x.serial});
            }}, t('remote.remove')))),
          editing === x.slot && !running ? editRow(x) : null]))) : null);
    if (!typing(learnBox)) drawLearn(job);
    if (!typing(eraseBox)) drawErase(job);
  }

  // Add by learning: listen and store afterwards, or the first remote pressed stored at once, whole (Mode I) or one key
  // (Mode II)
  const mode = h('select', {}, h('option', {value: 'listen'}, t('learn.listen')), h('option', {value: 0}, t('learn.mode1')),
    h('option', {value: 1}, t('learn.mode2')));
  const cmd = h('input', {type: 'number', min: 1, max: 15, value: 1, title: t('learn.cmd.hint')});
  const secs = h('input', {type: 'number', min: 10, max: 120, value: 60});
  const cmdLabel = h('label', {class: 'row muted', hidden: true}, t('learn.cmd'), cmd);
  mode.addEventListener('change', () => { cmdLabel.hidden = mode.value !== '1'; });
  function drawLearn(job) {
    const learning = job && job.kind === 'learn';
    const running = job && job.running;
    fill(learnBox, h('h2', {}, t('learn.title')),
      h('p', {class: 'muted'}, t('learn.text')),
      learning && running ? [h('p', {class: 'warn'}, t('learn.now', {s: job.left_s})),
        h('button', {onclick: () => act('remotes/cancel', {})}, job.listen ? t('learn.done') : t('job.cancel'))]
        : h('div', {class: 'row svc'}, mode, cmdLabel, h('label', {class: 'row muted'}, t('learn.seconds'), secs),
          h('button', {class: 'primary', disabled: running, onclick: () => start('remotes/learn',
            mode.value === 'listen' ? {listen: 1, seconds: secs.value} : {cmd: mode.value === '0' ? 0 : cmd.value, seconds: secs.value})}, t('learn.start'))),
      learning && job.reports.length && !(job.listen && !running) ? h('div', {class: 'scroll'}, h('table', {},
        h('tr', {}, [t('remote.serial'), t('learn.key'), t('learn.result')].map(x => h('th', {}, x))),
        job.reports.map(x => h('tr', {}, h('td', {class: 'mono'}, x.serial), h('td', {}, keyText(x.key)),
          h('td', {class: x.stored ? 'good' : 'muted'}, x.stored ? t('learn.stored') : job.listen ? t('learn.heard') : t('learn.ignored')))))) : null,
      learning && !running && job.code ? h('p', {class: ['stored', 'heard'].includes(job.code) && !job.error ? 'good' : 'warn'}, codeText(job.code, job.error)) : null,
      learning && job.note ? h('p', {class: 'warn'}, codeText(job.note)) : null);
  }

  // The remotes a listening session heard (spec 6.4), each stored when the operator says how: built when the session
  // ends and after each store, never by the polling
  function drawHeard() {
    heardBox.hidden = !heard.length;
    fill(heardBox, h('h2', {}, t('heard.title')), h('p', {class: 'muted'}, t('heard.text')),
      heard.map(x => {
        const f = recordForm({key: x.key in KEY_CHANNEL ? x.key : 0, counter: x.counter}, commands || []);
        return h('div', {class: 'row svc', style: 'margin:6px 0'}, h('span', {class: 'mono'}, x.serial),
          h('span', {class: 'muted'}, t('heard.pressed', {key: keyText(x.key)})),
          x.stored ? h('span', {class: 'good'}, t('learn.stored')) : [f.nodes, h('button', {class: 'small primary', onclick: async () => {
            const v = f.read();
            if (v && await add(x.serial, v, '', () => { x.stored = true; })) drawHeard();
          }}, t('remote.add'))]);
      }),
      h('p', {class: 'muted'}, t('remote.counter.warn')),
      h('button', {class: 'small', onclick: () => { heard = []; drawHeard(); }}, t('heard.clear')));
  }

  // Add from typed fields: a serial and the record's fields, at the first free slot or a chosen empty one (spec 6.3)
  function drawAdd() {
    const serial = h('input', {type: 'text', maxlength: 6, autocomplete: 'off', placeholder: t('remote.serial.placeholder'), style: 'width:110px'});
    const max = () => (last && last.slots ? last.slots : 1024) - 1;
    const slot = h('input', {type: 'number', min: 0, placeholder: t('remote.slot.first'), style: 'width:120px'});
    const f = recordForm({}, commands);
    fill(addBox, h('h2', {}, t('remote.add.typed')), h('p', {class: 'muted'}, t('remote.add.text')),
      h('div', {class: 'row svc'}, serial, f.nodes, h('label', {class: 'row muted'}, t('remote.slot'), slot),
        h('button', {class: 'primary', onclick: async () => {
          const s = serial.value.trim();
          if (!/^[0-9a-fA-F]{1,6}$/.test(s) || parseInt(s, 16) > 0x7FFFFF) return toast(t('remote.serial.bad'), 7000);
          const n = slot.value.trim();
          if (n !== '' && (!/^\d+$/.test(n) || Number(n) > max())) return toast(t('remote.slot.bad', {max: max()}));
          const v = f.read();
          if (v && await add(s.toUpperCase().padStart(6, '0'), v, n)) serial.value = '';
        }}, t('remote.add'))),
      h('p', {class: 'warn'}, t('remote.counter.warn')));
  }

  // Erase the receiver's memory (spec 6.12): one of three values, the word typed to confirm, then the device waits and
  // reads slot 0 until it is empty
  const eraseText = {'01': [t('erase.01'), t('erase.ask.01')], '02': [t('erase.02'), t('erase.ask.02')], FF: [t('erase.FF'), t('erase.ask.FF')]};
  const what = h('select', {}, Object.entries(eraseText).map(([v, x]) => h('option', {value: v}, x[0])));
  function drawErase(job) {
    const erasing = job && job.kind === 'erase', running = job && job.running;
    fill(eraseBox, h('h2', {}, t('erase.title')), h('p', {class: 'warn'}, t('erase.text')),
      erasing && running ? h('p', {}, job.left_s ? t('erase.waiting', {s: job.left_s}) : t('erase.checking', {n: job.read}), ' ', bar())
        : h('div', {class: 'row svc'}, what, h('button', {class: 'danger', disabled: running, onclick: async () => {
          const v = what.value;
          if (!(await ask(t('erase.ask.title'), eraseText[v][1], t('erase.button'), t('erase.word')))) return;
          start('remotes/erase', {what: v, confirm: v});
        }}, t('erase.button'))),
      erasing && !running && job.code ? h('p', {class: job.code === 'erased' ? 'good' : 'warn'}, codeText(job.code, job.error)) : null);
  }

  root.append(listBox, learnBox, heardBox, addBox, eraseBox, h('p', {class: 'muted'}, t('remotes.not_offered')));
  receiverPick().then(p => {
    if (!alive) return;
    at = p.at;
    if (p.picker) root.prepend(p.picker);
    poll();
  });
  return () => { alive = false; clearTimeout(timer); };
}

// A receiver's own settings, in the Settings tab: addr, the receiver's address.
function receiverPanel(root, addr) {
  const at = {addr};
  const box = h('section');
  const pinBox = h('section');
  // what the device last read or wrote; reading again is a button (a read on the bus)
  const show = c => {
    fill(box, h('div', {class: 'row spread'}, h('h2', {style: 'margin:0'}, t('rx.title')),
      h('button', {class: 'small', onclick: read}, c.read ? t('rx.reread') : t('rx.read'))),
      !c.read ? h('p', {class: 'muted'}, t('rx.unread')) : [
        h('p', {class: 'muted'}, t('rx.text', {word: c.word, age: c.age_s})),
        c.bits.filter(b => b.bit !== 8).map(b => h('label', {class: 'row svc', style: 'padding:5px 0;flex-wrap:nowrap;align-items:flex-start'},
          h('input', {type: 'checkbox', checked: b.active, onchange: async e => {
            e.target.disabled = true;
            const r = await guard(() => post('receiver/bit', {bit: b.bit, on: e.target.checked ? 1 : 0, ...at}));
            if (r) toast(t('rx.saved'));
            load();
          }}),
          // what the bit does, where the spec says more than its name (spec 6.6)
          h('span', {}, known('rxbit.' + b.bit) ? t('rxbit.' + b.bit) : b.name,
            known('rxhelp.' + b.bit) ? h('div', {class: 'muted'}, t('rxhelp.' + b.bit)) : null)))]);
    const pin = c.pin;
    const value = h('input', {type: 'number', min: 0, max: 4294967295, inputmode: 'numeric', autocomplete: 'off', placeholder: t('pin.placeholder')});
    // management on with no PIN, or a PIN with management off: the two disagree (a change that did not finish)
    const odd = pin && pin.value != null && pin.managed !== (pin.value !== 0);
    fill(pinBox, h('h2', {}, t('pin.title')),
      !pin ? h('p', {class: 'muted'}, t('rx.unread'))
        : pin.unknown ? h('p', {class: 'warn'}, t('pin.unknown'))
        : odd ? h('p', {class: 'warn'}, t('pin.odd', {pin: pin.value}))
          : h('p', {}, pin.managed ? t('pin.on') : t('pin.off'), pin.value != null ? ' ' + t('pin.value', {pin: pin.value}) : h('span', {class: 'muted'}, ' ' + t('pin.hidden'))),
      h('p', {class: 'warn'}, t('pin.warning')),
      h('div', {class: 'row svc'}, value,
        h('button', {class: 'danger', onclick: async () => {
          const v = value.value.trim();
          if (!/^\d+$/.test(v) || Number(v) < 1 || Number(v) > 4294967295) return toast(t('pin.bad'));
          if (!(await ask(t('pin.set.title'), t('pin.set.text'), t('pin.set'), v))) return;
          // the PIN as typed the second time goes along: the device checks the two agree
          if (await guard(() => post('receiver/pin', at, undefined, {value: v, value2: $('d-input').value.trim()}))) toast(t('code.pin_set'));
          load();
        }}, t('pin.set')),
        h('button', {onclick: async () => {
          if (!(await ask(t('pin.clear.title'), t('pin.clear.text'), t('pin.clear'), t('pin.clear.word')))) return;
          if (await guard(() => post('receiver/pin', {confirm: 'clear', ...at}, undefined, {value: 0}))) toast(t('code.pin_cleared'));
          load();
        }}, t('pin.clear'))));
    // spec 6.5, 6.13: whether each key and certificate is set, never a value; the coding type. Read only.
    const state = {set: t('keys.set'), unset: t('keys.unset'), unknown: t('keys.unknown')};
    const coding = c.coding;
    fill(keyBox, h('h2', {}, t('keys.title')), h('p', {class: 'muted'}, t('keys.text')),
      !c.read || !c.keys ? h('p', {class: 'muted'}, t('rx.unread')) : [
        h('div', {class: 'scroll'}, h('table', {}, c.keys.map(k => h('tr', {},
          h('td', {}, k.reg === '31' ? (k.index === 0 ? t('keys.cert.factory') : t('keys.cert', {n: k.index})) : regText(k.reg, k.name, '0A')),
          h('td', {class: k.state === 'set' ? '' : 'muted'}, state[k.state] || k.state))))),
        h('p', {}, t('keys.coding') + ': ', !coding ? t('keys.unknown')
          : coding.decoded === false ? t('keys.coding.undecoded', {hex: coding.hex})
          : !coding.defined ? t('keys.coding.none', {hex: coding.hex})
            : (coding.types.join(', ') || t('keys.coding.none', {hex: coding.hex})) + ' (' + coding.hex + ')')]);
  };
  const keyBox = h('section');
  let alive = true;
  const load = async () => { const c = await guard(() => get('receiver', at)); if (c && alive) show(c); };
  async function read() { const c = await guard(() => postWhenFree('receiver/read', at)); if (c && alive) show(c); }
  root.append(box, pinBox, keyBox);
  fill(box, h('p', {class: 'muted'}, t('rx.loading')));
  load();
  return () => { alive = false; };
}
