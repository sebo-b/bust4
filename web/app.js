// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// Shell: header, service mode, tabs from what the device has, the Stop button.
const state = {info: null, service: null, tab: null, cleanup: null, pages: '', stop: 0, stopSeen: 0, stopLate: false, gotoAbort: null};
// Pages built so far; the others say they come later.
const VIEWS = {bus: viewBus, remotes: viewRemotes, status: viewStatus, parameters: viewParameters, diagnostics: viewDiagnostics, settings: viewSettings};

// Every response carries service mode, so the switch and the banner follow it whatever the page did last.
function onService(s) {
  const was = state.service && state.service.on;
  state.service = s;
  $('service').checked = s.on;
  $('service-label').classList.toggle('on', s.on);
  document.body.classList.toggle('service-on', s.on);
  banner();
  // A PIN that was shown and unmasked frames go with service mode: build the tab again, where they are hidden
  if (was && !s.on && state.tab) show(state.tab);
}

function banner() {
  const s = state.service, i = state.info, parts = [];
  if (s && s.on) parts.push(t('service.banner', {min: Math.max(1, Math.round(s.left_s / 60))}));
  if (i && i.simulator) parts.push(t('banner.simulator'));
  // The access point's password is still the default and the access point can come up: a reminder, nothing enforced
  const apWarn = i && i.ap_warn;
  if (apWarn) parts.push(t('banner.ap_default'));
  const b = $('banner');
  b.hidden = !parts.length;
  b.className = s && s.on ? 'service' : 'warn';
  fill(b, parts.join(' '), apWarn && state.tab !== 'settings' ? [' ', h('a', {href: '#settings'}, t('banner.ap_default.link'))] : null);
}

function placeholder(root) {
  root.append(h('section', {}, h('p', {class: 'placeholder'}, t('page.later'))));
}

function show(id) {
  if (state.cleanup) { state.cleanup(); state.cleanup = null; }
  if ($('dialog').open) $('dialog').close();  // a confirmation left open belongs to the tab being left
  viewGen++;
  const pages = state.info ? state.info.pages : [];
  const page = pages.includes(id) ? id : pages.includes('status') ? 'status' : pages.includes('bus') ? 'bus' : pages[0];
  state.tab = page;
  if (page) location.hash = page;
  for (const b of $('nav').children) b.classList.toggle('active', b.dataset.id === page);
  const main = $('main');
  fill(main);
  banner();
  if (page) state.cleanup = (VIEWS[page] || placeholder)(main) || null;
}

function nav(pages) {
  fill($('nav'), pages.map(p => {
    // The click sets the hash; hashchange shows the tab, once (a direct show() here ran it twice)
    const b = h('button', {onclick: () => { location.hash = p; }}, t('tab.' + p));
    b.dataset.id = p;
    return b;
  }));
}

$('service').addEventListener('change', async e => {
  const on = e.target.checked;
  e.target.checked = !on;  // until the device says so
  if (on && !(await ask(t('service.ask.title'), t('service.ask.text'), t('service.ask.ok')))) return;
  await guard(() => post('service', on ? {on: 1, confirm: 1} : {on: 0}));
});

// Stop: never asks, never waits for anything else the page does.
$('stop').addEventListener('click', async () => {
  // A go-to still waiting in the page is dropped before the Stop: no SET after it (spec 5.2)
  if (state.gotoAbort) state.gotoAbort.abort();
  const r = await guard(() => post('stop'));
  if (!r) return;
  const n = state.stop = r.stop;
  state.stopSeen = 0;
  state.stopLate = false;
  toast(t('stop.queued'));
  // Not sent within 2 s: say so, the gate may still be moving
  setTimeout(() => {
    if (state.stop !== n || state.stopSeen) return;
    state.stopLate = true;
    toast(t('stop.unsent'), 10000);
  }, 2000);
  pollInfo();
});

function stopProgress(s) {
  if (!state.stop) return;
  if (s.failed >= state.stop && s.failed > s.sent) {
    toast(t('stop.failed', {why: s.error && known('code.' + s.error) ? t('code.' + s.error) : s.error ? s.error + '.' : ''}), 7000);
    state.stop = 0;
  } else if (s.stopped >= state.stop) {
    toast(t('stop.stopped'));
    state.stop = 0;
  } else if (s.sent >= state.stop && state.stopSeen < 1) {
    toast(t('stop.sent'));
    state.stopSeen = 1;
  } else if (state.stopSeen < 1) {
    toast(state.stopLate ? t('stop.unsent') : t('stop.progress', {asked: s.asked, sent: s.sent, stopped: s.stopped}), 10000);
  }
}

let infoTimer;
async function pollInfo() {
  clearTimeout(infoTimer);
  try {
    const i = await get('info');
    const first = !state.info;
    state.info = i;
    // A store that failed after its accepted answer: the open Device tab follows /info, not only its own draw
    const failed = $('store-failed');
    if (failed) failed.hidden = !i.store_failed;
    if (first) pickLanguage(i.languages, i.language);
    $('title').textContent = document.title = i.name || t('app.title');
    $('chip').textContent = t('role.' + i.role) + (i.via_ap ? ' · ' + t('chip.ap') : '');
    $('chip').className = 'chip good';
    const cu = i.control_unit;
    // Where the Stop goes (also, before any scan, the one node heard sending state events); with several control
    // units on the bus, the first one heard
    $('stop').hidden = !i.stop_to;
    $('stop').textContent = t('stop.button');
    $('stop').title = i.stop_to ? t(cu.count > 1 ? 'stop.target.many' : 'stop.target', {addr: i.stop_to, n: cu.count}) : '';
    $('service-text').textContent = t('service.label');
    $('service-label').title = t('service.hint');
    banner();
    // Opening the console asks who is on the bus, so the Stop button knows the control unit and the device tables
    // show each node's product: once since the device started (it refuses after that); later only the scan button.
    if (first && i.role === 'tool' && !i.scanned) state.scan = post('nodes', {auto: 1}).then(pollInfo, () => {});
    if (i.pages.join() !== state.pages) {
      state.pages = i.pages.join();
      nav(i.pages);
      // Opens on the Device tab while the network, the access point password or the LAN login is still to be set
      show(first ? location.hash.slice(1) || (i.setup ? 'settings' : '') : state.tab);
    }
    stopProgress(i.stop);
    if (first && cu.count > 1) toast(t('stop.target.many', {addr: i.stop_to || cu.addr, n: cu.count}), 10000);
  } catch (e) {
    if (e.code !== 'busy') {
      $('chip').textContent = t('chip.offline');
      $('chip').className = 'chip bad';
    }
  }
  infoTimer = setTimeout(pollInfo, state.stop ? 500 : 3000);
}

$('title').textContent = t('app.title');
new ResizeObserver(hdrHeight).observe(document.querySelector('header'));  // and while a dialog is open
$('chip').textContent = t('chip.connecting');
window.addEventListener('hashchange', () => show(location.hash.slice(1)));
pollInfo();
