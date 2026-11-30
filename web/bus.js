// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// The bus tab: who is on the bus, every frame decoded as it comes, and raw send where the firmware has it.
function viewBus(root) {
  const MAX_ROWS = 1500;
  let cursor = null, paused = false, filter = '', timer, alive = true, lost = 0, evicted = 0;
  const rows = [];
  const frames = h('div', {id: 'frames'});
  const lostNote = h('p', {class: 'warn', hidden: true});
  // Frames the device dropped, and frames this view dropped at MAX_ROWS: both are holes in what the export holds
  const holes = () => [lost && t('bus.lost', {n: lost}), evicted && t('bus.evicted', {n: evicted})].filter(Boolean).join(' ');
  const showHoles = () => { const s = holes(); lostNote.hidden = !s; lostNote.textContent = s; };
  const showHex = h('input', {type: 'checkbox', checked: true, onchange: () => redraw()});
  const pause = h('button', {class: 'small', onclick: () => { paused = !paused; pause.textContent = t(paused ? 'bus.resume' : 'bus.pause'); }}, t('bus.pause'));
  const dirName = d => t({'<': 'dir.rx', '>': 'dir.tx', '=': 'dir.echo', '!': 'dir.junk'}[d] || 'dir.rx');
  const rowEl = f => {
    const cls = f.d === '>' ? 'tx' : f.d === '!' ? 'err' : '';
    return h('div', {class: 'f ' + cls, title: dirName(f.d)},
      h('span', {class: 'x'}, h('span', {class: 't'}, (f.t / 1000).toFixed(3) + ' ' + f.d + ' '), f.d === '!' ? t('bus.junk') : f.x || t('bus.nodecode')),
      showHex.checked ? h('span', {class: 'h'}, f.h) : null);
  };
  const matches = f => !filter || ((f.x || '') + ' ' + f.h).toLowerCase().includes(filter);
  // A redraw keeps the reading position: only new frames follow the view down
  function redraw() { fill(frames, ...rows.filter(matches).map(rowEl)); }
  const poll = async () => {
    if (!alive) return;
    let again = 500;
    if (!paused) {
      try {
        const r = await get('frames', cursor == null ? {n: 64} : {since: cursor, n: 64});
        cursor = r.next;
        // Frames the device dropped before this answer: the capture has a hole, and so does an export of it
        lost += r.lost;
        if (r.frames.length) {
          const stick = frames.scrollHeight - frames.scrollTop - frames.clientHeight < 40;
          for (const f of r.frames) {
            rows.push(f);
            if (matches(f)) frames.append(rowEl(f));
          }
          while (rows.length > MAX_ROWS) { const gone = rows.shift(); if (matches(gone) && frames.firstChild) frames.firstChild.remove(); evicted++; }
          if (stick) frames.scrollTop = frames.scrollHeight;
        }
        showHoles();
        if (r.next < r.head) again = 20;  // behind: at once
      } catch (e) { /* the header shows the connection */ }
    }
    timer = setTimeout(poll, again);
  };

  const nodesBox = h('div');
  const drawNodes = list => fill(nodesBox, list.length ? h('div', {class: 'scroll'}, h('table', {},
    h('tr', {}, [t('nodes.addr'), t('nodes.kind'), t('nodes.product'), t('nodes.hw'), t('nodes.fw'), t('nodes.heard')].map(x => h('th', {}, x))),
    list.map(n => h('tr', {}, h('td', {class: 'mono'}, n.addr), h('td', {}, t('kind.' + n.kind)),
      [n.product, n.hw, n.fw].map(v => h('td', {class: 'mono'}, v || '–')), h('td', {}, n.heard))))) :
    h('p', {class: 'muted'}, t('nodes.none')));
  const loadNodes = async () => { await state.scan; const r = await guard(() => get('nodes')); if (r) drawNodes(r.nodes); };
  const scan = h('button', {class: 'small', onclick: async () => {
    scan.disabled = true;
    const r = await guard(() => post('nodes'));
    scan.disabled = false;
    if (r) { drawNodes(r.nodes); toast(t('nodes.found', {n: r.found})); }
  }}, t('nodes.scan'));
  if (state.info && state.info.role !== 'tool') scan.hidden = true;

  root.append(
    h('section', {}, h('div', {class: 'row spread'}, h('h2', {style: 'margin:0'}, t('nodes.title')), scan), nodesBox),
    h('section', {}, h('div', {class: 'row spread'}, h('h2', {style: 'margin:0'}, t('bus.title')),
      h('div', {class: 'row'}, h('input', {type: 'search', placeholder: t('bus.filter'), oninput: e => { filter = e.target.value.toLowerCase(); redraw(); }}),
        h('label', {class: 'row muted'}, showHex, t('bus.hex')), pause,
        h('button', {class: 'small', onclick: () => { rows.length = 0; lost = evicted = 0; showHoles(); fill(frames); }}, t('bus.clear')),
        h('button', {class: 'small', title: t('bus.download.hint'), onclick: () => { const note = holes(); download('bus.txt', (note ? note + '\n' : '') + rows.map(f => `${f.t} ${f.d} ${f.h}  ; ${f.x}`).join('\n') + '\n'); }}, t('bus.download')))),
      h('div', {style: 'margin-top:10px'}, frames, lostNote)));
  if (state.info && state.info.raw_send) root.append(rawSend());
  loadNodes();
  poll();
  return () => { alive = false; clearTimeout(timer); };
}

// Raw send: any valid frame but the bootloader's, in service mode only; the answers show here and in the list above.
function rawSend() {
  const hexIn = h('input', {class: 'mono', style: 'flex:1;min-width:220px', placeholder: t('raw.placeholder'), value: 'FFFF 5090 08 0004990000'});
  const wait = h('input', {type: 'number', value: 500, min: 0, max: 1000, title: t('raw.wait.hint')});
  const collect = h('input', {type: 'checkbox', title: t('raw.all.hint')});
  const res = h('pre', {hidden: true});
  // Spec 2.2: SIZE above 57 is too long for some control units. Shown, not refused: raw is raw.
  const big = h('p', {class: 'warn', hidden: true}, t('raw.size'));
  const sizeCheck = () => {
    const b = (hexIn.value.replace(/[^0-9a-f]/gi, '').match(/../g) || []).map(x => parseInt(x, 16));
    big.hidden = !((b[0] === 0x55 ? b[1] : b.length + 3) > 57);
  };
  hexIn.oninput = sizeCheck;
  const send = async () => {
    // The frame goes in the form body, as the secrets do: a query string ends up in server logs
    const r = await guard(() => post('raw', collect.checked ? {wait_ms: wait.value, collect: 1} : {wait_ms: wait.value},
      undefined, {hex: hexIn.value}));
    if (!r) return;
    res.hidden = false;
    res.textContent = [t('raw.sent') + ' ' + r.sent, '      ' + r.sent_text,
      ...r.replies.map(x => t('raw.reply') + ' ' + x.hex + '\n      ' + x.text), r.timeout ? t('raw.noreply') : ''].filter(Boolean).join('\n');
  };
  return h('section', {}, h('h2', {}, t('raw.title')), h('p', {class: 'muted'}, t('raw.text')),
    h('div', {class: 'row svc'}, hexIn, h('label', {class: 'row muted'}, t('raw.wait'), wait), h('label', {class: 'row muted'}, collect, t('raw.all')),
      h('button', {class: 'primary', onclick: send}, t('raw.send'))), big, res);
}
