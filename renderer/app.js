/* SharkProxy renderer */
'use strict';

const $ = (s) => document.querySelector(s);
const $$ = (s) => document.querySelectorAll(s);

const ONLINE_WINDOW_MS = 2 * 60 * 1000; /* health older than 2 min = offline , edit this on your own*/

const state = {
  settings: null,
  compiler: null,
  outPath: '',
  clients: [],
  building: false,
  pendingClient: null,
  proxyCreds: loadCreds()
};


function loadCreds() {
  try { return JSON.parse(localStorage.getItem('shark_proxy_creds')) || {}; }
  catch { return {}; }
}

function saveCreds() {
  try { localStorage.setItem('shark_proxy_creds', JSON.stringify(state.proxyCreds)); } catch {}
}

/* ------------------------------- helpers ------------------------------- */

function configured() {
  return !!(state.settings && state.settings.supabaseUrl && state.settings.supabaseKey);
}

function toast(msg, kind = 'ok') {
  const el = $('#toast');
  el.textContent = msg;
  el.className = `toast show ${kind}`;
  clearTimeout(toast._t);
  toast._t = setTimeout(() => { el.className = 'toast'; }, 3200);
}

function setConn(stateName, text) {
  const pill = $('#connPill');
  pill.dataset.state = stateName;
  $('#connText').textContent = text;
}

function esc(s) {
  return String(s ?? '').replace(/[&<>"']/g, (c) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
  }[c]));
}

function isOnline(lastSeen) {
  if (!lastSeen) return false;
  const t = Date.parse(lastSeen);
  if (Number.isNaN(t)) return false;
  return Date.now() - t <= ONLINE_WINDOW_MS;
}

function relTime(ts) {
  const t = Date.parse(ts);
  if (Number.isNaN(t)) return '-';
  const diff = Date.now() - t;
  const abs = Math.abs(diff);
  const mins = Math.floor(abs / 60000);
  let label;
  if (abs < 60000) label = 'just now';
  else if (mins < 60) label = `${mins} min ago`;
  else if (mins < 1440) label = `${Math.floor(mins / 60)} h ago`;
  else label = `${Math.floor(mins / 1440)} d ago`;
  return diff >= 0 ? label : `in ${label}`;
}

function absTime(ts) {
  const t = Date.parse(ts);
  if (Number.isNaN(t)) return '';
  return new Date(t).toLocaleString();
}

function keyRole(key) {
  try {
    let payload = String(key).split('.')[1];
    if (!payload) return null;
    payload = payload.replace(/-/g, '+').replace(/_/g, '/');
    while (payload.length % 4) payload += '=';
    const json = JSON.parse(atob(payload));
    return json.role || null;
  } catch {
    return null;
  }
}

function hintFor(message) {
  const m = String(message || '');
  if (m.includes('403') && m.includes('permission denied'))
    return '403 permission denied: run the SQL in the "Database schema" panel below in the Supabase SQL Editor (it adds GRANTs + RLS policies), then Test again - or use the service_role key.';
  if (m.includes('404') || m.includes('does not exist'))
    return 'Tables do not exist: run the SQL in the "Database schema" panel in the Supabase SQL Editor.';
  if (m.includes('401') || m.includes('invalid') || m.includes('JWT'))
    return 'API key rejected - copy it again from Project Settings -> API.';
  if (m.includes('Failed to fetch') || m.includes('NetworkError'))
    return 'Network/CORS error - check the Project URL (must start with https://).';
  return m;
}


async function sb(method, pathQuery, body) {
  const base = state.settings.supabaseUrl.replace(/\/+$/, '');
  const headers = {
    apikey: state.settings.supabaseKey,
    Authorization: `Bearer ${state.settings.supabaseKey}`
  };
  if (method !== 'GET') {
    headers['Content-Type'] = 'application/json';
    headers.Prefer = 'return=representation';
  }
  const res = await fetch(base + pathQuery, {
    method,
    headers,
    body: body !== undefined ? JSON.stringify(body) : undefined
  });
  const text = await res.text();
  if (!res.ok) {
    let detail = text;
    try { detail = JSON.parse(text).message || text; } catch { /* plain */ }
    throw new Error(`HTTP ${res.status}: ${String(detail).slice(0, 220)}`);
  }
  try { return text ? JSON.parse(text) : null; } catch { return text; }
}

/* -------------------------------- tabs -------------------------------- */

