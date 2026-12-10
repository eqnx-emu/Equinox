// Equinox: manage from the browser. Plain JS, no framework; every text comes
// from the console in its language (/api/strings).
'use strict';

let words = {};
const $ = (id) => document.getElementById(id);

function t(key, vars) {
  let text = words[key] || key;
  for (const [k, v] of Object.entries(vars || {})) text = text.split('{' + k + '}').join(String(v));
  return text;
}

// The console's button names come as ⟦A⟧: drawn as keys.
function keys(text) {
  return String(text).split(/⟦([^⟧]*)⟧/).map((part, i) => (i % 2 ? el('kbd', { class: 'key' }, part) : part));
}

// For places that hold only text (a select's options).
function plain(text) {
  return String(text).replace(/⟦([^⟧]*)⟧/g, '$1');
}

function put(node, text) {
  node.replaceChildren(...keys(text));
}

function el(tag, attrs, ...children) {
  const node = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs || {})) {
    if (k === 'class') node.className = v;
    else if (k.startsWith('on')) node.addEventListener(k.slice(2), v);
    else if (v !== undefined && v !== null && v !== false) node.setAttribute(k, v === true ? '' : v);
  }
  for (const c of children) {
    if (c === null || c === undefined) continue;
    if (typeof c !== 'string') node.append(c);
    else if (tag === 'option' || tag === 'kbd') node.append(plain(c));
    else node.append(...keys(c));
  }
  return node;
}

function size(bytes) {
  if (bytes === null || bytes === undefined) return '';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let n = bytes, u = 0;
  while (n >= 1000 && u < units.length - 1) { n /= 1000; u++; }
  return (u === 0 ? n : n.toFixed(n < 10 ? 2 : 1)) + ' ' + units[u];
}

function toast(text) {
  const box = $('toast');
  put(box, text);
  box.hidden = false;
  clearTimeout(toast.timer);
  toast.timer = setTimeout(() => { box.hidden = true; }, 4000);
}

class ApiError extends Error {
  constructor(status, body) { super(body && body.error || String(status)); this.status = status; this.body = body || {}; }
}

async function api(method, path, body) {
  const options = { method, credentials: 'same-origin', headers: { 'X-Eqnx': '1' } };
  if (body !== undefined) { options.headers['Content-Type'] = 'application/json'; options.body = JSON.stringify(body); }
  let response;
  try { response = await fetch(path, options); } catch (e) { throw new ApiError(0, { error: 'offline' }); }
  let data = null;
  try { data = await response.json(); } catch (e) { data = null; }
  if (response.status === 401 && data && data.error === 'login') { showLogin(t('login_needed')); throw new ApiError(401, data); }
  if (!response.ok) throw new ApiError(response.status, data);
  return data;
}

function problem(e) {
  if (e.status === 0) return t('offline');
  if (e.status === 503) return t('error_console');
  if (e.body && e.body.error === 'installing') return t('installing_block');
  if (e.body && e.body.error === 'running') return t('game_running');
  if (e.body && e.body.detail) return t('error_generic', { e: e.body.detail });
  return t('error_generic', { e: (e.body && (e.body.field || e.body.error)) || e.status });
}

function ask(text, items) {
  return new Promise((resolve) => {
    const dialog = $('confirm');
    put($('confirm-text'), text);
    const list = $('confirm-list');
    list.replaceChildren(...(items || []).map((i) => el('li', {}, i)));
    dialog.returnValue = '';
    dialog.onclose = () => resolve(dialog.returnValue === 'ok');
    dialog.showModal();
  });
}

// MARK: - Login

// The room of each tab, as on the console: its colours paint the page.
const rooms = { games: 'pc', install: 'hosts', saves: 'hosts', library: 'library', settings: 'settings' };
function enter(room) { document.documentElement.dataset.room = room; }

function showLogin(message) {
  enter('pc');
  $('tabs').hidden = true;
  for (const s of document.querySelectorAll('.tab')) s.hidden = true;
  $('login').hidden = false;
  put($('login-error'), message || '');
  $('pin').focus();
}

