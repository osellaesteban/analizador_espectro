#!/usr/bin/env node
/*
 * Servidor simulado de la API del analizador espectral (ver docs/ARQUITECTURA.md, sección 7).
 * Sirve components/web_server/www/ y simula sensores, LED, calibración, mediciones, config y Wi-Fi.
 * Uso:  node tools/mock_server.js [puerto]      (por defecto 8080)
 * Sin dependencias externas.
 */
'use strict';
const http = require('http');
const fs = require('fs');
const path = require('path');
const url = require('url');

const PORT = Number(process.argv[2]) || Number(process.env.PORT) || 8080;
const WWW = path.join(__dirname, '..', 'components', 'web_server', 'www');
const T0 = Date.now();
const TYPES = { html: 'text/html; charset=utf-8', js: 'application/javascript; charset=utf-8', css: 'text/css; charset=utf-8' };

// ---------------------------------------------------------------- configuración
const SEQ_DEF = [['Oscuro', 0, 0, 0], ['R', 100, 0, 0], ['G', 0, 100, 0], ['B', 0, 0, 100], ['Blanco', 100, 100, 100]];
function defaults() {
  const c = {
    'led.pin_r': 1, 'led.pin_g': 2, 'led.pin_b': 3, 'led.common_anode': 1, 'led.freq_hz': 20000, 'led.max_pct': 100,
    'sensor.as7341.role': 'f90', 'sensor.as7343.role': 't180',
    'sensor.as7341.mux': 1, 'sensor.as7343.mux': 0,
    'sensor.as7341.gain': 5, 'sensor.as7343.gain': 5,
    'sensor.as7341.atime': 29, 'sensor.as7343.atime': 29,
    'sensor.as7341.astep': 599, 'sensor.as7343.astep': 599,
    'meas.settle_ms': 300, 'meas.avg': 3, 'meas.discard': 1,
    'seq.n': 5, 'ap.ssid': 'ESPECTRO-AB12', 'ap.pass': 'espectro123', 'net.hostname': 'espectro',
  };
  for (let i = 0; i < 6; i++) {
    const s = SEQ_DEF[i] || ['Paso ' + (i + 1), 0, 0, 0];
    c[`seq.${i}.name`] = s[0]; c[`seq.${i}.r`] = s[1]; c[`seq.${i}.g`] = s[2]; c[`seq.${i}.b`] = s[3];
  }
  return c;
}
let cfg = defaults();
const RANGES = {
  'led.pin_r': [-1, 23], 'led.pin_g': [-1, 23], 'led.pin_b': [-1, 23], 'led.common_anode': [0, 1],
  'led.freq_hz': [1000, 39000], 'led.max_pct': [1, 100],
  'sensor.as7341.mux': [0, 7], 'sensor.as7343.mux': [0, 7],
  'sensor.as7341.gain': [0, 10], 'sensor.as7343.gain': [0, 12],
  'sensor.as7341.atime': [0, 255], 'sensor.as7343.atime': [0, 255],
  'sensor.as7341.astep': [0, 65534], 'sensor.as7343.astep': [0, 65534],
  'meas.settle_ms': [0, 5000], 'meas.avg': [1, 16], 'meas.discard': [0, 3], 'seq.n': [1, 6],
};
const BAD_PINS = [6, 7, 12, 13, 16, 17];
const clamp = (v, a, b) => Math.min(b, Math.max(a, v));
const tint = (id) => (cfg[`sensor.${id}.atime`] + 1) * (cfg[`sensor.${id}.astep`] + 1) * 2.78e-3;

function warnings() {
  const w = [];
  for (const id of ['as7341', 'as7343']) {
    if (cfg['led.freq_hz'] * tint(id) / 1000 < 100) w.push(`PWM: f·tint < 100 en ${id.toUpperCase()} (rizado > 1 %)`);
  }
  const used = ['r', 'g', 'b'].map((k) => cfg['led.pin_' + k]).filter((p) => p >= 0);
  if (new Set(used).size !== used.length) w.push('Hay pines de LED repetidos');
  return w;
}
function cfgOut() { return Object.assign({}, cfg, { warnings: warnings() }); }