function switchTab(name) {
  $$('.tab').forEach((t) => t.classList.toggle('active', t.dataset.tab === name));
  $$('.page').forEach((p) => p.classList.toggle('active', p.id === `page-${name}`));
  if (name === 'clients') refreshClients();
}

/* ------------------------------- clients ------------------------------- */

async function refreshClients() {
  if (!configured()) {
    $('#clientsBody').innerHTML = '<tr><td colspan="8" class="empty">Open Settings and enter your Supabase credentials.</td></tr>';
    return;
  }
  try {
    const rows = await sb('GET', '/rest/v1/clients?select=*&order=last_seen.desc');
    state.clients = Array.isArray(rows) ? rows : [];

    /* pull the latest start_proxy payload per client so we can show the
       full ip:port:user:pass string even after a panel restart */
    try {
      const cmds = await sb('GET', '/rest/v1/commands?select=client_id,payload&command=eq.start_proxy&order=id.desc&limit=100');
      const fresh = {};
      (Array.isArray(cmds) ? cmds : []).forEach((cmd) => {
        if (!fresh[cmd.client_id] && cmd.payload && cmd.payload.user)
          fresh[cmd.client_id] = { user: cmd.payload.user, pass: cmd.payload.pass };
      });
      state.proxyCreds = { ...state.proxyCreds, ...fresh };
      saveCreds();
    } catch { /* commands table optional - keep localStorage creds */ }

    renderClients();
    setConn('ok', 'Connected');
  } catch (e) {
    setConn('err', 'Connection error');
    const h = hintFor(e.message);
    const extra = h !== e.message ? `<div class="sub mt6">${esc(h)}</div>` : '';
    $('#clientsBody').innerHTML =
      `<tr><td colspan="8" class="empty">Supabase error: ${esc(e.message)}${extra}</td></tr>`;
  }
}

function renderClients() {
  const rows = state.clients;
  let online = 0, offline = 0, proxies = 0;

  const body = $('#clientsBody');
  if (!rows.length) {
    body.innerHTML = '<tr><td colspan="8" class="empty">No clients yet - run a built client.exe on a machine and it will appear here.</td></tr>';
  } else {
    body.innerHTML = rows.map((c) => {
      const on = isOnline(c.last_seen);
      on ? online++ : offline++;
      if (c.proxy_running) proxies++;

      const status = on
        ? '<span class="badge online">Online</span>'
        : '<span class="badge offline">Offline</span>';

      const creds = state.proxyCreds[c.id];
      const full = (c.proxy_running && c.ip && c.proxy_port)
        ? `${c.ip}:${c.proxy_port}:${creds ? creds.user : '?'}:${creds ? creds.pass : '?'}`
        : '';
      const proxy = c.proxy_running
        ? `<span class="proxystr" data-act="copy" data-full="${esc(full)}" title="Click to copy">${esc(full)}</span>`
        : '<span class="badge stopped">stopped</span>';
      const actions = on
        ? (c.proxy_running
            ? `<button class="btn danger" data-act="stop" data-id="${esc(c.id)}">Stop</button>`
            : `<button class="btn primary" data-act="start" data-id="${esc(c.id)}">Start</button>`)
        : '<button class="btn" disabled>Start</button>';

      return `<tr>
        <td><span class="host">${esc(c.hostname || 'unknown')}<span class="id">${esc(c.id)}</span></span></td>
        <td>${esc(c.username || '-')}</td>
        <td><span class="ip">${esc(c.ip || '-')}</span></td>
        <td>${esc(c.os || '-')}</td>
        <td><span class="time" title="${esc(absTime(c.last_seen))}">${esc(relTime(c.last_seen))}</span></td>
        <td>${status}</td>
        <td>${proxy}</td>
        <td class="right">${actions}</td>
      </tr>`;
    }).join('');
  }

  $('#statTotal').textContent = rows.length;
  $('#statOnline').textContent = online;
  $('#statOffline').textContent = offline;
  $('#statProxies').textContent = proxies;
  $('#lastRefresh').textContent = `updated ${new Date().toLocaleTimeString()}`;
}

function openStartModal(clientId) {
  const c = state.clients.find((x) => x.id === clientId);
  if (!c) return;
  state.pendingClient = c;
  $('#modalHost').textContent = `on ${c.hostname || c.ip || ''}`;
  $('#mPort').value = state.settings.proxyPort || 8888;
  $('#mUser').value = state.settings.proxyUser || 'shark';
  $('#mPass').value = state.settings.proxyPass || '';
  $('#modal').classList.remove('hidden');
  $('#mPass').focus();
}