async function login(event) {
  event.preventDefault();
  const pin = $('pin').value.replace(/\D/g, '');
  try {
    await api('POST', '/api/login', { pin });
    $('pin').value = '';
    $('login').hidden = true;
    start();
  } catch (e) {
    if (e.status === 401) put($('login-error'), e.body.wait ? t('locked', { s: e.body.wait }) : t('wrong_pin'));
    else if (e.status === 429) put($('login-error'), t('locked', { s: e.body.wait }));
    else put($('login-error'), problem(e));
  }
}

// MARK: - Tabs

let current = 'games';
function show(tab) {
  current = tab;
  enter(rooms[tab] || 'pc');
  for (const b of document.querySelectorAll('#tabs [data-tab]')) b.classList.toggle('on', b.dataset.tab === tab);
  for (const s of document.querySelectorAll('.tab')) s.hidden = s.id !== tab;
  if (tab === 'games') loadGames();
  if (tab === 'install') { loadSpace(); pollQueue(); }
  if (tab === 'library') loadLibrary();
  if (tab === 'settings') loadSettings();
}

function start() {
  $('tabs').hidden = false;
  show(current);
}

// MARK: - Games

const kinds = { base: 'kind_base', update: 'kind_update', dlc: 'kind_dlc' };
const places = { sd: 'where_sd', nand: 'where_nand', card: 'where_card', other: 'where_other' };

async function loadGames() {
  const state = $('games-state');
  put(state, t('loading'));
  let games;
  try { games = await api('GET', '/api/games'); } catch (e) { put(state, problem(e)); return; }
  put(state, games.length ? '' : t('games_empty'));
  games.sort((a, b) => a.title.localeCompare(b.title));
  $('game-list').replaceChildren(...games.map(gameCard));
}

function gameCard(g) {
  const where = [];
  if (g.sd) where.push(el('span', { class: 'badge' }, t('where_sd')));
  if (g.nand) where.push(el('span', { class: 'badge' }, t('where_nand')));
  if (!g.here) where.push(el('span', { class: 'badge' }, t('not_here')));
  const total = (g.sd || 0) + (g.nand || 0);
  const contents = el('ul', { class: 'contents', hidden: true });
  const card = el('li', { class: 'game' },
    el('img', { src: '/api/games/' + g.id + '/icon', alt: '', loading: 'lazy', width: 72, height: 72 }),
    el('div', {},
      el('h3', {}, g.title),
      el('div', { class: 'meta' }, [g.publisher, g.version && t('version', { v: g.version }), total ? size(total) : ''].filter(Boolean).join(' · ')),
      el('div', { class: 'meta' }, ...where),
      el('div', { class: 'actions' },
        el('button', { class: 'small', onclick: () => backup(g) }, t('backup')),
        el('button', { class: 'small', onclick: () => toggleContents(g, contents) }, t('manage')),
        el('button', { class: 'small danger', onclick: () => deleteGame(g) }, t('delete_game')))),
    contents);
  return card;
}

async function backup(g) {
  try {
    const saves = await api('GET', '/api/games/' + g.id + '/saves');
    if (!saves.count) { toast(t('no_save')); return; }
    window.location.href = '/api/games/' + g.id + '/save.zip';
  } catch (e) { toast(problem(e)); }
}

async function toggleContents(g, list) {
  if (!list.hidden) { list.hidden = true; return; }
  list.hidden = false;
  list.replaceChildren(el('li', { class: 'muted' }, t('loading')));
  let items;
  try { items = await api('GET', '/api/games/' + g.id + '/contents'); } catch (e) { list.replaceChildren(el('li', { class: 'error' }, problem(e))); return; }
  const order = { base: 0, update: 1, dlc: 2 };
  items.sort((a, b) => order[a.kind] - order[b.kind] || a.id.localeCompare(b.id));
  list.replaceChildren(...items.map((c) => el('li', {},
    el('span', {}, el('strong', {}, t(kinds[c.kind])), ' ', el('span', { class: 'muted' },
      [c.kind === 'dlc' ? c.id : '', 'v' + c.version, t(places[c.storage] || 'where_other'), size(c.size)].filter(Boolean).join(' · '))),
    c.kind === 'base' ? null : el('button', { class: 'small danger', onclick: () => deleteContent(g, c, list) }, t('delete_content')))));
}

async function deleteGame(g) {
  if (!await ask(t('delete_game_confirm', { name: g.title }))) return;
  try {
    await api('DELETE', '/api/games/' + g.id, { confirm: true });
    toast(t('deleted', { name: g.title }));
    loadGames();
  } catch (e) { toast(problem(e)); }
}