let blankStale = false;
function applyConfig(body) {
  const rejected = [];
  let invalidate = false;
  for (const [k, v] of Object.entries(body)) {
    if (!(k in cfg)) continue;
    let nv = v;
    if (k in RANGES) {
      nv = Math.round(Number(v));
      if (!Number.isFinite(nv)) continue;
      nv = clamp(nv, RANGES[k][0], RANGES[k][1]);
      if (/^led\.pin_/.test(k) && BAD_PINS.includes(nv)) { rejected.push(k); continue; }
    } else if (/\.role$/.test(k)) {
      if (!['none', 't180', 'f90'].includes(v)) continue;
    } else if (/^seq\.\d\.[rgb]$/.test(k)) {
      nv = clamp(Math.round(Number(v)), 0, 100);
    } else if (/^seq\.\d\.name$/.test(k)) {
      nv = String(v).slice(0, 11);
    } else if (k === 'ap.pass') {
      if (String(v).length < 8) continue;
    } else nv = String(v).slice(0, 32);
    if (cfg[k] !== nv && /^(sensor\.|meas\.|seq\.)/.test(k)) invalidate = true;
    cfg[k] = nv;
  }
  if (invalidate && blank) blankStale = true;
  return rejected;
}

// ---------------------------------------------------------------- sensores simulados
const WL = {
  as7341: [415, 445, 480, 515, 555, 590, 630, 680, null, 910],
  as7343: [405, 425, 450, 475, 515, 550, 555, 600, 640, 690, 745, 855, null, null],
};
const TYPE = { as7341: 'AS7341', as7343: 'AS7343' };
const gauss = (x, m, s) => Math.exp(-0.5 * ((x - m) / s) ** 2);
// Respuesta espectral del LED RGB
function ledSpec(wl, led) {
  return (led.r / 100) * 1.0 * gauss(wl, 632, 14) + (led.g / 100) * 0.9 * gauss(wl, 525, 18) + (led.b / 100) * 0.8 * gauss(wl, 460, 12);
}
// Muestra ficticia: absorbe fuerte en verde-amarillo (colorante) y fluoresce en 590-620 nm excitada por azul/verde
const absorb = (wl) => 1.1 * gauss(wl, 530, 28) + 0.25 * gauss(wl, 440, 25);
function simulate(id, led, mode) {
  const sc = Math.pow(2, cfg[`sensor.${id}.gain`]) / 2 * (tint(id) / 50) * 2600; // factor de cuentas
  const wls = WL[id];
  const out = wls.map((wl) => {
    let v;
    if (wl === null) v = null;
    else if (mode === 'blank') v = ledSpec(wl, led) + 0.01;
    else if (mode === 't180') v = ledSpec(wl, led) * Math.pow(10, -absorb(wl)) + 0.01;
    else if (mode === 'f90b') v = 0.012 * ledSpec(wl, led) + 0.003; // fondo a 90°: solo dispersión
    else { // f90: luz dispersada débil + fluorescencia
      const exc = (led.b / 100) * 0.6 + (led.g / 100) * 0.5;
      v = 0.012 * ledSpec(wl, led) + exc * 0.25 * gauss(wl, 600, 28) + 0.003;
    }
    return v;
  });
  const sum = out.reduce((a, b) => a + (b || 0), 0);
  const raw = out.map((v) => {
    const x = v === null ? sum * 0.45 : v;
    const noise = 1 + (Math.random() - 0.5) * 0.02;
    return clamp(Math.round(x * sc * noise + Math.random() * 3), 0, 65535);
  });
  return raw;
}
// modo según rol
const roleMode = (id, sampleMode) => {
  const f90 = cfg[`sensor.${id}.role`] === 'f90';
  return f90 ? (sampleMode ? 'f90' : 'f90b') : (sampleMode ? 't180' : 'blank');
};
function readAll(led, sampleMode) {
  const o = {};
  for (const id of ['as7343', 'as7341']) o[id] = simulate(id, led, roleMode(id, sampleMode));
  return o;
}

// ---------------------------------------------------------------- estado
let led = { r: 0, g: 0, b: 0 };
let task = null; // {kind,start,steps,name,note,ts,data,cancel}
let state = 'idle', phase = '', progress = { step: 0, of: 0, pct: 0 }, lastError = '';
let blank = null; // estudio de fondo
let studies = [];
let nextId = 1;
let lastResult = null;

