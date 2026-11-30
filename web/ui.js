// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// Small helpers. No framework, nothing from the internet: this page is served from the device's flash.
// Every text shown comes from t(key) and the tables in i18n/; API errors are shown by their code.
const I18N = {};
let LANG = 'en';
// Bumped when another tab is shown: a retry loop started by the old tab ends instead of acting on the bus later.
let viewGen = 0;
function pickLanguage(available, device) {
  // A choice already made in this browser wins (per viewer, localStorage), then the device's setting, then the
  // browser's languages
  let saved = null;
  try { saved = localStorage.getItem('lang'); } catch (e) { /* private mode or blocked storage: the browser decides */ }
  const want = [saved, device, ...(navigator.languages || [navigator.language || 'en'])]
    .filter(Boolean).map(l => String(l).slice(0, 2).toLowerCase());
  const langs = (available || []).filter(l => I18N[l]);
  LANG = want.find(l => langs.includes(l)) || 'en';
  document.documentElement.lang = LANG;
  const sel = $('lang');
  sel.setAttribute('aria-label', t('settings.lang.title'));
  sel.hidden = langs.length < 2;
  if (sel.hidden) return;
  const own = {en: 'English', pl: 'Polski'};  // each language's own name
  fill(sel, langs.map(l => h('option', {value: l, selected: l === LANG}, own[l] || l.toUpperCase())));
  sel.onchange = () => {
    LANG = sel.value;
    try { localStorage.setItem('lang', LANG); } catch (e) { /* the choice lasts this visit */ }
    document.documentElement.lang = LANG;
    state.pages = '';  // the tab labels are built from the tables too: let pollInfo rebuild them
    pollInfo();
    show(state.tab);
  };
}
// The text for key, with {name} replaced from vars; the English text when this language lacks it; the key itself last.
function t(key, vars) {
  const s = (I18N[LANG] && I18N[LANG][key]) ?? (I18N.en && I18N.en[key]) ?? key;
  return vars ? s.replace(/\{(\w+)\}/g, (_, k) => vars[k] ?? '') : s;
}
const known = key => !!((I18N[LANG] && I18N[LANG][key]) || (I18N.en && I18N.en[key]));
// A name the API sends in the spec's wording (state.2, cmd.03, reg.04.42, ...): this language's table entry when it has
// one, else the API's English text. English has entries only where a clearer name says exactly what the spec's row says.
const tn = (key, name) => known(key) ? t(key) : name;

function h(tag, props, ...kids) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(props || {})) {
    if (k === 'class') e.className = v;
    else if (k.startsWith('on')) e.addEventListener(k.slice(2), v);
    else if (v === true) e.setAttribute(k, '');
    else if (v !== false && v != null) e.setAttribute(k, v);
  }
  fill(e, ...kids);
  return e;
}
// Sets an element's children: nested arrays are flattened, null and false skipped, anything else becomes text.
function fill(el, ...kids) {
  el.replaceChildren(...kids.flat(9).filter(c => c != null && c !== false));
}
const $ = id => document.getElementById(id);

// An API error: the translated text of its code, else the device's own text.
class ApiError extends Error {
  constructor(body, status) {
    const code = body && body.code;
    // A refused argument: the device's text names which one and what it takes
    super(code === 'args' && body.error ? t('code.args.why', {why: body.error})
      : code === 'never_send' && body.error ? t('code.never_send.why', {why: body.error})
      : code && known('code.' + code) ? t('code.' + code) : (body && body.error) || t('error.http', {status}));
    this.code = code;
    this.status = status;
  }
}
// form: the secrets (psk, password, the PIN), sent as a form body, never in the URL, which servers log. A POST always
// has a body, empty or not, so it always carries a Content-Length.
async function call(method, path, args, signal, form) {
  const q = args ? '?' + new URLSearchParams(args) : '';
  const r = await fetch('api/' + path + q, method === 'POST'
    ? {method, headers: {'X-Gate-Console': '1'}, body: new URLSearchParams(form || {}), signal} : {signal});
  const type = r.headers.get('content-type') || '';
  const body = type.includes('json') ? await r.json() : null;
  if (body && body.service && typeof onService === 'function') onService(body.service);
  if (!r.ok || !body || !body.ok) throw new ApiError(body, r.status);
  return body;
}
const get = (path, args, signal) => call('GET', path, args, signal);
const post = (path, args, signal, form) => call('POST', path, args, signal, form);

let toastTimer;
function toast(msg, ms = 4000) {
  const el = $('toast');
  el.textContent = msg;
  el.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (el.hidden = true), ms);
}
// Runs fn, shows any error, returns its result or undefined.
async function guard(fn) {
  try { return await fn(); } catch (e) { toast(e.message, 7000); }
}

// Not modal: the page stays usable, so the Stop is never behind a dialog
// expect: a word to type, for what cannot be undone. Settles true (confirmed), false (the operator's Cancel) or null
// (closed by the page: a second ask() or cancel()), so no caller waits forever; null is falsy, "do nothing" for callers
// that need not tell them apart. cancel() closes the dialog, if it is still the open one.
let asked = null;  // settles the open confirmation
// The header wraps on a narrow screen: an open dialog sits below it, whatever its height (style.css --hdr)
const hdrHeight = () => { const h = document.querySelector('header'); if (h) document.documentElement.style.setProperty('--hdr', h.offsetHeight + 'px'); };
function ask(title, text, okLabel, expect = null) {
  if (asked) asked(null);
  let done;
  const p = new Promise(res => {
    done = v => { if (asked === done) asked = null; res(v); };
    asked = done;
    const d = $('dialog');
    $('d-title').textContent = title;
    $('d-text').textContent = text + (expect ? ' ' + t('dialog.type', {word: expect}) : '');
    $('d-ok').textContent = okLabel;
    $('d-no').textContent = t('dialog.cancel');
    const inp = $('d-input');
    inp.setAttribute('aria-label', t('dialog.input'));
    inp.hidden = !expect;
    inp.value = '';
    d.returnValue = '';
    // Enter in the typed word confirms; it still has to match
    inp.onkeydown = e => { if (e.key === 'Enter') { e.preventDefault(); d.close('yes'); } };
    d.onclose = () => {
      // A mistyped word is not a Cancel: the dialog stays, so nothing is dropped without the operator saying so
      if (d.returnValue === 'yes' && expect && inp.value.trim() !== expect) {
        toast(t('dialog.mismatch', {word: expect}));
        d.returnValue = '';
        d.show();
        return inp.focus();
      }
      done(d.returnValue === 'yes');
    };
    hdrHeight();  // now, not only on a resize: the dialog opens below the header as it is
    d.show();
    (expect ? inp : $('d-ok')).focus();
  });
  p.cancel = () => { if (asked === done) { done(null); $('dialog').onclose = null; $('dialog').close(); } };
  return p;
}

// A field the operator is typing in: polling must not rebuild it and take the focus away.
const typing = el => { const a = document.activeElement; return !!a && el.contains(a) && /^(INPUT|SELECT|TEXTAREA)$/.test(a.tagName); };

// A job's bar: done of total, or running without an end when the total is not known (a list read to its empty run)
const bar = (done, total) => h('progress', total ? {max: total, value: done} : {});

function download(name, text) {
  const a = h('a', {href: URL.createObjectURL(new Blob([text], {type: 'text/plain'})), download: name});
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 2000);
}
