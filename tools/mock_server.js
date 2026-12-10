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


// ---------------------------------------------------------------- calibración (simulada)
const CAL_NOM = {
  as7343: [405, 425, 450, 475, 515, 550, 555, 600, 640, 690, 745, 855, null, null],
  as7341: [415, 445, 480, 515, 555, 590, 630, 680, null, 910],
};
const CAL_STORE_MAX = 2500;
let cal = { session: null, saved: null, sensorDoc: null, ledDoc: null, lut: null };
function calCfg() {
  return ['as7343', 'as7341'].map((id) => ({ id, gain: cfg[`sensor.${id}.gain`], atime: cfg[`sensor.${id}.atime`], astep: cfg[`sensor.${id}.astep`] }));
}
function calParams(t) {
  return { start: t.start, end: t.end, step: t.step, as7343: t.as7343, as7341: t.as7341, avg: t.avg, ts: t.ts, count: t.points.length, cfg: t.cfg };
}
function calSim(id, c, nm) {                                  // respuesta gaussiana por canal (señal del monocromador ~ constante)
  const nom = CAL_NOM[id][c], clr = nom == null;
  const cen = clr ? 600 : nom, sig = clr ? 160 : (id === 'as7343' ? 14 : 15) + (c % 3);
  const amp = 30000 / Math.pow(2, 5 - cfg[`sensor.${id}.gain`]) * (clr ? 1.8 : 1);
  return Math.round(Math.min(65535, amp * Math.exp(-Math.pow(nm - cen, 2) / (2 * sig * sig)) + 6 + Math.random() * 3));
}
function calStatus() {
  const lutSaved = !!cal.lut;
  return {
    storage: true,
    session: cal.session ? Object.assign({ active: true }, calParams(cal.session)) : { active: false },
    saved: cal.saved ? Object.assign({ valid: true }, calParams(cal.saved)) : { valid: false },
    sensor_doc: !!cal.sensorDoc, led_doc: !!cal.ledDoc,
    lut: { saved: lutSaved, enabled: lutSaved && cal.lut.enabled }, max_pct: cfg['led.max_pct'],
  };
}
async function calApi(req, res, u, p, m) {
  if (p === '/api/cal/status' && m === 'GET') return send(res, 200, calStatus());
  if (p === '/api/cal/sensor/start' && m === 'POST') {
    const b = (await readBody(req)) || {};
    if (b.resume) {
      if (!cal.saved) return err(res, 404, 'not_found', 'No hay calibración / sesión activa');
      cal.session = JSON.parse(JSON.stringify(cal.saved));
    } else {
      const as7343 = b.as7343 !== false, as7341 = b.as7341 !== false;
      const t = { start: b.start | 0, end: b.end | 0, step: b.step | 0, as7343, as7341, avg: b.avg | 0 || 5, ts: b.ts || Date.now(), cfg: calCfg(), points: [] };
      if (t.start < 300 || t.end > 1100 || t.end < t.start || t.step < 1 || !(as7343 || as7341)) return err(res, 400, 'bad_request', 'Parámetros inválidos');
      if (((t.end - t.start) / t.step + 2) * (as7343 + as7341) > CAL_STORE_MAX) return err(res, 400, 'too_big', 'Demasiados datos para la memoria del equipo');
      cal.session = t;
    }
    return send(res, 200, calStatus());
  }
  if (p === '/api/cal/sensor/capture' && m === 'POST') {
    const b = (await readBody(req)) || {};
    if (task) return err(res, 409, 'busy', 'Hay un estudio en curso');
    const t = cal.session;
    if (!t) return err(res, 404, 'not_found', 'No hay calibración / sesión activa');
    const si = b.sensor === 'as7343' ? 0 : b.sensor === 'as7341' ? 1 : -1;
    if (si < 0 || !(si === 0 ? t.as7343 : t.as7341)) return err(res, 400, 'bad_request', 'Sensor inválido');
    const cc = calCfg()[si];
    if (cc.gain !== t.cfg[si].gain || cc.atime !== t.cfg[si].atime || cc.astep !== t.cfg[si].astep) return err(res, 409, 'cfg_changed', 'Cambió la configuración de los sensores: reiniciá la calibración');
    await sleep(400);
    const id = b.sensor, n = si === 0 ? 14 : 10, dark = !!b.dark, nm = dark ? 0 : b.nm | 0;
    const v = Array.from({ length: n }, (_, c) => (dark ? 4 + Math.round(Math.random() * 3) : calSim(id, c, nm)));
    const sat = v.some((x) => x >= 65000);
    t.points = t.points.filter((q) => !(q.s === si && (dark ? q.f & 1 : !(q.f & 1) && q.n === nm)));
    t.points.push({ n: nm, s: si, f: (dark ? 1 : 0) | (sat ? 2 : 0), v });
    return send(res, 200, { ok: true, point: { sensor: id, nm, dark, sat, v } });
  }
  if (p === '/api/cal/sensor/remove' && m === 'POST') {
    const b = (await readBody(req)) || {};
    if (!cal.session) return err(res, 404, 'not_found', 'No hay calibración / sesión activa');
    const si = b.sensor === 'as7343' ? 0 : 1, before = cal.session.points.length;
    cal.session.points = cal.session.points.filter((q) => !(q.s === si && (b.dark ? q.f & 1 : q.n === (b.nm | 0))));
    return cal.session.points.length < before ? send(res, 200, { ok: true }) : err(res, 404, 'not_found', 'No hay calibración / sesión activa');
  }
  if (p === '/api/cal/sensor/save' && m === 'POST') {
    if (!cal.session) return err(res, 404, 'not_found', 'No hay calibración / sesión activa');
    cal.saved = JSON.parse(JSON.stringify(cal.session));
    return send(res, 200, { ok: true });
  }
  if (p === '/api/cal/sensor/end' && m === 'POST') { cal.session = null; return send(res, 200, { ok: true }); }
  if (p === '/api/cal/sensor' && m === 'GET') {
    const t = cal.session || cal.saved;
    if (!t) return err(res, 404, 'not_found', 'No hay calibración / sesión activa');
    return send(res, 200, Object.assign({ source: cal.session ? 'ram' : 'flash' }, calParams(t), { points: t.points }));
  }
  if (p === '/api/cal/doc' && m === 'GET') {
    const d = u.query.kind === 'sensor' ? cal.sensorDoc : u.query.kind === 'led' ? cal.ledDoc : null;
    if (!d) return err(res, 404, 'not_found', 'No hay calibración / sesión activa');
    res.writeHead(200, { 'Content-Type': 'application/json; charset=utf-8', 'Cache-Control': 'no-store' });
    return res.end(d);
  }
  if (p === '/api/cal/doc' && m === 'POST') {
    const chunks = [];
    for await (const c of req) chunks.push(c);
    const body = Buffer.concat(chunks).toString('utf8');
    if (body.length > 32 * 1024 - 16) return err(res, 400, 'too_big', 'El documento no entra en la memoria del equipo');
    try { JSON.parse(body); } catch (e) { return err(res, 400, 'bad_json', 'Se espera un objeto JSON'); }
    if (u.query.kind === 'sensor') cal.sensorDoc = body; else if (u.query.kind === 'led') cal.ledDoc = body; else return err(res, 400, 'bad_request', 'Falta kind=sensor|led');
    return send(res, 200, { ok: true });
  }
  if (p === '/api/cal/led/lut' && (m === 'GET' || m === 'POST')) {
    if (m === 'POST') {
      const b = (await readBody(req)) || {};
      const en = b.enabled !== false;
      if (b.r || b.g || b.b) {
        const ok = [b.r, b.g, b.b].every((t) => typeof t === 'string' && /^(\d{1,3},){10}\d{1,3}$/.test(t) && t.split(',').every((x) => +x <= 100));
        if (!ok) return err(res, 400, 'bad_request', 'La tabla debe tener 11 valores 0-100 por canal');
        cal.lut = { enabled: en, r: b.r, g: b.g, b: b.b };
      } else if (cal.lut) cal.lut.enabled = en;
      else return err(res, 404, 'not_found', 'No hay calibración / sesión activa');
    }
    return send(res, 200, cal.lut ? { saved: true, enabled: cal.lut.enabled, r: cal.lut.r, g: cal.lut.g, b: cal.lut.b } : { saved: false, enabled: false });
  }
  if (p === '/api/cal/clear' && m === 'POST') {
    const b = (await readBody(req)) || {};
    if (b.kind === 'sensor_raw') { cal.saved = null; cal.session = null; } else if (b.kind === 'sensor_doc') cal.sensorDoc = null;
    else if (b.kind === 'led_doc') cal.ledDoc = null; else if (b.kind === 'lut') cal.lut = null; else return err(res, 400, 'bad_request', 'Parámetros inválidos');
    return send(res, 200, { ok: true });
  }
  return null;
}