function sensorsInfo() {
  return ['as7343', 'as7341'].map((id) => ({
    id, type: TYPE[id], role: cfg[`sensor.${id}.role`], ok: true, channels: WL[id].length,
  }));
}
function seqSteps() {
  const n = cfg['seq.n'], a = [];
  for (let i = 0; i < n; i++) a.push({ name: cfg[`seq.${i}.name`], r: cfg[`seq.${i}.r`], g: cfg[`seq.${i}.g`], b: cfg[`seq.${i}.b`] });
  return a;
}
function cfgSnapshot() {
  return {
    avg: cfg['meas.avg'], settle_ms: cfg['meas.settle_ms'], discard: cfg['meas.discard'], led_freq_hz: cfg['led.freq_hz'],
    sensors: ['as7343', 'as7341'].map((id) => ({
      id, type: TYPE[id], role: cfg[`sensor.${id}.role`], gain: cfg[`sensor.${id}.gain`],
      atime: cfg[`sensor.${id}.atime`], astep: cfg[`sensor.${id}.astep`], tint_ms: Math.round(tint(id) * 100) / 100,
    })),
  };
}

const STEP_MS = 700;
function startTask(kind, body) {
  const steps = seqSteps();
  task = { kind, steps, start: Date.now(), name: body.name || '', note: body.note || '', ts: body.ts || Date.now(), samples: [], cancel: false };
  state = kind === 'blank' ? 'blank' : 'measuring';
  lastError = '';
  progress = { step: 0, of: steps.length, pct: 0 };
}
function tickTask() {
  if (!task) return;
  const el = Date.now() - task.start;
  const n = task.steps.length;
  const idx = Math.min(n, Math.floor(el / STEP_MS));
  while (task.samples.length < idx) {
    const s = task.steps[task.samples.length];
    task.samples.push(readAll({ r: s.r, g: s.g, b: s.b }, task.kind === 'measure'));
  }
  if (idx >= n) { finishTask(); return; }
  const within = (el % STEP_MS) / STEP_MS;
  const s = task.steps[idx];
  led = { r: s.r, g: s.g, b: s.b };
  phase = within < 0.4 ? `Estabilizando LED «${s.name}»` : `Midiendo «${s.name}»`;
  progress = { step: idx + 1, of: n, pct: Math.round(((idx + within) / n) * 100) };
}
function finishTask() {
  const t = task;
  led = { r: 0, g: 0, b: 0 };
  task = null; phase = ''; state = 'idle'; progress = { step: 0, of: 0, pct: 0 };
  if (t.cancel) return;
  if (t.kind === 'blank') {
    blank = { ts: t.ts, steps: t.steps.map((s, i) => ({ name: s.name, r: s.r, g: s.g, b: s.b, sample: t.samples[i] })), cfg: cfgSnapshot() };
    blankStale = false;
  } else {
    const st = {
      id: nextId++, name: t.name || 'Estudio', note: t.note, ts: t.ts, cfg: cfgSnapshot(),
      steps: t.steps.map((s, i) => ({ name: s.name, r: s.r, g: s.g, b: s.b, blank: blank.steps[i] ? blank.steps[i].sample : null, sample: t.samples[i] })),
    };
    studies.push(st);
    if (studies.length > 10) studies.shift();
    lastResult = st;
  }
}