async function deleteContent(g, c, list) {
  if (!await ask(t('delete_content_confirm', { kind: t(kinds[c.kind]) + ' v' + c.version, name: g.title }))) return;
  try {
    await api('DELETE', '/api/games/' + g.id + '/contents/' + c.id, { confirm: true });
    toast(t('deleted', { name: t(kinds[c.kind]) }));
    list.hidden = true;
    loadGames();
  } catch (e) { toast(problem(e)); }
}

// MARK: - Saves

async function backupAll(event) {
  event.preventDefault();
  try {
    const saves = await api('GET', '/api/saves');
    if (!saves.count) { toast(t('no_save')); return; }
    window.location.href = '/api/saves.zip';
  } catch (e) { toast(problem(e)); }
}

// MARK: - Install

let chosen = [];
let sending = null; // the batch going up: { id, xhr }

function choose(list) {
  const packages = [], left = [];
  for (const f of list) (/\.(nsp|nsz)$/i.test(f.name) ? packages : left).push(f);
  for (const f of packages) if (!chosen.some((c) => c.name === f.name)) chosen.push(f);
  put($('left-out'), left.length ? t('only_packages', { names: left.map((f) => f.name).join(', ') }) : '');
  drawChosen();
}

function drawChosen(progress) {
  $('chosen').replaceChildren(...chosen.map((f, i) => {
    const p = progress && progress[i];
    return el('li', {}, el('div', { class: 'line' }, el('span', {}, f.name), el('span', { class: 'muted' }, size(f.size))),
      p !== undefined ? el('progress', { max: 1, value: p }) : null);
  }));
  $('send').disabled = !chosen.length || !!sending;
  $('clear').disabled = !chosen.length && !sending;
}

async function loadSpace() {
  try {
    const space = await api('GET', '/api/space');
    const sel = $('target');
    sel.options[0].textContent = t('target_sd') + (space.sd !== null ? ' — ' + t('free', { size: size(space.sd) }) : '');
    sel.options[1].textContent = t('target_nand') + (space.nand !== null ? ' — ' + t('free', { size: size(space.nand) }) : '');
  } catch (e) { /* the list still works */ }
}

function upload(id, file, onProgress) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    sending.xhr = xhr;
    xhr.open('POST', '/api/uploads/' + id + '/files');
    xhr.setRequestHeader('X-Eqnx', '1');
    xhr.upload.onprogress = (e) => onProgress(e.loaded / Math.max(1, e.total));
    xhr.onload = () => {
      let body = null;
      try { body = JSON.parse(xhr.responseText); } catch (e) { body = null; }
      xhr.status === 200 ? resolve(body) : reject(new ApiError(xhr.status, body));
    };
    xhr.onerror = () => reject(new ApiError(0, { error: 'offline' }));
    xhr.onabort = () => reject(new ApiError(-1, { error: 'cancelled' }));
    const form = new FormData();
    form.append('file', file, file.name);
    xhr.send(form);
  });
}

async function send() {
  put($('install-error'), '');
  const target = $('target').value;
  let batch;
  try {
    batch = await api('POST', '/api/uploads', { files: chosen.map((f) => ({ name: f.name, size: f.size })), target });
  } catch (e) {
    const b = e.body || {};
    put($('install-error'), b.error === 'no_space'
      ? t('no_space', { where: t(b.where === 'nand' ? 'target_nand' : 'target_sd'), need: size(b.need), free: size(b.free) })
      : b.error === 'name' ? t('bad_name', { name: b.name }) : problem(e));
    return;
  }
  sending = { id: batch.id, xhr: null };
  const files = chosen.slice();
  const progress = files.map(() => 0);
  drawChosen(progress);
  const started = Date.now();
  let sent = 0;
  try {
    for (let i = 0; i < files.length; i++) {
      await upload(batch.id, files[i], (p) => {
        progress[i] = p;
        drawChosen(progress);
        const seconds = (Date.now() - started) / 1000;
        const bytes = sent + p * files[i].size;
        put($('install-error'), '');
        put($('space'), t('sending', { n: i + 1, m: files.length }) + ' · ' + t('speed', { speed: size(bytes / Math.max(seconds, 0.1)) }));
      });
      sent += files[i].size;
    }
    await api('POST', '/api/uploads/' + batch.id + '/install', {});
    toast(t('sent'));
    chosen = [];
    put($('left-out'), '');
  } catch (e) {
    if (e.status !== -1) put($('install-error'), problem(e));
    try { await api('DELETE', '/api/uploads/' + batch.id); } catch (ignored) { /* already gone */ }
  }
  sending = null;
  put($('space'), '');
  drawChosen();
  loadSpace();
  pollQueue();
}