function closeStartModal() {
  $('#modal').classList.add('hidden');
  state.pendingClient = null;
}

async function sendStart() {
  const c = state.pendingClient;
  if (!c) return;
  const port = parseInt($('#mPort').value, 10);
  const user = $('#mUser').value.trim();
  const pass = $('#mPass').value;
  if (!port || port < 1 || port > 65535) return toast('Invalid port', 'err');
  if (!user || !pass) return toast('User and password required', 'err');

  try {
    await sb('POST', '/rest/v1/commands', {
      client_id: c.id,
      command: 'start_proxy',
      payload: { port, user, pass }
    });
    state.proxyCreds[c.id] = { user, pass };
    saveCreds();
    closeStartModal();
    toast(`Start command sent to ${c.hostname || c.id}`);
  } catch (e) {
    toast(e.message, 'err');
  }
}

async function sendStop(clientId) {
  try {
    await sb('POST', '/rest/v1/commands', {
      client_id: clientId,
      command: 'stop_proxy',
      payload: {}
    });
    toast('Stop command sent');
  } catch (e) {
    toast(e.message, 'err');
  }
}

/* ------------------------------- builder ------------------------------- */

function appendLog(line) {
  const el = $('#buildLog');
  el.textContent += line + '\n';
  el.scrollTop = el.scrollHeight;
}

async function detectCompiler() {
  $('#compilerPath').textContent = 'detecting...';
  try {
    state.compiler = await shark.detectCompiler();
    if (state.compiler) {
      $('#compilerPath').textContent = state.compiler.path;
      $('#compilerVersion').textContent = state.compiler.version;
    } else {
      $('#compilerPath').textContent = 'gcc not found';
      $('#compilerVersion').textContent = 'Install MinGW-w64 (e.g. "winget install BrechtSanders.WinLibs.POSIX.UCRT" or MSYS2 mingw-w64).';
    }
  } catch (e) {
    $('#compilerPath').textContent = 'detect failed';
    $('#compilerVersion').textContent = e.message;
  }
}

async function doBuild() {
  if (state.building) return;
  if (!configured()) { switchTab('settings'); return toast('Save Supabase settings first', 'err'); }
  if (!state.compiler) { await detectCompiler(); if (!state.compiler) return toast('gcc not found', 'err'); }
  if (!state.outPath) { const p = await shark.pickOutput(); if (!p) return; state.outPath = p; $('#outPath').value = p; }

  state.building = true;
  $('#btnBuild').disabled = true;
  $('#btnBuild').textContent = 'Building...';
  $('#buildLog').textContent = '';

  try {
    const r = await shark.build({ outPath: state.outPath, compiler: state.compiler.path });
    if (r.ok) {
      $('#btnOpenFolder').disabled = false;
      $('#btnOpenFolder').onclick = () => shark.openFolder(r.outPath);
      toast('Build OK - client.exe ready');
    } else {
      toast(r.error || 'Build failed', 'err');
    }
  } catch (e) {
    appendLog(String(e));
    toast(e.message, 'err');
  } finally {
    state.building = false;
    $('#btnBuild').disabled = false;
    $('#btnBuild').innerHTML = '&#9889; Build client.exe';
  }
}

/* ------------------------------- settings ------------------------------ */

function fillSettingsForm() {
  const s = state.settings;
  $('#setUrl').value = s.supabaseUrl || '';
  $('#setKey').value = s.supabaseKey || '';
  $('#setPort').value = s.proxyPort || 8888;
  $('#setUser').value = s.proxyUser || 'shark';
  $('#setPass').value = s.proxyPass || '';
  updateKeyRole();
}

async function saveSettings() {
  const settings = {
    supabaseUrl: $('#setUrl').value.trim().replace(/\/+$/, ''),
    supabaseKey: $('#setKey').value.trim(),
    proxyPort: parseInt($('#setPort').value, 10) || 8888,
    proxyUser: $('#setUser').value.trim() || 'shark',
    proxyPass: $('#setPass').value
  };
  state.settings = await shark.saveSettings(settings);
  fillSettingsForm();

  if (configured()) {
    try {
      await sb('GET', '/rest/v1/clients?select=id&limit=1');
      setConn('ok', 'Connected');
      toast('Settings saved - connection OK');
    } catch (e) {
      setConn('err', 'Connection error');
      toast(hintFor(e.message), 'err');
    }
    refreshClients();
  } else {
    setConn('off', 'Not configured');
    toast('Settings saved');
  }
}