// ---------------------------------------------------------------- Wi-Fi
let wifi = { mode: 'sta', connected: true, ssid: 'MiCelular', ip: '192.168.43.5', rssi: -58, saved: [{ ssid: 'MiCelular', pass: 'x', last: true }, { ssid: 'Oficina', pass: 'y', last: false }] };
const SCAN = [{ ssid: 'MiCelular', rssi: -52, secure: true }, { ssid: 'Oficina', rssi: -71, secure: true }, { ssid: 'Cafe_Libre', rssi: -80, secure: false }, { ssid: 'DIRECT-TV-2G', rssi: -88, secure: true }];
let pendingConnect = null;
function wifiOut() {
  return { mode: wifi.mode, connected: wifi.connected, ssid: wifi.connected ? wifi.ssid : '', ip: wifi.connected ? wifi.ip : '', rssi: wifi.connected ? wifi.rssi : 0,
    ap: { ssid: cfg['ap.ssid'], ip: '192.168.4.1', clients: wifi.mode === 'sta' ? 0 : 1 },
    saved: wifi.saved.map((n) => ({ ssid: n.ssid, last: !!n.last })) };
}
function connectTo(ssid) {
  wifi.connected = false;
  clearTimeout(pendingConnect);
  pendingConnect = setTimeout(() => {
    wifi.connected = true; wifi.mode = 'sta'; wifi.ssid = ssid; wifi.ip = '192.168.43.' + (5 + Math.floor(Math.random() * 40));
    wifi.saved.forEach((n) => { n.last = n.ssid === ssid; });
  }, 2500);
}

