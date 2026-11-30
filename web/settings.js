// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// The Device tab: the device's own network where the console owns it (Wi-Fi network, LAN login, access point
// password and fallback, language, factory reset). The device never sends a password back, only whether one is set.

// The Wi-Fi arguments as the device checks them (rules::ssid_ok, rules::psk_ok): the name 1-32 bytes; the password
// none (an open network), 8-63 printable characters or 64 hex digits. The wrong one's name, or null.
function wifiBad(name, psk) {
  const len = new TextEncoder().encode(name).length;
  if (!len || len > 32 || name.includes('\u0000')) return 'ssid';
  if (psk && !(psk.length === 64 ? /^[0-9a-fA-F]+$/.test(psk) : psk.length >= 8 && psk.length <= 63 && !/[^\x20-\x7e]/.test(psk)))
    return 'psk';
  return null;
}

function viewSettings(root) {
  const box = h('div');
  root.append(box);
  // The device's own figures: uptime and memory (ping, device builds) and the bus counters (info). Local values, no
  // bus traffic; read with the rest of the tab.
  const health = h('div');
  const loadHealth = async () => {
    const [p, i] = await Promise.all([get('ping').catch(() => null), get('info').catch(() => null)]);
    const kb = n => (n / 1024).toFixed(1);
    const up = s => { const d = Math.floor(s / 86400), hh = Math.floor(s % 86400 / 3600), m = Math.floor(s % 3600 / 60); return t('settings.uptime.v', {d, h: hh, m}); };
    fill(health,
      p && p.uptime_s != null ? h('p', {}, t('settings.uptime'), ' ', up(p.uptime_s)) : null,
      p && p.heap != null ? h('p', {}, t('settings.memory', {free: kb(p.heap), min: kb(p.heap_min), block: kb(p.heap_block)})) : null,
      i && i.bus ? h('p', {}, t('settings.bus', {rx: i.bus.rx, tx: i.bus.tx, bad: i.bus.bad, timeouts: i.bus.timeouts})) : null);
  };
  const load = async () => { loadHealth(); const s = await guard(() => get('settings')); if (s) draw(s); };
  // After a Wi-Fi save: the device tries the network for up to a minute (then puts the previous one back), so its
  // state is read again until it joined that one or the try is over (25 reads 3 s apart). On a change only the Wi-Fi
  // section is drawn again: what is being typed elsewhere, or an upload's progress, stays. A newer save or leaving
  // the tab ends the loop (watchGen), also while a read is still under way.
  let watch, watchGen = 0, shown = '', wifiSection = null;
  const stopWatch = () => { watchGen++; clearTimeout(watch); };
  const watchWifi = name => {
    stopWatch();
    const my = watchGen;
    let n = 0;
    const tick = async () => {
      let s = null;
      try { s = await get('settings'); } catch (e) { /* the device is switching networks */ }
      if (my !== watchGen) return;
      const w = s && s.wifi;
      if (w && JSON.stringify(w) !== shown && wifiSection) {
        shown = JSON.stringify(w);
        const next = wifi(s);
        wifiSection.replaceWith(next);
        wifiSection = next;
      }
      if (!(w && w.connected && w.ssid === name) && ++n < 25) watch = setTimeout(tick, 3000);
    };
    watch = setTimeout(tick, 3000);
  };
  // A write: service mode as for every write; the page reloads what the device holds now
  const save = async (path, args, done, form) => {
    const r = await guard(() => post('settings/' + path, args, undefined, form));
    if (r) toast(done || t('settings.saved'));
    load();
    return r;
  };
  const pw = () => h('input', {type: 'password', autocomplete: 'new-password'});

  // The signal of the connection now, in every build (s.link; absent where the host has no Wi-Fi)
  const signal = s => s.link && s.link.connected ? ' ' + t('settings.signal', {rssi: s.link.rssi}) : null;
  // A build that leaves the network to its YAML: only what the connection is
  const link = s => !s.link ? null : h('p', {}, s.link.connected
    ? [t('settings.wifi.connected', {ssid: s.link.ssid, ip: s.link.ip}), signal(s)] : t('settings.link.none'));

  function wifi(s) {
    const other = '\u0000';  // the option for a network typed by hand (hidden, or not in the scan)
    const pick = h('select', {}, s.networks.map(n => h('option', {value: n.ssid},
      t(n.lock ? 'settings.wifi.net' : 'settings.wifi.net.open', {ssid: n.ssid, rssi: n.rssi}))),
      h('option', {value: other}, t('settings.wifi.other')));
    const w = s.wifi;
    // The network it is on: picked in the scan's list, or typed in the box ("Other network" when the list lacks it)
    const listed = !!w.ssid && s.networks.some(n => n.ssid === w.ssid);
    if (listed) pick.value = w.ssid;
    else if (w.ssid && s.networks.length) pick.value = other;
    const ssid = h('input', {type: 'text', maxlength: 32, autocomplete: 'off', placeholder: t('settings.wifi.ssid'), hidden: s.networks.length > 0 && pick.value !== other, value: w.ssid || ''});
    pick.onchange = () => { ssid.hidden = pick.value !== other; };
    if (!s.networks.length) pick.hidden = true;
    const psk = pw();
    psk.placeholder = t('settings.wifi.psk');
    return h('section', {}, h('h2', {}, t('settings.wifi.title')),
      h('p', {}, w.connected ? [t('settings.wifi.connected', {ssid: w.ssid, ip: w.ip}), signal(s)]
        : w.ssid ? t('settings.wifi.saved', {ssid: w.ssid}) : t('settings.wifi.none')),
      h('div', {class: 'row svc'}, pick, ssid, psk, h('button', {class: 'primary', onclick: async () => {
        const name = pick.hidden || pick.value === other ? ssid.value : pick.value;
        const p = psk.value, bad = wifiBad(name, p);
        if (bad) return toast(t(bad === 'ssid' ? 'settings.wifi.ssid.bad' : 'settings.wifi.psk.bad'), 7000);
        if (!(await ask(t('settings.wifi.ask.title'), t('settings.wifi.ask.text', {ssid: name}), t('settings.save')))) return;
        if (await save('wifi', {ssid: name}, t('settings.wifi.done'), {psk: p})) watchWifi(name);
      }}, t('settings.save'))),
      h('p', {class: 'muted'}, t('settings.wifi.hint')));
  }

  function login(s) {
    if (s.web_login) return h('section', {}, h('h2', {}, t('settings.login.title')), h('p', {class: 'muted'}, t('settings.login.web')));
    const user = h('input', {type: 'text', maxlength: 32, autocomplete: 'off', placeholder: t('settings.login.user')});
    const p1 = pw(), p2 = pw();
    p1.placeholder = t('settings.login.password');
    p2.placeholder = t('settings.again');
    return h('section', {}, h('h2', {}, t('settings.login.title')),
      h('p', {class: s.lan_login ? '' : 'warn'}, s.lan_login ? t('settings.login.set') : t('settings.login.unset')),
      h('div', {class: 'row svc'}, user, p1, p2, h('button', {class: 'primary', onclick: async () => {
        // Checked here too: the device refuses an invalid one and keeps the old login
        if (!user.value || user.value.includes(':') || !p1.value) return toast(t('settings.login.bad'));
        if (p1.value !== p2.value) return toast(t('settings.mismatch'));
        save('login', {user: user.value}, undefined, {password: p1.value});
      }}, t('settings.save')),
      s.lan_login ? h('button', {class: 'danger', onclick: async () => {
        if (await ask(t('settings.login.clear.title'), t('settings.login.clear.text'), t('settings.login.clear'))) save('login', {clear: 1});
      }}, t('settings.login.clear')) : null),
      h('p', {class: 'muted'}, t('settings.login.hint'), ' ', t('settings.login.tabs')));
  }

  function ap(s) {
    const p1 = pw(), p2 = pw();
    p1.placeholder = t('settings.ap.password');
    p2.placeholder = t('settings.again');
    const fb = h('input', {type: 'checkbox', checked: s.fallback, disabled: s.ap_default && !s.fallback, onchange: e => {
      e.target.disabled = true;
      save('fallback', {on: e.target.checked ? 1 : 0});
    }});
    return h('section', {}, h('h2', {}, t('settings.ap.title')),
      h('p', {class: s.ap_default ? 'warn' : ''}, s.ap_default ? t('settings.ap.default') : t('settings.ap.changed'),
        ' ', s.ap.active ? t('settings.ap.up', {n: s.ap.clients}) : t('settings.ap.down')),
      h('div', {class: 'row svc'}, p1, p2, h('button', {class: 'primary', onclick: async () => {
        if (p1.value.length < 8 || p1.value.length > 63 || /[^\x20-\x7e]/.test(p1.value)) return toast(t('settings.ap.bad'));
        if (p1.value !== p2.value) return toast(t('settings.mismatch'));
        if (!(await ask(t('settings.ap.ask.title'), t('settings.ap.ask.text'), t('settings.save')))) return;
        save('ap', {}, undefined, {password: p1.value});
      }}, t('settings.save'))),
      h('label', {class: 'row svc', style: 'padding-top:8px'}, fb, t('settings.fallback', {s: s.fallback_s})),
      h('p', {class: 'muted'}, s.ap_default ? t('settings.fallback.needs') : t('settings.fallback.hint')));
  }

  function language(s) {
    if (s.languages.length < 2) return null;
    const sel = h('select', {}, h('option', {value: '', selected: !s.language}, t('settings.lang.browser')),
      s.languages.map(l => h('option', {value: l, selected: l === s.language}, ({en: 'English', pl: 'Polski'})[l] || l.toUpperCase())));
    sel.onchange = () => save('language', {lang: sel.value});
    return h('section', {}, h('h2', {}, t('settings.lang.title')), h('div', {class: 'row svc'}, sel),
      h('p', {class: 'muted'}, t('settings.lang.hint')));
  }

  // An ESP32 app image: magic 0xE9, the app descriptor's magic word 0xABCD5432 at offset 32 (the device checks the same)
  const appImage = async f => {
    const b = new Uint8Array(await f.slice(0, 36).arrayBuffer());
    return b.length === 36 && b[0] === 0xE9 && b[32] === 0x32 && b[33] === 0x54 && b[34] === 0xCD && b[35] === 0xAB;
  };

  // The firmware upload: the raw image as the body (XMLHttpRequest for its upload progress), service mode on. The
  // device decides before it reads the image; a refused one gets a status, or the console's own JSON refusal.
  function update() {
    const file = h('input', {type: 'file', accept: '.bin,application/octet-stream'});
    const bar = h('progress', {max: 1, value: 0, hidden: true});
    const go = h('button', {class: 'danger', onclick: async () => {
      const f = file.files[0];
      if (!f || !f.size) return toast(t('settings.ota.pick'));
      if (!state.service || !state.service.on) return toast(t('code.service_off'));
      if (!(await appImage(f))) return toast(t('code.ota_image'), 9000);
      if (!(await ask(t('settings.ota.ask.title'), t('settings.ota.ask.text', {name: f.name}), t('settings.ota.ok')))) return;
      go.disabled = true;
      bar.hidden = false;
      const x = new XMLHttpRequest();
      x.open('POST', 'api/ota');
      x.setRequestHeader('X-Gate-Console', '1');
      x.setRequestHeader('Content-Type', 'application/octet-stream');
      x.upload.onprogress = e => { if (e.lengthComputable) bar.value = e.loaded / e.total; };
      x.onloadend = () => {
        go.disabled = false;
        let body = null;
        try { body = JSON.parse(x.responseText); } catch (e) { /* refused before the upload: no JSON */ }
        if (x.status === 200 && body && body.ok) {
          toast(t('settings.ota.done'), 15000);
          setTimeout(() => location.reload(), 15000);
        } else {
          bar.hidden = true;
          // No JSON: a status is the device's refusal; no status is a lost connection, the outcome unknown
          toast(body ? new ApiError(body, x.status).message : x.status ? t('settings.ota.refused') : t('settings.ota.lost'), 9000);
        }
      };
      x.send(f);
    }}, t('settings.ota.ok'));
    return h('section', {}, h('h2', {}, t('settings.ota.title')), h('p', {class: 'muted'}, t('settings.ota.text')),
      h('div', {class: 'row svc'}, file, go), bar);
  }

  function reset() {
    return h('section', {}, h('h2', {}, t('settings.reset.title')), h('p', {class: 'muted'}, t('settings.reset.text')),
      h('div', {class: 'row svc'}, h('button', {class: 'danger', onclick: async () => {
        if (!(await ask(t('settings.reset.title'), t('settings.reset.text'), t('settings.reset.ok'), t('settings.reset.word')))) return;
        save('reset', {confirm: 'reset'}, t('settings.reset.done'));
      }}, t('settings.reset.ok'))));
  }

  function draw(s) {
    if (s.wifi) shown = JSON.stringify(s.wifi);
    wifiSection = s.managed ? wifi(s) : null;
    const head = h('section', {}, h('h2', {}, t('settings.device')), h('p', {class: 'muted'}, t('settings.build', {build: s.build})), health,
      h('p', {class: 'warn', id: 'store-failed', hidden: !(state.info && state.info.store_failed)}, t('settings.store_failed')));
    if (!s.managed) return fill(box, head, h('section', {}, link(s), h('p', {class: 'muted'}, t('settings.unmanaged'))));
    fill(box, head, wifiSection, login(s), ap(s), language(s), update(), reset());
  }
  fill(box, h('p', {class: 'muted'}, t('settings.loading')));
  load();
  return stopWatch;
}