async function clearChosen() {
  if (sending) {
    if (sending.xhr) sending.xhr.abort();
    return;
  }
  chosen = [];
  put($('left-out'), '');
  drawChosen();
}

let polling = null;
async function pollQueue() {
  clearTimeout(polling);
  if (current !== 'install') return;
  try {
    const state = await api('GET', '/api/uploads');
    drawQueue(state.installs || []);
  } catch (e) { /* tried again below */ }
  polling = setTimeout(pollQueue, 1000);
}

function drawQueue(installs) {
  const names = { queued: 'queued', running: 'running', done: 'done', failed: 'failed', interrupted: 'interrupted' };
  $('queue').replaceChildren(...installs.map((i) => {
    let status = t(names[i.state] || i.state, { n: Math.min(i.packagesDone + 1, i.packages), m: i.packages, e: i.error || '' });
    if (i.state === 'done' && i.already) status = t('already');
    if (i.state === 'failed') status = t('failed', { e: i.error || '' });
    if (i.state === 'running' && i.waiting) status = t('waiting');
    else if (i.state === 'running' && i.bps) status += ' · ' + t('speed', { speed: size(i.bps) });
    const busy = i.state === 'queued' || i.state === 'running';
    return el('li', {},
      el('div', { class: 'line' }, el('span', {}, i.name), el('span', { class: 'muted' }, status)),
      busy && i.total ? el('progress', { max: i.total, value: i.done }) : null,
      // A failed or cut install from here is only cleaned up from here: the
      // console's Downloads room lists torrents.
      i.web && i.state !== 'done' ? el('button', { class: 'small', onclick: () => cancelInstall(i) }, t('cancel')) : null);
  }));
  if (!installs.length) $('queue').replaceChildren(el('li', { class: 'muted' }, t('queue_empty')));
}

async function cancelInstall(i) {
  if (!await ask(t('cancel_confirm', { name: i.name }))) return;
  try { await api('DELETE', '/api/uploads/' + i.id); } catch (e) { toast(problem(e)); }
}

// MARK: - Settings

let fields = [];
let changes = {};

async function loadSettings() {
  const state = $('settings-state');
  put(state, t('loading'));
  let data;
  try { data = await api('GET', '/api/settings'); } catch (e) { put(state, problem(e)); return; }
  put(state, '');
  fields = data.fields;
  changes = {};
  $('settings-save').disabled = true;
  const form = $('settings-form');
  form.replaceChildren(...data.groups.map((g) => {
    const mine = fields.filter((f) => f.group === g.id);
    if (!mine.length) return null;
    const later = mine.some((f) => !f.now);
    return el('fieldset', {}, el('legend', {}, g.title),
      later ? el('p', { class: 'muted' }, t('takes_later')) : null,
      ...mine.map(fieldRow));
  }).filter(Boolean));
}

function changed(f, value, row) {
  const same = f.kind === 'secret' ? value === '' : value === f.value;
  if (same) delete changes[f.key]; else changes[f.key] = value;
  row.classList.toggle('changed', !same);
  $('settings-save').disabled = !Object.keys(changes).length;
}