// ---------------------------------------------------------------- HTTP
function send(res, code, obj) {
  const b = JSON.stringify(obj);
  res.writeHead(code, { 'Content-Type': 'application/json; charset=utf-8', 'Cache-Control': 'no-store' });
  res.end(b);
}
const err = (res, code, error, msg) => send(res, code, { ok: false, error, msg });
function readBody(req) {
  return new Promise((resolve) => {
    let d = '';
    req.on('data', (c) => { d += c; if (d.length > 8192) req.destroy(); });
    req.on('end', () => { try { resolve(d ? JSON.parse(d) : {}); } catch (e) { resolve(null); } });
  });
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function api(req, res, u) {
  const p = u.pathname, m = req.method;
  tickTask();
  if (p === '/api/status' && m === 'GET') {
    return send(res, 200, {
      fw: '1.0.0-mock', uptime_s: Math.floor((Date.now() - T0) / 1000), heap: 182340 - Math.floor(Math.random() * 400),
      wifi: { mode: wifi.mode, ssid: wifi.connected ? wifi.ssid : '', ip: wifi.connected ? wifi.ip : '', rssi: wifi.connected ? wifi.rssi : 0, ap_ssid: cfg['ap.ssid'] },
      state, phase, progress, error: lastError, sensors: sensorsInfo(), led,
      blank: { valid: !!blank, stale: !!blank && blankStale, ts: blank ? blank.ts : 0 }, studies: studies.length,
    });
  }
  if (p === '/api/live' && m === 'GET') {
    if (task) return err(res, 409, 'busy', 'Hay una tarea en curso');
    await sleep(350);
    const r = readAll(led, true);
    return send(res, 200, { sensors: ['as7343', 'as7341'].map((id) => ({ id, role: cfg[`sensor.${id}.role`], raw: r[id] })) });
  }
  if (p === '/api/led' && m === 'POST') {
    if (task) return err(res, 409, 'busy', 'Hay una tarea en curso');
    const b = await readBody(req); if (!b) return err(res, 400, 'bad_json', 'JSON inválido');
    const cap = cfg['led.max_pct'];
    for (const k of ['r', 'g', 'b']) if (k in b) led[k] = clamp(Math.round(Number(b[k]) || 0), 0, cap);
    return send(res, 200, { ok: true, led });
  }
  if (p === '/api/blank/start' && m === 'POST') {
    if (task) return err(res, 409, 'busy', 'Hay una tarea en curso');
    const b = (await readBody(req)) || {};
    startTask('blank', b); return send(res, 202, { ok: true });
  }
  if (p === '/api/blank' && m === 'GET') {
    if (!blank) return send(res, 200, { valid: false });
    return send(res, 200, { valid: true, stale: blankStale, ts: blank.ts, study: { name: 'Fondo', note: '', ts: blank.ts, cfg: blank.cfg, steps: blank.steps } });
  }
  if (p === '/api/measure/start' && m === 'POST') {
    if (task) return err(res, 409, 'busy', 'Hay una tarea en curso');
    if (!blank) return err(res, 409, 'no_blank', 'Primero calibre el fondo');
    if (blankStale) return err(res, 409, 'stale_blank', 'El fondo está obsoleto: vuelva a calibrar');
    const b = (await readBody(req)) || {};
    startTask('measure', b); return send(res, 202, { ok: true });
  }
  if (p === '/api/measure/cancel' && m === 'POST') {
    if (task) { task.cancel = true; finishTask(); }
    return send(res, 200, { ok: true });
  }
  if (p === '/api/measure/result' && m === 'GET') {
    if (!lastResult) return err(res, 404, 'none', 'Sin resultados');
    return send(res, 200, lastResult);
  }
  if (p === '/api/studies' && m === 'GET') {
    return send(res, 200, { studies: studies.map((s) => ({ id: s.id, name: s.name, ts: s.ts, note: s.note, steps: s.steps.length })).reverse() });
  }
  if (p === '/api/study') {
    const id = Number(u.query.id);
    const i = studies.findIndex((s) => s.id === id);
    if (i < 0) return err(res, 404, 'not_found', 'Estudio inexistente');
    if (m === 'GET') return send(res, 200, studies[i]);
    if (m === 'DELETE') { studies.splice(i, 1); return send(res, 200, { ok: true }); }
  }
  if (p === '/api/config' && m === 'GET') return send(res, 200, cfgOut());
  if (p === '/api/config' && m === 'POST') {
    const b = await readBody(req); if (!b) return err(res, 400, 'bad_json', 'JSON inválido');
    const rej = applyConfig(b);
    if (rej.length) return send(res, 200, Object.assign(cfgOut(), { warnings: warnings().concat(rej.map((k) => `${k}: pin reservado, rechazado`)) }));
    return send(res, 200, cfgOut());
  }
  if (p === '/api/config/reset' && m === 'POST') { cfg = defaults(); if (blank) blankStale = true; return send(res, 200, cfgOut()); }
  if (p === '/api/wifi' && m === 'GET') return send(res, 200, wifiOut());
  if (p === '/api/wifi/scan' && m === 'GET') { await sleep(1500); return send(res, 200, { aps: SCAN }); }
  if (p === '/api/wifi/add' && m === 'POST') {
    const b = await readBody(req);
    if (!b || !b.ssid) return err(res, 400, 'bad_request', 'Falta el SSID');
    const i = wifi.saved.findIndex((n) => n.ssid === b.ssid);
    if (i >= 0) wifi.saved[i].pass = b.pass || '';
    else {
      if (wifi.saved.length >= 5) return err(res, 409, 'full', 'Máximo 5 redes guardadas');
      wifi.saved.push({ ssid: b.ssid, pass: b.pass || '', last: false });
    }
    if (b.connect) { connectTo(b.ssid); return send(res, 202, { ok: true }); }
    return send(res, 200, { ok: true });
  }
  if (p === '/api/wifi/delete' && m === 'POST') {
    const b = (await readBody(req)) || {};
    wifi.saved = wifi.saved.filter((n) => n.ssid !== b.ssid);
    return send(res, 200, { ok: true });
  }
  if (p === '/api/wifi/connect' && m === 'POST') {
    const b = (await readBody(req)) || {};
    if (!wifi.saved.some((n) => n.ssid === b.ssid)) return err(res, 404, 'not_found', 'Red no guardada');
    connectTo(b.ssid); return send(res, 202, { ok: true });
  }
  if (p === '/api/system/reboot' && m === 'POST') { return send(res, 200, { ok: true }); }
  return err(res, 404, 'not_found', 'Ruta inexistente');
}

http.createServer((req, res) => {
  const u = url.parse(req.url, true);
  if (u.pathname.startsWith('/api/')) {
    api(req, res, u).catch((e) => { console.error(e); err(res, 500, 'internal', String(e && e.message)); });
    return;
  }
  const name = u.pathname === '/' ? 'index.html' : u.pathname.replace(/^\/+/, '');
  if (!/^[\w.-]+$/.test(name)) return err(res, 404, 'not_found', 'No existe');
  fs.readFile(path.join(WWW, name), (e, d) => {
    if (e) return err(res, 404, 'not_found', 'No existe');
    res.writeHead(200, { 'Content-Type': TYPES[name.split('.').pop()] || 'application/octet-stream', 'Cache-Control': 'no-store' });
    res.end(d);
  });
}).listen(PORT, () => console.log(`Mock del analizador en http://localhost:${PORT}`));