// ---- Barridos guiados (meas_run) simulados
const MR = { state: 'idle', mode: 'led', sensor: '', i: 0, total: 0, color: 0, pwm: [0, 0, 0], step: 10, rows: [], msg: '', queue: [], plan: [], timer: null, avg: 4 };
function mrPlan(step) { const a = []; for (let c = 0; c < 3; c++) { let p = 0; for (;;) { a.push([c, p]); if (p >= 100) break; p = Math.min(100, p + step); } } return a; }
function mrSet(o) { Object.assign(MR, o); }
function mrPwm(c, p) { const v = [0, 0, 0]; v[c] = p; return v; }
function mrNextSensor() {
  if (!MR.queue.length) { mrSet({ state: 'done', msg: 'Barrido completo', sensor: '', pwm: [0, 0, 0] }); return; }
  const s = MR.queue.shift();
  mrSet({ state: 'wait_slider', sensor: s, i: 0, msg: 'Poner el slider en ' + s.toUpperCase() + ' y continuar', cur: s });
}
function mrRun() {
  let k = 0; mrSet({ state: 'running', msg: 'Midiendo ' + MR.cur.toUpperCase() });
  MR.timer = setInterval(() => {
    if (MR.state !== 'running') { clearInterval(MR.timer); return; }
    const [c, p] = MR.plan[k]; const nch = MR.cur === 'as7343' ? 14 : 10;
    const v = Array.from({ length: nch }, (_, j) => Math.round(p * (50 + 30 * Math.sin(j + c)) * 4 + 30 + Math.random() * 8));
    MR.rows.push({ i: MR.rows.length, sensor: MR.cur, color: c, pwm_r: c === 0 ? p : 0, pwm_g: c === 1 ? p : 0, pwm_b: c === 2 ? p : 0, sat: 0, v });
    k++; mrSet({ i: k, total: MR.plan.length, color: c, pwm: mrPwm(c, p) });
    if (k >= MR.plan.length) { clearInterval(MR.timer); mrNextSensor(); }
  }, 80);
}
async function measApi(req, res, p, m, u) {
  if (p === '/api/meas/status' && m === 'GET') {
    return send(res, 200, { state: MR.state, mode: MR.mode, sensor: MR.sensor || '', i: MR.i, total: MR.total, color: MR.color, pwm: MR.pwm,
      step_pct: MR.step, rows: MR.mode === 'led' ? MR.rows.length : 0, busy: ['wait_slider', 'running', 'wait_step'].includes(MR.state), msg: MR.msg,
      cfg: ['as7343', 'as7341'].map((id) => { const g = cfg['sensor.' + id + '.gain'], at = cfg['sensor.' + id + '.atime'], as = cfg['sensor.' + id + '.astep'];
        return { id, gain: g, gain_x: g === 0 ? 0.5 : Math.pow(2, g - 1), atime: at, astep: as, tint_ms: (at + 1) * (as + 1) * 2.78e-3 }; }) });
  }
  if (p === '/api/meas/rows' && m === 'GET') { const from = parseInt(u.query.from || '0', 10); return send(res, 200, { count: MR.rows.length, rows: MR.rows.slice(from, from + 40) }); }
  if (p === '/api/meas/csv' && m === 'GET') { res.writeHead(200, { 'Content-Type': 'text/csv' }); return res.end('sensor,color\n' + MR.rows.map((r) => r.sensor + ',' + r.color).join('\n')); }
  if (p === '/api/meas/start' && m === 'POST') {
    const b = (await readBody(req)) || {};
    if (['wait_slider', 'running', 'wait_step'].includes(MR.state)) return err(res, 409, 'busy', 'Hay un barrido o un estudio en curso');
    if (!(b.step >= 1 && b.step <= 50)) return err(res, 400, 'bad_args', 'Parámetros fuera de rango');
    MR.mode = b.mode === 'probe' ? 'probe' : 'led'; MR.step = b.step; MR.plan = mrPlan(b.step); MR.total = MR.plan.length; MR.rows = [];
    if (MR.mode === 'probe') { MR.i = 1; mrSet({ state: 'wait_step', color: MR.plan[0][0], pwm: mrPwm(...MR.plan[0]), msg: 'Paso 1/' + MR.total + ': capturar con la sonda' }); }
    else { MR.queue = b.sensor === 'as7343' ? ['as7343'] : b.sensor === 'as7341' ? ['as7341'] : ['as7343', 'as7341']; mrNextSensor(); }
    return send(res, 202, { ok: true });
  }
  if (p === '/api/meas/next' && m === 'POST') {
    if (MR.state === 'wait_slider') { mrRun(); return send(res, 200, { ok: true }); }
    if (MR.state === 'wait_step') {
      if (MR.i >= MR.total) mrSet({ state: 'done', msg: 'Secuencia completa', pwm: [0, 0, 0] });
      else { const [c, pp] = MR.plan[MR.i]; MR.i++; mrSet({ color: c, pwm: mrPwm(c, pp), msg: 'Paso ' + MR.i + '/' + MR.total + ': capturar con la sonda' }); }
      return send(res, 200, { ok: true });
    }
    return err(res, 409, 'idle', 'No hay un barrido en curso');
  }
  if (p === '/api/meas/back' && m === 'POST') {
    if (MR.state !== 'wait_step') return err(res, 409, 'idle', 'No hay un barrido en curso');
    if (MR.i > 1) { MR.i--; const [c, pp] = MR.plan[MR.i - 1]; mrSet({ color: c, pwm: mrPwm(c, pp), msg: 'Paso ' + MR.i + '/' + MR.total + ': capturar con la sonda' }); }
    return send(res, 200, { ok: true });
  }
  if (p === '/api/meas/cancel' && m === 'POST') { clearInterval(MR.timer); if (['wait_slider', 'running', 'wait_step'].includes(MR.state)) mrSet({ state: 'cancelled', msg: 'Cancelado', pwm: [0, 0, 0] }); return send(res, 200, { ok: true }); }
  return null;
}

async function api(req, res, u) {
  const p = u.pathname, m = req.method;
  tickTask();
  if (p.startsWith('/api/meas/')) { if ((await measApi(req, res, p, m, u)) !== null) return; }
  if (p.startsWith('/api/cal/')) { if ((await calApi(req, res, u, p, m)) !== null) return; }
  if (p === '/api/status' && m === 'GET') {
    return send(res, 200, {
      fw: '1.0.0-mock', uptime_s: Math.floor((Date.now() - T0) / 1000), heap: 182340 - Math.floor(Math.random() * 400),
      wifi: { mode: wifi.mode, ssid: wifi.connected ? wifi.ssid : '', ip: wifi.connected ? wifi.ip : '', rssi: wifi.connected ? wifi.rssi : 0, ap_ssid: cfg['ap.ssid'] },
      state, phase, progress, error: lastError, sensors: sensorsInfo(), led,
      blank: { valid: !!blank, stale: !!blank && blankStale, ts: blank ? blank.ts : 0 }, studies: studies.length,
      cal: { sensor: !!cal.sensorDoc, led: !!cal.ledDoc, lut: !!(cal.lut && cal.lut.enabled), session: !!cal.session },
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