function fieldRow(f) {
  const id = 'f-' + f.key;
  const row = el('div', { class: 'field' });
  let input;
  if (f.kind === 'bool') {
    input = el('input', { type: 'checkbox', id });
    input.checked = f.value;
    input.addEventListener('change', () => changed(f, input.checked, row));
  } else if (f.kind === 'choice') {
    input = el('select', { id }, ...f.options.map((o) => el('option', { value: o.value }, o.label)));
    input.value = String(f.value);
    input.addEventListener('change', () => changed(f, Number(input.value), row));
  } else if (f.kind === 'int' && f.unit === 'port') {
    // A port is typed: no slider reaches one of 65535 values.
    input = el('input', { type: 'number', id, min: f.min, max: f.max, step: 1, inputmode: 'numeric' });
    input.value = f.value;
    input.addEventListener('input', () => {
      const n = Number(input.value);
      changed(f, input.value !== '' && Number.isInteger(n) ? n : null, row);
    });
  } else if (f.kind === 'int') {
    const kbps = f.unit === 'kbps';
    const step = kbps ? 500 : 1;
    const out = el('output', {});
    const show = (v) => { out.textContent = kbps ? (v / 1000).toFixed(1) + ' Mbps' : v + (f.unit || ''); };
    const range = el('input', { type: 'range', id, min: f.min, max: f.max, step });
    range.value = f.value;
    show(f.value);
    range.addEventListener('input', () => { show(Number(range.value)); changed(f, Number(range.value), row); });
    input = el('div', { class: 'range' }, range, out);
  } else {
    const secret = f.kind === 'secret';
    input = el('input', { type: secret ? 'password' : 'text', id, maxlength: f.max, autocomplete: 'off',
      placeholder: secret ? (f.set ? t('secret_set') : t('secret_unset')) : '' });
    if (!secret) input.value = f.value;
    input.addEventListener('input', () => changed(f, input.value, row));
  }
  row.append(el('label', { for: id }, f.title), input);
  if (f.info) row.append(el('div', { class: 'info' }, f.info));
  return row;
}

async function saveSettings() {
  const keys = Object.keys(changes);
  if (!keys.length) { toast(t('no_changes')); return; }
  const titles = keys.map((k) => fields.find((f) => f.key === k).title);
  if (!await ask(t('confirm_save'), titles)) return;
  try {
    const result = await api('PUT', '/api/settings', { values: changes, confirm: true });
    toast(result.next_stream ? t('saved_later') : t('saved'));
    loadSettings();
  } catch (e) {
    const field = e.body && e.body.field;
    const f = field && fields.find((x) => field.startsWith(x.key + ':'));
    toast(f ? t('invalid', { field: f.title }) : problem(e));
  }
}

// MARK: - Library

// The two addresses as the console has them: what Save compares with.
let library = null;
const libraryFields = { url: 'library-url', stats_url: 'library-stats-url', hide_few: 'library-hide-few' };
const libraryTitles = { url: 'library_url', stats_url: 'library_stats_url', hide_few: 'library_hide_few' };

// The limit goes as a number: what is not a whole one goes as typed, and the console refuses it.
function libraryValue(key) {
  const text = $(libraryFields[key]).value.trim();
  if (key !== 'hide_few') return text;
  return /^\d+$/.test(text) ? Number(text) : text;
}

function libraryChanges() {
  const out = {};
  if (!library) return out;
  for (const key of Object.keys(libraryFields)) {
    const value = libraryValue(key);
    $(libraryFields[key]).closest('.field').classList.toggle('changed', value !== library[key]);
    if (value !== library[key]) out[key] = value;
  }
  return out;
}

async function loadLibrary() {
  const state = $('library-state');
  put(state, t('loading'));
  $('library-save').disabled = true;
  try { library = await api('GET', '/api/library'); } catch (e) { library = null; put(state, problem(e)); return; }
  put(state, '');
  for (const [key, id] of Object.entries(libraryFields)) {
    $(id).value = library[key];
    if (key !== 'hide_few') $(id).maxLength = library.max;
  }
  $('library-hide-few').max = library.hide_few_max;
  libraryChanges();
  loadLibraryFiles();
}

async function saveLibrary(event) {
  event.preventDefault();
  const changes = libraryChanges();
  const keys = Object.keys(changes);
  if (!keys.length) { toast(t('no_changes')); return; }
  if (!await ask(t('confirm_save'), keys.map((k) => t(libraryTitles[k])))) return;
  put($('library-state'), '');
  try {
    await api('PUT', '/api/library', { values: changes, confirm: true });
    toast(t('saved'));
    loadLibrary();
  } catch (e) {
    const field = e.body && e.body.field;
    put($('library-state'), libraryTitles[field] ? t('invalid', { field: t(libraryTitles[field]) }) : problem(e));
  }
}

// MARK: - File sources