async function testConnection() {
  const keep = state.settings;
  state.settings = {
    ...keep,
    supabaseUrl: $('#setUrl').value.trim().replace(/\/+$/, ''),
    supabaseKey: $('#setKey').value.trim()
  };
  try {
    if (!configured()) throw new Error('URL / key empty');
    await sb('GET', '/rest/v1/clients?select=id&limit=1');
    setConn('ok', 'Connected');
    const role = keyRole(state.settings.supabaseKey);
    toast(role ? `Connection OK (key role: ${role})` : 'Connection OK');
  } catch (e) {
    setConn('err', 'Connection error');
    toast(hintFor(e.message), 'err');
  } finally {
    state.settings = keep;
  }
}

function updateKeyRole() {
  const role = keyRole($('#setKey').value.trim());
  const el = $('#keyRole');
  if (!role) {
    el.textContent = $('#setKey').value.trim()
      ? 'key format: publishable/secret (role hidden)'
      : '';
    return;
  }
  el.textContent = `key role: ${role}` + (role === 'service_role'
    ? ' - bypasses RLS, keep it out of shared exes when you can'
    : '');
}

function genPassword() {
  const chars = 'ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz23456789!@#$%';
  let out = '';
  const buf = new Uint32Array(18);
  crypto.getRandomValues(buf);
  for (let i = 0; i < 18; i++) out += chars[buf[i] % chars.length];
  $('#setPass').value = out;
}

/* --------------------------------- init -------------------------------- */

async function init() {
  shark.onBuildLog((line) => appendLog(line));

  $$('.tab').forEach((t) => t.addEventListener('click', () => switchTab(t.dataset.tab)));
  $('#btnRefresh').addEventListener('click', refreshClients);
  $('#btnBuild').addEventListener('click', doBuild);
  $('#btnDetect').addEventListener('click', detectCompiler);
  $('#btnPick').addEventListener('click', async () => {
    const p = await shark.pickOutput();
    if (p) { state.outPath = p; $('#outPath').value = p; }
  });
  $('#btnSaveSettings').addEventListener('click', saveSettings);
  $('#btnTest').addEventListener('click', testConnection);
  $('#setKey').addEventListener('input', updateKeyRole);
  $('#btnGenPass').addEventListener('click', genPassword);
  $('#mCancel').addEventListener('click', closeStartModal);
  $('#mStart').addEventListener('click', sendStart);
  $('#modal').addEventListener('click', (e) => { if (e.target === $('#modal')) closeStartModal(); });

  $('#btnCopySchema').addEventListener('click', async () => {
    try {
      await navigator.clipboard.writeText($('#schemaSql').textContent);
      toast('SQL copied');
    } catch {
      toast('Copy failed - select the text manually', 'err');
    }
  });

  $('#clientsBody').addEventListener('click', async (e) => {
    const el = e.target.closest('[data-act]');
    if (!el) return;
    if (el.dataset.act === 'copy') {
      try {
        await navigator.clipboard.writeText(el.dataset.full);
        toast(`Copied ${el.dataset.full}`);
      } catch (err) {
        toast('Clipboard blocked: ' + err.message, 'err');
      }
      return;
    }
    if (el.dataset.act === 'start') openStartModal(el.dataset.id);
    if (el.dataset.act === 'stop') sendStop(el.dataset.id);
  });

  document.addEventListener('keydown', (e) => {
    if (e.key === 'Escape') closeStartModal();
    if (e.key === 'Enter' && !$('#modal').classList.contains('hidden') && e.target.closest('.modal')) sendStart();
  });

  state.settings = await shark.getSettings();
  fillSettingsForm();

  try {
    $('#schemaSql').textContent = await shark.getSchema();
  } catch {
    $('#schemaSql').textContent = '-- schema unavailable';
  }

  await detectCompiler();

  if (configured()) {
    setConn('ok', 'Connected');
    await refreshClients();
    setInterval(refreshClients, 15000);
    setInterval(() => { if ($('#page-clients').classList.contains('active')) renderClients(); }, 30000);
    switchTab('clients');
  } else {
    setConn('off', 'Not configured');
    $('#clientsBody').innerHTML = '<tr><td colspan="8" class="empty">Open Settings and enter your Supabase URL + key.</td></tr>';
    switchTab('settings');
  }
}

init().catch((e) => {
  console.error(e);
  toast(`Init failed: ${e.message}`, 'err');
});