// The sources as the console keeps them: the addresses without user and password.
async function loadLibraryFiles() {
  put($('library-files-state'), '');
  try { renderLibraryFiles(await api('GET', '/api/library/files')); } catch (e) { put($('library-files-state'), libraryFilesProblem(e)); }
}

function renderLibraryFiles(data) {
  const list = $('library-files');
  if (!data.sources.length) { put(list, t('library_files_empty')); return; }
  list.replaceChildren(...data.sources.map((s) => {
    const remove = el('button', { type: 'button', class: 'danger' }, t('library_files_remove'));
    remove.addEventListener('click', () => removeLibraryFile(s.id, s.address));
    return el('div', { class: 'row' }, el('span', {}, s.address), remove);
  }));
}

async function addLibraryFile(event) {
  event.preventDefault();
  const input = $('library-files-url');
  const url = input.value.trim();
  if (!url) return;
  if (!await ask(t('library_files_confirm_add'), [])) return;
  put($('library-files-state'), '');
  try {
    renderLibraryFiles(await api('POST', '/api/library/files', { add: url, confirm: true }));
    input.value = '';
    toast(t('saved'));
  } catch (e) {
    put($('library-files-state'), libraryFilesProblem(e));
  }
}

async function removeLibraryFile(id, address) {
  if (!await ask(t('library_files_confirm_remove'), [address])) return;
  put($('library-files-state'), '');
  try {
    renderLibraryFiles(await api('POST', '/api/library/files', { remove: id, confirm: true }));
    toast(t('saved'));
  } catch (e) {
    put($('library-files-state'), libraryFilesProblem(e));
    if (e.body && e.body.error === 'not_found') loadLibraryFiles();
  }
}

function libraryFilesProblem(e) {
  const error = e.body && e.body.error;
  if (error === 'limit') return t('library_files_limit');
  if (error === 'duplicate') return t('library_files_duplicate');
  if (error === 'not_found') return t('library_files_gone');
  if (error === 'invalid' && e.body.field === 'add') return t('invalid', { field: t('library_files_url') });
  return problem(e);
}

// MARK: - Start

async function boot() {
  try { words = await (await fetch('/api/strings')).json(); } catch (e) { words = {}; }
  if (words.locale) document.documentElement.lang = words.locale;
  for (const node of document.querySelectorAll('[data-t]')) put(node, t(node.dataset.t));
  $('target').options[0].textContent = t('target_sd');
  $('target').options[1].textContent = t('target_nand');

  $('login-form').addEventListener('submit', login);
  for (const b of document.querySelectorAll('#tabs [data-tab]')) b.addEventListener('click', () => show(b.dataset.tab));
  $('logout').addEventListener('click', async () => { try { await api('POST', '/api/logout'); } catch (e) { /* gone anyway */ } showLogin(); });
  $('games-refresh').addEventListener('click', loadGames);
  $('saves-all').addEventListener('click', backupAll);
  $('settings-save').addEventListener('click', saveSettings);
  $('library-form').addEventListener('submit', saveLibrary);
  $('library-files-add').addEventListener('submit', addLibraryFile);
  for (const id of Object.values(libraryFields)) $(id).addEventListener('input', () => { $('library-save').disabled = !Object.keys(libraryChanges()).length; });
  $('send').addEventListener('click', send);
  $('clear').addEventListener('click', clearChosen);
  $('files').addEventListener('change', (e) => { choose(e.target.files); e.target.value = ''; });
  const drop = $('drop');
  drop.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === ' ') $('files').click(); });
  for (const name of ['dragenter', 'dragover']) drop.addEventListener(name, (e) => { e.preventDefault(); drop.classList.add('over'); });
  for (const name of ['dragleave', 'drop']) drop.addEventListener(name, () => drop.classList.remove('over'));
  drop.addEventListener('drop', (e) => { e.preventDefault(); choose(e.dataTransfer.files); });
  window.addEventListener('beforeunload', (e) => { if (sending) { e.preventDefault(); e.returnValue = ''; } });

  try {
    const hello = await api('GET', '/api/hello');
    put($('version'), hello.about && hello.about.version ? 'v' + hello.about.version : '');
    if (hello.paired) start(); else showLogin();
  } catch (e) { showLogin(problem(e)); }
}

boot();
