'use strict';
/* Analizador espectral — interfaz web (HTML/JS puro, sin dependencias). Contrato: docs/ARQUITECTURA.md §7 */

// ============================================================ utilidades
const $ = (id) => document.getElementById(id);
const NS = 'http://www.w3.org/2000/svg';
function clear(e) { while (e.firstChild) e.removeChild(e.firstChild); return e; }
function addKids(e, kids) {
  for (const k of kids) {
    if (k == null || k === false) continue;
    if (Array.isArray(k)) addKids(e, k);
    else e.appendChild(k instanceof Node ? k : document.createTextNode(String(k)));
  }
}
/* Crea elementos HTML. El texto siempre entra como nodo de texto (nunca innerHTML). */
function h(tag, props, ...kids) {
  const e = document.createElement(tag);
  for (const k in (props || {})) {
    const v = props[k];
    if (v == null || v === false) continue;
    if (k === 'class') e.className = v;
    else if (k.slice(0, 2) === 'on') e.addEventListener(k.slice(2), v);
    else if (k === 'value' || k === 'checked' || k === 'disabled' || k === 'selected') e[k] = v;
    else e.setAttribute(k, v === true ? '' : v);
  }
  addKids(e, kids);
  return e;
}
function sv(tag, attrs, ...kids) {
  const e = document.createElementNS(NS, tag);
  for (const k in (attrs || {})) if (attrs[k] != null) e.setAttribute(k, attrs[k]);
  addKids(e, kids);
  return e;
}
const nf = {};
function fmt(n, d) {
  if (n == null || !isFinite(n)) return '—';
  d = d == null ? 0 : d;
  if (Math.abs(n) < 0.5 * Math.pow(10, -d)) n = 0;
  if (!nf[d]) nf[d] = new Intl.NumberFormat('es-AR', { minimumFractionDigits: d, maximumFractionDigits: d });
  return nf[d].format(n);
}
const fdate = (ts) => (ts ? new Date(ts).toLocaleString('es-AR') : '—');
const clampN = (v, a, b) => Math.min(b, Math.max(a, v));
const safeName = (s) => String(s || 'estudio').normalize('NFD').replace(/[\u0300-\u036f]/g, '').replace(/[^\w-]+/g, '_').replace(/^_+|_+$/g, '').slice(0, 30) || 'estudio';
function store(k, v) { try { if (v === undefined) return localStorage.getItem(k); localStorage.setItem(k, v); } catch (e) { /* sin almacenamiento */ } return null; }

let toastT;
function toast(msg, bad) {
  const t = $('toast');
  t.textContent = msg; t.className = 'show' + (bad ? ' bad' : '');
  clearTimeout(toastT); toastT = setTimeout(() => { t.className = ''; }, bad ? 5000 : 2800);
}
async function api(path, o) {
  o = o || {};
  const ctl = new AbortController();
  const tm = setTimeout(() => ctl.abort(), o.timeout || 8000);
  try {
    const r = await fetch(path, {
      method: o.method || 'GET', signal: ctl.signal, cache: 'no-store',
      headers: o.body ? { 'Content-Type': 'application/json' } : undefined,
      body: o.body ? JSON.stringify(o.body) : undefined,
    });
    let data = null;
    try { data = await r.json(); } catch (e) { data = null; }
    if (!r.ok) {
      const er = new Error((data && (data.msg || data.error)) || ('Error HTTP ' + r.status));
      er.code = data && data.error; er.status = r.status; throw er;
    }
    return data;
  } catch (e) {
    if (e.name === 'AbortError') { const er = new Error('Tiempo de espera agotado'); er.code = 'timeout'; throw er; }
    throw e;
  } finally { clearTimeout(tm); }
}
const post = (p, body, o) => api(p, Object.assign({ method: 'POST', body: body || {} }, o || {}));
const fail = (e) => toast(e && e.message ? e.message : 'Error', true);

function ask(title, fields, okText, text) {
  return new Promise((resolve) => {
    const d = $('dlg');
    const inputs = {};
    const fl = (fields || []).map((f) => {
      const inp = f.long ? h('textarea', { rows: 3, maxlength: f.max || 200 }) : h('input', { type: 'text', maxlength: f.max || 60 });
      inp.value = f.value || ''; inputs[f.id] = inp;
      return h('label', { class: 'f' }, f.label, inp);
    });
    const form = h('form', { method: 'dialog', class: 'stack' }, h('h2', {}, title), text ? h('p', {}, text) : null, fl,
      h('div', { class: 'row' },
        h('button', { type: 'button', onclick: () => { d.close(); resolve(null); } }, 'Cancelar'),
        h('button', { class: 'primary', type: 'submit' }, okText || 'Aceptar')));
    form.addEventListener('submit', (e) => {
      e.preventDefault();
      const v = {}; for (const k in inputs) v[k] = inputs[k].value;
      d.close(); resolve(v);
    });
    d.addEventListener('cancel', () => resolve(null), { once: true });
    clear(d).appendChild(form); d.showModal();
    const first = form.querySelector('input,textarea'); if (first) first.focus();
  });
}
const confirmDlg = async (title, text, ok) => !!(await ask(title, [], ok || 'Confirmar', text));
function download(name, blob) {
  const a = h('a', { href: URL.createObjectURL(blob), download: name });
  document.body.appendChild(a); a.click();
  setTimeout(() => { URL.revokeObjectURL(a.href); a.remove(); }, 1500);
}

// ============================================================ metadatos de canales
const META = {
  as7341: ['F1', 'F2', 'F3', 'F4', 'F5', 'F6', 'F7', 'F8', 'CLR', 'NIR'].map((n, i) => ({ n, nm: [415, 445, 480, 515, 555, 590, 630, 680, null, 910][i] })),
  as7343: ['F1', 'F2', 'FZ', 'F3', 'F4', 'F5', 'FY', 'FXL', 'F6', 'F7', 'F8', 'NIR', 'CLR1', 'CLR2'].map((n, i) => ({ n, nm: [405, 425, 450, 475, 515, 550, 555, 600, 640, 690, 745, 855, null, null][i] })),
};
const GAINS = ['0,5x', '1x', '2x', '4x', '8x', '16x', '32x', '64x', '128x', '256x', '512x', '1024x', '2048x'];
const ROLES = { t180: 'Transmisión 180°', f90: 'Fluorescencia 90°', none: 'Sin usar' };
const SAT = 65000;
function wlColor(nm) {
  if (nm == null) return '#8b95a3';
  let r = 0, g = 0, b = 0;
  if (nm < 440) { r = (440 - nm) / 60; b = 1; } else if (nm < 490) { g = (nm - 440) / 50; b = 1; } else if (nm < 510) { g = 1; b = (510 - nm) / 20; }
  else if (nm < 580) { r = (nm - 510) / 70; g = 1; } else if (nm < 645) { r = 1; g = (645 - nm) / 65; } else if (nm <= 750) { r = 1; } else { r = .55; b = .75; }
  if (nm < 400) { r = .55; b = .85; }
  const k = (c) => Math.round(255 * Math.pow(clampN(c, 0, 1), .8) * .9);
  return 'rgb(' + k(r) + ',' + k(g) + ',' + k(b) + ')';
}
function stepColor(s) {
  const r = s.r > 0, g = s.g > 0, b = s.b > 0, n = (r ? 1 : 0) + (g ? 1 : 0) + (b ? 1 : 0);
  if (n === 1) return r ? '#d63a2f' : g ? '#2a9d4b' : '#2b6fdc';
  if (n === 3) return '#7a8089';
  return r && g ? '#c98a00' : r ? '#b43bb0' : '#1a9aa8';
}
const ledRGB = (s) => 'rgb(' + Math.round(s.r * 2.55) + ',' + Math.round(s.g * 2.55) + ',' + Math.round(s.b * 2.55) + ')';

// ============================================================ gráficos
function niceTicks(min, max, n) {
  if (!(max > min)) max = min + 1;
  const raw = (max - min) / Math.max(1, n), p = Math.pow(10, Math.floor(Math.log10(raw))), f = raw / p;
  const st = (f < 1.5 ? 1 : f < 3 ? 2 : f < 7 ? 5 : 10) * p, out = [];
  for (let i = Math.ceil(min / st - 1e-9); i <= Math.floor(max / st + 1e-9); i++) out.push(Math.round(i * st * 1e9) / 1e9);
  return out;
}
const tickFmt = (v, st) => fmt(v, st < 0.1 ? 2 : st < 1 ? 1 : 0);
const charts = [];
function mountChart(box, fn) {
  charts.push({ box, fn });
  clear(box).appendChild(fn(box.clientWidth || 600));
}
function rerenderCharts() {
  for (let i = charts.length - 1; i >= 0; i--) {
    const c = charts[i];
    if (!c.box.isConnected) { charts.splice(i, 1); continue; }
    if (c.box.clientWidth) clear(c.box).appendChild(c.fn(c.box.clientWidth));
  }
}
let rzT; window.addEventListener('resize', () => { clearTimeout(rzT); rzT = setTimeout(rerenderCharts, 150); });

function svgLine(W, series, o) {
  const H = W < 500 ? 250 : 290, m = { l: 58, r: 12, t: 10, b: 38 };
  const pw = W - m.l - m.r, ph = H - m.t - m.b;
  let xs = [], ys = [];
  series.forEach((s) => s.pts.forEach((p) => { xs.push(p[0]); ys.push(p[1]); }));
  if (!xs.length) { xs = [400, 900]; ys = [0, 1]; }
  const x0 = o.xmin != null ? o.xmin : Math.floor(Math.min.apply(null, xs) / 50) * 50 - 25, x1 = o.xmax != null ? o.xmax : Math.ceil(Math.max.apply(null, xs) / 50) * 50 + 25;
  let y0 = o.ymin != null ? o.ymin : Math.min(0, Math.min.apply(null, ys)), y1 = Math.max.apply(null, ys);
  y1 = o.ymax != null ? o.ymax : y1 + Math.abs(y1 - y0) * .08; if (!(y1 > y0)) y1 = y0 + 1;
  const yt = niceTicks(y0, y1, 5), xt = niceTicks(x0, x1, W < 500 ? 5 : 8), ystep = yt.length > 1 ? yt[1] - yt[0] : 1;
  y0 = Math.min(y0, yt[0]); y1 = Math.max(y1, yt[yt.length - 1]);
  const X = (v) => m.l + (v - x0) / (x1 - x0) * pw, Y = (v) => m.t + ph - (v - y0) / (y1 - y0) * ph;
  const svg = sv('svg', { viewBox: '0 0 ' + W + ' ' + H, role: 'img', 'aria-label': o.title || 'Gráfico' });
  const ax = sv('g', { class: 'ax' });
  yt.forEach((v) => {
    svg.appendChild(sv('line', { class: 'gl', x1: m.l, x2: W - m.r, y1: Y(v), y2: Y(v) }));
    ax.appendChild(sv('text', { x: m.l - 6, y: Y(v) + 4, 'text-anchor': 'end' }, tickFmt(v, ystep)));
  });
  xt.forEach((v) => {
    svg.appendChild(sv('line', { class: 'gl', x1: X(v), x2: X(v), y1: m.t, y2: m.t + ph }));
    ax.appendChild(sv('text', { x: X(v), y: H - m.b + 15, 'text-anchor': 'middle' }, fmt(v)));
  });
  ax.appendChild(sv('line', { x1: m.l, x2: W - m.r, y1: Y(Math.max(y0, 0)), y2: Y(Math.max(y0, 0)) }));
  ax.appendChild(sv('line', { x1: m.l, x2: m.l, y1: m.t, y2: m.t + ph }));
  ax.appendChild(sv('text', { x: m.l + pw / 2, y: H - 4, 'text-anchor': 'middle' }, o.xlabel || 'Longitud de onda (nm)'));
  ax.appendChild(sv('text', { transform: 'translate(11,' + (m.t + ph / 2) + ') rotate(-90)', 'text-anchor': 'middle' }, o.ylabel || ''));
  svg.appendChild(ax);
  series.forEach((s) => {
    if (!s.pts.length) return;
    svg.appendChild(sv('polyline', { fill: 'none', stroke: s.color, 'stroke-width': 2, 'stroke-linejoin': 'round', points: s.pts.map((p) => X(p[0]).toFixed(1) + ',' + Y(p[1]).toFixed(1)).join(' ') }));
    if (!o.nodots) s.pts.forEach((p) => svg.appendChild(sv('circle', { cx: X(p[0]), cy: Y(p[1]), r: 3, fill: s.color }, sv('title', {}, s.name + ' · ' + fmt(p[0]) + ' nm: ' + fmt(p[1], 3)))));
  });
  return svg;
}
function svgBars(W, vals, meta) {
  const H = 190, m = { l: 6, r: 6, t: 8, b: 24 }, n = vals.length, slot = (W - m.l - m.r) / n;
  const mx = Math.max.apply(null, vals.concat([1])) * 1.08;
  const svg = sv('svg', { viewBox: '0 0 ' + W + ' ' + H, role: 'img', 'aria-label': 'Lectura por canal' });
  svg.appendChild(sv('line', { class: 'gl', x1: m.l, x2: W - m.r, y1: H - m.b, y2: H - m.b }));
  const ax = sv('g', { class: 'ax' });
  vals.forEach((v, i) => {
    const bh = Math.max(1, v / mx * (H - m.t - m.b)), x = m.l + i * slot + slot * .14;
    svg.appendChild(sv('rect', { x, y: H - m.b - bh, width: slot * .72, height: bh, rx: 2, fill: v >= SAT ? 'var(--bad)' : wlColor(meta[i].nm) }, sv('title', {}, meta[i].n + ': ' + fmt(v))));
    ax.appendChild(sv('text', { x: x + slot * .36, y: H - 8, 'text-anchor': 'middle', style: 'font-size:' + (slot < 24 ? 9 : 11) + 'px' }, meta[i].nm ? String(meta[i].nm) : meta[i].n));
  });
  svg.appendChild(ax);
  return svg;
}
function legend(items) {
  return h('div', { class: 'legend' }, items.map((s) => h('span', {}, h('i', { class: 'swatch', style: 'background:' + s.color }), s.name)));
}

// ============================================================ análisis
const MINSIG = 20;
function isDark(s) { return !s.r && !s.g && !s.b; }
function analyze(st) {
  const sensors = (st.cfg && st.cfg.sensors) || [], steps = st.steps || [];
  const di = steps.findIndex(isDark), notes = [], sat = [];
  if (di < 0) notes.push('La secuencia no incluye un paso oscuro (LED apagado): no se descontó el nivel de oscuro.');
  const out = { sensors: [], sat, notes, steps, darkIdx: di };
  sensors.forEach((sn) => {
    if (sn.role === 'none') return;
    const meta = META[sn.id] || [], res = { id: sn.id, type: sn.type, role: sn.role, meta, steps: [] };
    steps.forEach((s, i) => {
      const bl = (s.blank && s.blank[sn.id]) || [], sm = (s.sample && s.sample[sn.id]) || [];
      [['blank', bl], ['muestra', sm]].forEach((w) => w[1].forEach((v, j) => { if (v >= SAT) sat.push({ sensor: sn.type || sn.id, step: s.name, ch: (meta[j] || {}).n || ('C' + j), which: w[0] }); }));
      if (i === di) return;
      const dB = di >= 0 ? (steps[di].blank[sn.id] || []) : [], dS = di >= 0 ? (steps[di].sample[sn.id] || []) : [];
      const r = { idx: i, name: s.name, color: stepColor(s), vals: [], rel: [], sat: [] };
      meta.forEach((mm, j) => {
        const B = Math.max((bl[j] || 0) - (dB[j] || 0), 0), S = Math.max((sm[j] || 0) - (dS[j] || 0), 0);
        r.sat.push((bl[j] || 0) >= SAT || (sm[j] || 0) >= SAT);
        r.bmax = Math.max(r.bmax || 0, B);
        if (sn.role === 't180') { r.vals.push(B < MINSIG ? null : -Math.log10(Math.max(S, 0.5) / B)); r.rel.push(null); }
        else { r.vals.push(S - B); r.rel.push(B >= MINSIG ? (S - B) / B : null); }
      });
      res.steps.push(r);
    });
    out.sensors.push(res);
  });
  if (!out.sensors.length) notes.push('Ningún sensor tiene un rol asignado.');
  return out;
}
function seriesOf(sr) {
  return sr.steps.map((r) => ({
    name: r.name, color: r.color,
    pts: sr.meta.map((m, j) => [m.nm, r.vals[j]]).filter((p) => p[0] != null && p[1] != null).sort((a, b) => a[0] - b[0]),
  }));
}
const unitOf = (sr) => (sr.role === 't180' ? 'Absorbancia (A)' : 'Fluorescencia neta (cuentas)');
const dec = (sr) => (sr.role === 't180' ? 3 : 0);
function peakOf(sr, r) {
  let best = null;
  sr.meta.forEach((m, j) => { const v = r.vals[j]; if (m.nm != null && v != null && (best == null || v > best.v)) best = { v, nm: m.nm, n: m.n }; });
  return best;
}
function csvOf(st) {
  const rows = [['sensor', 'rol', 'canal', 'nm', 'paso', 'oscuro_fondo', 'fondo', 'oscuro_muestra', 'muestra', 'valor']];
  const an = analyze(st);
  an.sensors.forEach((sr) => sr.steps.forEach((r) => sr.meta.forEach((m, j) => {
    const s = st.steps[r.idx], d = an.darkIdx >= 0 ? st.steps[an.darkIdx] : null;
    rows.push([sr.type || sr.id, sr.role, m.n, m.nm == null ? '' : m.nm, r.name, d ? d.blank[sr.id][j] : '', s.blank[sr.id][j], d ? d.sample[sr.id][j] : '', s.sample[sr.id][j], r.vals[j] == null ? '' : r.vals[j].toFixed(4)]);
  })));
  return '﻿' + rows.map((r) => r.map((c) => '"' + String(c).replace(/"/g, '""') + '"').join(',')).join('\r\n');
}

// ============================================================ resultado (HTML)
function resultTable(sr) {
  const d = dec(sr);
  return h('div', { class: 'tablewrap' }, h('table', {},
    h('thead', {}, h('tr', {}, h('th', {}, 'Canal'), h('th', {}, 'nm'), sr.steps.map((r) => h('th', {}, h('i', { class: 'swatch', style: 'background:' + r.color }), r.name)))),
    h('tbody', {}, sr.meta.map((m, j) => h('tr', {}, h('td', {}, m.n), h('td', {}, m.nm == null ? '—' : fmt(m.nm)),
      sr.steps.map((r) => h('td', { class: r.sat[j] ? 'sat' : '' }, fmt(r.vals[j], d), r.sat[j] ? ' ⚠' : '')))))));
}
function renderResult(st, box) {
  clear(box);
  if (!st) { box.appendChild(h('p', { class: 'muted' }, 'Todavía no hay resultados.')); return; }
  const an = analyze(st);
  box.appendChild(h('p', {}, h('b', {}, st.name || 'Estudio'), ' · ', fdate(st.ts), st.note ? h('span', { class: 'muted' }, ' — ' + st.note) : null));
  if (an.sat.length) box.appendChild(h('div', { class: 'note bad' }, '⚠ Saturación (≥ ' + fmt(SAT) + ' cuentas) en ' + an.sat.length + ' lectura(s). Bajá la ganancia o el tiempo de integración y repetí. Ej.: ' + an.sat.slice(0, 3).map((s) => s.sensor + ' ' + s.ch + ' (' + s.step + ', ' + s.which + ')').join('; ') + '.'));
  an.notes.forEach((n) => box.appendChild(h('div', { class: 'note warn' }, n)));
  an.sensors.forEach((sr) => {
    box.appendChild(h('h3', {}, (sr.type || sr.id) + ' · ' + ROLES[sr.role] + ' — ' + unitOf(sr)));
    const ser = seriesOf(sr);
    box.appendChild(legend(ser));
    const cb = h('div', { class: 'chart' }); box.appendChild(cb);
    mountChart(cb, (W) => svgLine(W, ser, { ylabel: unitOf(sr), title: unitOf(sr) }));
    box.appendChild(resultTable(sr));
  });
}

// ============================================================ PDF mínimo
const HW = [278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333, 278, 278, 556, 556, 556, 556, 556, 556, 556, 556, 556, 556, 278, 278, 584, 584, 584, 556, 1015, 667, 667, 722, 722, 667, 611, 778, 722, 278, 500, 667, 556, 833, 722, 778, 667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 278, 278, 278, 469, 556, 333, 556, 556, 500, 556, 556, 278, 556, 556, 222, 222, 500, 222, 833, 556, 556, 556, 556, 333, 500, 278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584];
const CP = { '€': 128, '‚': 130, 'ƒ': 131, '„': 132, '…': 133, '†': 134, '‡': 135, 'ˆ': 136, '‰': 137, 'Š': 138, '‹': 139, 'Œ': 140, 'Ž': 142, '‘': 145, '’': 146, '“': 147, '”': 148, '•': 149, '–': 150, '—': 151, '˜': 152, '™': 153, 'š': 154, '›': 155, 'œ': 156, 'ž': 158, 'Ÿ': 159 };
function cpCode(ch) {
  const c = ch.charCodeAt(0);
  if (c >= 32 && c < 127) return c;
  if (c >= 160 && c <= 255) return c;
  return CP[ch] || 63;
}
const san = (s) => String(s).replace(/\u2212/g, '-').replace(/\u2265/g, '>=').replace(/\u2264/g, '<=').replace(/\u2192/g, '->').replace(/\u00a0/g, ' ');
const pdfEnc = (s) => Array.from(san(s)).map((ch) => { const c = cpCode(ch); const x = String.fromCharCode(c); return x === '(' || x === ')' || x === '\\' ? '\\' + x : x; }).join('');
function textW(s, size, bold) { // ancho aproximado en mm
  let w = 0; for (const ch of san(s)) { const c = cpCode(ch); w += c >= 32 && c < 127 ? HW[c - 32] : 556; }
  return w * (bold ? 1.06 : 1) * size / 1000 * 25.4 / 72;
}
function wrapText(s, width, size, bold) {
  const lines = []; san(s).split(/\r?\n/).forEach((par) => {
    let cur = ''; par.split(/\s+/).forEach((w) => {
      const t = cur ? cur + ' ' + w : w;
      if (textW(t, size, bold) > width && cur) { lines.push(cur); cur = w; } else cur = t;
    }); lines.push(cur);
  });
  return lines;
}
class Pdf {
  constructor() { this.W = 595.28; this.H = 841.89; this.pages = []; this.addPage(); }
  addPage() { this.ops = []; this.pages.push(this.ops); }
  X(x) { return (x * 72 / 25.4).toFixed(2); }
  Y(y) { return (this.H - y * 72 / 25.4).toFixed(2); }
  col(c, st) {
    const m = /^#?([0-9a-f]{6})$/i.exec(c || '#000000'), v = parseInt(m ? m[1] : '000000', 16);
    return [(v >> 16 & 255) / 255, (v >> 8 & 255) / 255, (v & 255) / 255].map((q) => q.toFixed(3)).join(' ') + (st ? ' RG' : ' rg');
  }
  text(x, y, s, o) {
    o = o || {}; const size = o.size || 10; let px = x;
    if (o.align === 'r') px = x - textW(s, size, o.bold); else if (o.align === 'c') px = x - textW(s, size, o.bold) / 2;
    this.ops.push('BT /' + (o.bold ? 'F2' : 'F1') + ' ' + size + ' Tf ' + this.col(o.color) + ' ' + this.X(px) + ' ' + this.Y(y) + ' Td (' + pdfEnc(s) + ') Tj ET');
  }
  line(x1, y1, x2, y2, c, w) { this.ops.push(this.col(c, true) + ' ' + (w || .3) + ' w ' + this.X(x1) + ' ' + this.Y(y1) + ' m ' + this.X(x2) + ' ' + this.Y(y2) + ' l S'); }
  rect(x, y, w, hh, fill, stroke) {
    const r = this.X(x) + ' ' + this.Y(y + hh) + ' ' + (w * 72 / 25.4).toFixed(2) + ' ' + (hh * 72 / 25.4).toFixed(2) + ' re';
    if (fill) this.ops.push(this.col(fill) + ' ' + r + ' f');
    if (stroke) this.ops.push(this.col(stroke, true) + ' .3 w ' + r + ' S');
  }
  poly(pts, c, w) {
    if (pts.length < 2) return;
    this.ops.push(this.col(c, true) + ' ' + (w || 1) + ' w 1 j ' + pts.map((p, i) => this.X(p[0]) + ' ' + this.Y(p[1]) + (i ? ' l' : ' m')).join(' ') + ' S');
  }
  build(title) {
    const n = this.pages.length, objs = [];
    objs[1] = '<< /Type /Catalog /Pages 2 0 R >>';
    objs[2] = '<< /Type /Pages /Kids [' + this.pages.map((p, i) => (6 + 2 * i) + ' 0 R').join(' ') + '] /Count ' + n + ' >>';
    objs[3] = '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>';
    objs[4] = '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold /Encoding /WinAnsiEncoding >>';
    objs[5] = '<< /Title (' + pdfEnc(title) + ') /Producer (Analizador espectral) >>';
    this.pages.forEach((ops, i) => {
      const body = ops.join('\n');
      objs[5 + 2 * i + 1] = '<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ' + this.W + ' ' + this.H + '] /Resources << /Font << /F1 3 0 R /F2 4 0 R >> >> /Contents ' + (7 + 2 * i) + ' 0 R >>';
      objs[5 + 2 * i + 2] = '<< /Length ' + body.length + ' >>\nstream\n' + body + '\nendstream';
    });
    let out = '%PDF-1.4\n%\xE2\xE3\xCF\xD3\n'; const off = [];
    for (let i = 1; i < objs.length; i++) { off[i] = out.length; out += i + ' 0 obj\n' + objs[i] + '\nendobj\n'; }
    const xr = out.length;
    out += 'xref\n0 ' + objs.length + '\n0000000000 65535 f \n' + off.slice(1).map((o) => String(o).padStart(10, '0') + ' 00000 n \n').join('');
    out += 'trailer\n<< /Size ' + objs.length + ' /Root 1 0 R /Info 5 0 R >>\nstartxref\n' + xr + '\n%%EOF\n';
    const u = new Uint8Array(out.length); for (let i = 0; i < out.length; i++) u[i] = out.charCodeAt(i) & 255;
    return new Blob([u], { type: 'application/pdf' });
  }
}
function pdfChart(p, x, y, w, hh, series, o) {
  const m = { l: 13, r: 3, t: 6, b: 9 }, pw = w - m.l - m.r, ph = hh - m.t - m.b;
  let xs = [], ys = [];
  series.forEach((s) => s.pts.forEach((q) => { xs.push(q[0]); ys.push(q[1]); }));
  if (!xs.length) { xs = [400, 900]; ys = [0, 1]; }
  const x0 = o.xmin != null ? o.xmin : Math.floor(Math.min.apply(null, xs) / 50) * 50 - 25, x1 = o.xmax != null ? o.xmax : Math.ceil(Math.max.apply(null, xs) / 50) * 50 + 25;
  let y0 = Math.min(0, Math.min.apply(null, ys)), y1 = Math.max.apply(null, ys); y1 += Math.abs(y1 - y0) * .08; if (!(y1 > y0)) y1 = y0 + 1;
  const yt = niceTicks(y0, y1, 5), xt = niceTicks(x0, x1, 7), st = yt.length > 1 ? yt[1] - yt[0] : 1;
  y0 = Math.min(y0, yt[0]); y1 = Math.max(y1, yt[yt.length - 1]);
  const X = (v) => x + m.l + (v - x0) / (x1 - x0) * pw, Y = (v) => y + m.t + ph - (v - y0) / (y1 - y0) * ph;
  yt.forEach((v) => { p.line(x + m.l, Y(v), x + w - m.r, Y(v), '#dde2e8', .2); p.text(x + m.l - 1.5, Y(v) + 1, tickFmt(v, st), { size: 7, align: 'r', color: '#444444' }); });
  xt.forEach((v) => { p.line(X(v), y + m.t, X(v), y + m.t + ph, '#dde2e8', .2); p.text(X(v), y + hh - m.b + 3.5, fmt(v), { size: 7, align: 'c', color: '#444444' }); });
  p.rect(x + m.l, y + m.t, pw, ph, null, '#555555');
  p.text(x + m.l + pw / 2, y + hh - 1.2, 'Longitud de onda (nm)', { size: 7.5, align: 'c', color: '#333333' });
  p.text(x, y + 3.2, o.ylabel, { size: 7.5, color: '#333333' });
  series.forEach((s) => {
    p.poly(s.pts.map((q) => [X(q[0]), Y(q[1])]), s.color, 1.2);
    s.pts.forEach((q) => p.rect(X(q[0]) - .5, Y(q[1]) - .5, 1, 1, s.color));
  });
  let lx = x + m.l;
  series.forEach((s) => { p.line(lx, y + hh + 2.5, lx + 5, y + hh + 2.5, s.color, 1.5); p.text(lx + 6.5, y + hh + 3.6, s.name, { size: 8 }); lx += 12 + textW(s.name, 8); });
  return hh + 6;
}
function buildPdf(st) {
  const an = analyze(st), p = new Pdf(), L = 15, W = 180, BOT = 278;
  let y = 24;
  const need = (hh) => { if (y + hh > BOT) { p.addPage(); y = 24; } };
  const sec = (t) => { need(16); y += 4; p.text(L, y, t, { size: 12, bold: true, color: '#0b5f86' }); p.line(L, y + 1.6, L + W, y + 1.6, '#0b5f86', .5); y += 7; };
  const para = (t, o) => { o = o || {}; wrapText(t, o.w || W, o.size || 9.5, o.bold).forEach((ln) => { need(5); p.text(o.x || L, y, ln, { size: o.size || 9.5, bold: o.bold, color: o.color }); y += 4.6; }); };
  const kv = (k, v) => { need(5); p.text(L, y, k, { size: 9.5, bold: true, color: '#444444' }); const ls = wrapText(v, W - 38, 9.5); ls.forEach((ln, i) => { if (i) need(5); p.text(L + 38, y, ln, { size: 9.5 }); y += 4.6; }); };
  const tbl = (cols, head, rows) => {
    const rh = 5.2, tw = cols.reduce((a, b) => a + b, 0);
    need(rh * 2); p.rect(L, y - 3.7, tw, rh, '#e6ebf1');
    let cx = L; head.forEach((t, i) => { p.text(i ? cx + cols[i] - 1.5 : cx + 1.5, y, t, { size: 8, bold: true, align: i ? 'r' : 'l' }); cx += cols[i]; }); y += rh;
    rows.forEach((r) => {
      need(rh); cx = L;
      r.forEach((c, i) => { const cell = typeof c === 'object' && c ? c : { t: c }; p.text(i ? cx + cols[i] - 1.5 : cx + 1.5, y, cell.t, { size: 8, align: i ? 'r' : 'l', color: cell.c, bold: !!cell.c }); cx += cols[i]; });
      p.line(L, y + 1.5, L + tw, y + 1.5, '#e1e5ea', .2); y += rh;
    });
    y += 2;
  };

  p.text(L, y, 'Informe de estudio', { size: 20, bold: true, color: '#0b5f86' }); y += 9;
  p.text(L, y, st.name || 'Estudio', { size: 13, bold: true }); y += 7;
  kv('Identificador', st.id != null ? '#' + st.id : '—');
  kv('Fecha y hora', fdate(st.ts));
  kv('Nota', st.note || '—');
  const c = st.cfg || {}, sn = c.sensors || [];

  sec('Configuración utilizada');
  tbl([42, 42, 26, 18, 20, 32], ['Sensor', 'Rol', 'Ganancia', 'ATIME', 'ASTEP', 'Tint (ms)'], sn.map((s) => [(s.type || s.id), ROLES[s.role] || s.role, GAINS[s.gain] || String(s.gain), String(s.atime), String(s.astep), fmt(s.tint_ms, 2)]));
  kv('PWM del LED', fmt(c.led_freq_hz) + ' Hz' + (CAL.led && CAL.status && CAL.status.lut && CAL.status.lut.enabled ? ' · potencia linealizada' : ''));
  kv('Calibración', (CAL.sensor ? 'sensores calibrados el ' + fdate(CAL.sensor.ts) : 'sensores sin calibrar (longitudes de onda nominales)') + (CAL.led ? ' · LEDs caracterizados el ' + fdate(CAL.led.ts) : ' · LEDs sin caracterizar'));
  kv('Medición', 'Promedios: ' + c.avg + ' · Descartes: ' + c.discard + ' · Estabilización: ' + fmt(c.settle_ms) + ' ms');
  need(12); y += 1; p.text(L, y, 'Secuencia de iluminación', { size: 9.5, bold: true, color: '#444444' }); y += 5;
  an.steps.forEach((s) => { need(5.5); p.rect(L, y - 3.2, 4, 4, '#' + [s.r, s.g, s.b].map((v) => Math.round(v * 2.55).toString(16).padStart(2, '0')).join(''), '#888888'); p.text(L + 6, y, s.name + (isDark(s) ? ' (referencia de oscuro)' : '') + ' — R ' + s.r + ' % · G ' + s.g + ' % · B ' + s.b + ' %', { size: 9 }); y += 5; });

  sec('Resumen de resultados');
  if (!an.sensors.length) para('Sin sensores con rol asignado.');
  an.sensors.forEach((sr) => {
    need(12); p.text(L, y, (sr.type || sr.id) + ' — ' + ROLES[sr.role], { size: 10, bold: true }); y += 5;
    sr.steps.forEach((r) => {
      const pk = peakOf(sr, r);
      para('• ' + r.name + ': ' + (pk ? (sr.role === 't180' ? 'absorbancia máxima ' + fmt(pk.v, 3) : 'fluorescencia neta máxima ' + fmt(pk.v, 0) + ' cuentas') + ' en ' + pk.n + ' (' + fmt(pk.nm) + ' nm).' : 'sin señal suficiente' + (sr.role === 't180' ? ' (fondo neto máximo ' + fmt(r.bmax || 0, 0) + ' cuentas, mínimo ' + MINSIG + '): subí la ganancia del sensor o acercá el LED.' : '.')), { x: L + 3, w: W - 3 });
    });
  });

  an.sensors.forEach((sr) => {
    sec('Gráfico — ' + (sr.type || sr.id) + ' · ' + ROLES[sr.role]);
    need(76); y += 1; y += pdfChart(p, L, y, W, 62, seriesOf(sr), { ylabel: unitOf(sr) }) + 3;
  });
  an.sensors.forEach((sr) => {
    sec('Datos — ' + (sr.type || sr.id) + ' · ' + ROLES[sr.role] + ' (' + (sr.role === 't180' ? 'absorbancia' : 'señal neta, cuentas') + ')');
    const nc = sr.steps.length, cw = Math.min(26, (W - 30) / Math.max(nc, 1));
    tbl([22, 16].concat(sr.steps.map(() => cw)), ['Canal', 'nm'].concat(sr.steps.map((r) => r.name)),
      sr.meta.map((m, j) => [m.n, m.nm == null ? '—' : fmt(m.nm)].concat(sr.steps.map((r) => (r.sat[j] ? { t: fmt(r.vals[j], dec(sr)) + '*', c: '#c0392b' } : fmt(r.vals[j], dec(sr)))))));
  });
  sec('Observaciones');
  if (an.sat.length) para('Saturación (≥ ' + fmt(SAT) + ' cuentas) en ' + an.sat.length + ' lectura(s); los valores marcados con * pueden estar subestimados: ' + an.sat.slice(0, 8).map((s) => s.sensor + ' ' + s.ch + ' (' + s.step + ')').join(', ') + (an.sat.length > 8 ? '…' : '') + '.', { color: '#c0392b' });
  else para('No se detectó saturación en los canales.');
  an.notes.forEach((n) => para(n));
  para('Absorbancia A = −log10((S − D) / (B − D)), con B = fondo, S = muestra y D = oscuro. Fluorescencia neta = (S − D) − (B − D). Canales con menos de ' + MINSIG + ' cuentas de fondo se omiten.', { size: 8.5, color: '#555555' });

  const n = p.pages.length;
  p.pages.forEach((ops, i) => {
    p.ops = ops;
    p.text(L, 11, 'Analizador espectral — Informe', { size: 8.5, color: '#666666' });
    p.text(L + W, 11, st.name || 'Estudio', { size: 8.5, align: 'r', color: '#666666' });
    p.line(L, 13.5, L + W, 13.5, '#999999', .3);
    p.line(L, 285, L + W, 285, '#999999', .3);
    p.text(L, 290, 'Generado: ' + fdate(Date.now()), { size: 8, color: '#666666' });
    p.text(L + W, 290, 'Página ' + (i + 1) + ' de ' + n, { size: 8, align: 'r', color: '#666666' });
  });
  return p.build('Informe - ' + (st.name || 'Estudio'));
}
function pdfFor(st) { download('estudio_' + (st.id != null ? st.id : 'x') + '_' + safeName(st.name) + '.pdf', buildPdf(st)); }
function csvFor(st) { download('estudio_' + (st.id != null ? st.id : 'x') + '_' + safeName(st.name) + '.csv', new Blob([csvOf(st)], { type: 'text/csv;charset=utf-8' })); }

// ============================================================ estado global
let S = null;           // último /api/status
let prevState = 'idle';
let lastResult = null;  // último estudio terminado (Operación)
const busy = () => !!S && (S.state === 'blank' || S.state === 'measuring');
const hooks = [];       // funciones (st) => void por vista

// ============================================================ Vista: Inicio
const Inicio = {
  built: false,
  build() {
    const r = $('v-inicio');
    this.sum = h('div', { class: 'grid' });
    clear(r).appendChild(h('div', {},
      h('h1', {}, 'Analizador espectral'),
      h('div', { class: 'card' }, h('h2', {}, 'Descripción'),
        h('p', {}, 'Equipo portátil para medir espectros de absorción y fluorescencia de muestras en campo. Una probeta se ilumina con un LED RGB y se mide la luz resultante a 180° (transmisión → absorbancia) y a 90° (emisión → fluorescencia) con dos sensores espectrales AS7343 y AS7341, comparando contra el fondo medido sin muestra.'),
        h('p', { class: 'muted small' }, 'Los datos se calculan en este navegador; el equipo guarda las lecturas crudas, la configuración y los estudios.')),
      h('div', { class: 'card' }, h('h2', {}, 'Flujo recomendado'),
        h('ol', { class: 'steps' },
          h('li', {}, h('b', {}, 'Configurar'), ' sensores, LEDs y secuencia (módulo Configuración).'),
          h('li', {}, h('b', {}, 'Calibrar'), ' una vez los sensores (monocromador) y los LEDs (espectrómetro de referencia) en el módulo Calibración.'),
          h('li', {}, h('b', {}, 'Calibrar el fondo'), ' con la cubeta vacía o con el solvente (Operación → Calibrar fondo).'),
          h('li', {}, h('b', {}, 'Medir la muestra'), ' en la misma posición (Operación → Iniciar medición) y revisar los gráficos.'),
          h('li', {}, h('b', {}, 'Generar el informe'), ' en PDF desde el módulo Reporte.'))),
      h('div', { class: 'card' }, h('h2', {}, 'Estado del sistema'), this.sum)));
    this.built = true;
  },
  upd(st) {
    if (!this.built) return;
    const kv = (k, v) => h('div', { class: 'kv' }, h('b', {}, k), h('span', {}, v));
    const w = st.wifi || {}, b = st.blank || {};
    clear(this.sum).appendChild(h('div', { style: 'display:contents' },
      (st.sensors || []).map((s) => kv(s.type, (ROLES[s.role] || s.role) + (s.ok ? '' : ' · ERROR'))),
      kv('LED', 'R ' + st.led.r + ' · G ' + st.led.g + ' · B ' + st.led.b + ' %'),
      kv('Red', w.ssid ? w.ssid + ' (' + w.ip + ')' : 'AP ' + (w.ap_ssid || '')),
      kv('Calibración', (st.cal && st.cal.sensor ? 'Sensores ✓' : 'Sensores —') + ' · ' + (st.cal && st.cal.led ? 'LEDs ✓' : 'LEDs —') + (st.cal && st.cal.lut ? ' · linealizado' : '')),
      kv('Fondo', b.valid ? (b.stale ? 'Obsoleto · ' : 'Válido · ') + fdate(b.ts) : 'Sin calibrar'),
      kv('Estudios guardados', fmt(st.studies)), kv('Memoria libre', fmt(st.heap / 1024, 0) + ' KiB'), kv('Tiempo activo', fmtUp(st.uptime_s)), kv('Firmware', st.fw)));
  },
  show() { if (!this.built) this.build(); if (S) this.upd(S); },
};
function fmtUp(s) { s = s || 0; const hh = Math.floor(s / 3600), m = Math.floor(s % 3600 / 60); return (hh ? hh + ' h ' : '') + m + ' min ' + (s % 60) + ' s'; }

// ============================================================ Vista: Operación
const Op = {
  built: false, led: { r: 0, g: 0, b: 0 }, ledT: null, liveOn: false, liveBusy: false,
  build() {
    const r = $('v-operacion'), self = this;
    this.sl = {}; this.out = {};
    const rows = ['r', 'g', 'b'].map((k) => {
      const inp = h('input', { type: 'range', min: 0, max: 100, value: 0, 'aria-label': 'LED ' + k.toUpperCase(), oninput() { self.led[k] = +inp.value; self.ledUI(); self.ledSend(150); } });
      const out = h('output', {}, '0 %'); this.sl[k] = inp; this.out[k] = out;
      return h('div', { class: 'slider-row' }, h('b', {}, k.toUpperCase()), inp, out);
    });
    this.prev = h('div', { class: 'led-prev' });
    const preset = (n, v) => h('button', { type: 'button', class: 'small', onclick() { self.led = { r: v[0], g: v[1], b: v[2] }; self.ledUI(); self.ledSend(0); } }, n);
    this.btnLive = h('button', { type: 'button', onclick: () => this.liveOnce() }, 'Lectura en vivo');
    this.btnCont = h('button', { type: 'button', onclick: () => this.toggleCont() }, 'Continuo');
    this.live = h('div', {});
    this.bBlank = h('button', { type: 'button', class: 'primary', onclick: () => this.doBlank() }, 'Calibrar fondo');
    this.bMeas = h('button', { type: 'button', class: 'primary', onclick: () => this.doMeasure() }, 'Iniciar medición');
    this.bCancel = h('button', { type: 'button', class: 'danger', onclick: () => this.doCancel() }, 'Cancelar');
    this.bar = h('i', {}); this.phase = h('p', { class: 'muted small' }, ' '); this.why = h('div', { class: 'note hidden' });
    this.res = h('div', {}); this.resBtns = h('div', { class: 'row hidden' },
      h('button', { type: 'button', class: 'small', onclick: () => lastResult && csvFor(lastResult) }, 'Exportar CSV'),
      h('button', { type: 'button', class: 'small', onclick: () => lastResult && pdfFor(lastResult) }, 'Generar PDF'),
      h('button', { type: 'button', class: 'small', onclick() { Rep.sel = lastResult && lastResult.id; location.hash = '#reporte'; } }, 'Ir a Reporte'));
    clear(r).appendChild(h('div', {},
      h('h1', {}, 'Operación'),
      h('div', { class: 'card' }, h('h2', {}, 'Calibración y medición'),
        h('div', { class: 'row' }, this.bBlank, this.bMeas, this.bCancel),
        h('div', { class: 'progress', style: 'margin-top:12px' }, this.bar), this.phase, this.why),
      h('div', { class: 'card' }, h('h2', {}, 'Resultado'), this.resBtns, this.res),
      h('div', { class: 'card' }, h('h2', {}, 'LED de excitación'), h('div', { class: 'stack' }, rows, this.prev,
        h('div', { class: 'row' }, preset('R', [100, 0, 0]), preset('G', [0, 100, 0]), preset('B', [0, 0, 100]), preset('Blanco', [100, 100, 100]),
          h('button', { type: 'button', class: 'small danger', onclick() { self.led = { r: 0, g: 0, b: 0 }; self.ledUI(); self.ledSend(0); } }, 'Apagar')))),
      h('div', { class: 'card' }, h('h2', {}, 'Lectura en vivo'),
        h('div', { class: 'row' }, this.btnLive, this.btnCont), this.live)));
    this.built = true; this.ledUI();
  },
  ledUI() {
    ['r', 'g', 'b'].forEach((k) => { this.sl[k].value = this.led[k]; this.out[k].textContent = this.led[k] + ' %'; });
    this.prev.style.background = ledRGB(this.led);
  },
  ledSend(delay) {
    clearTimeout(this.ledT); this.sending = true;
    this.ledT = setTimeout(async () => {
      try { const r = await post('/api/led', this.led); if (r && r.led) { this.led = r.led; this.ledUI(); } } catch (e) { fail(e); }
      this.sending = false;
    }, delay);
  },
  async liveOnce() {
    if (this.liveBusy || busy()) return;
    this.liveBusy = true; this.btnLive.disabled = true;
    try { this.showLive(await api('/api/live', { timeout: 15000 })); } catch (e) { this.liveOn = false; this.btnCont.textContent = 'Continuo'; fail(e); }
    this.liveBusy = false; this.enable();
  },
  async toggleCont() {
    if (this.liveOn) { this.liveOn = false; this.btnCont.textContent = 'Continuo'; return; }
    this.liveOn = true; this.btnCont.textContent = 'Pausar';
    while (this.liveOn && this.built && !busy() && $('v-operacion').offsetParent !== null) { await this.liveOnce(); await new Promise((r) => setTimeout(r, 200)); }
    this.liveOn = false; this.btnCont.textContent = 'Continuo';
  },
  stopLive() { this.liveOn = false; if (this.built) this.btnCont.textContent = 'Continuo'; },
  showLive(d) {
    clear(this.live);
    (d.sensors || []).forEach((s) => {
      const meta = META[s.id] || [], box = h('div', { class: 'chart' });
      this.live.appendChild(h('h3', {}, s.id.toUpperCase() + ' · ' + (ROLES[s.role] || s.role)));
      this.live.appendChild(box);
      mountChart(box, (W) => svgBars(W, s.raw, meta));
      const sat = s.raw.some((v) => v >= SAT);
      this.live.appendChild(h('div', { class: 'vgrid' }, s.raw.map((v, i) => h('div', { class: v >= SAT ? 'sat' : '' }, h('b', {}, (meta[i] ? meta[i].n + (meta[i].nm ? ' · ' + meta[i].nm + ' nm' : '') : 'C' + i)), fmt(v), v >= SAT ? ' ⚠' : ''))));
      if (sat) this.live.appendChild(h('div', { class: 'note bad' }, 'Saturación en ' + s.id.toUpperCase() + ': reducí la ganancia o la intensidad del LED.'));
    });
  },
  async doBlank() { try { await post('/api/blank/start', { ts: Date.now() }); this.bar.style.width = '0%'; this.stopLive(); await pollNow(); } catch (e) { fail(e); } },
  async doMeasure() {
    const v = await ask('Iniciar medición', [{ id: 'name', label: 'Nombre del estudio', value: 'Muestra ' + fmt((S && S.studies || 0) + 1) }, { id: 'note', label: 'Nota (opcional)', long: true, max: 120 }], 'Medir');
    if (!v) return;
    try { await post('/api/measure/start', { name: v.name.trim() || 'Estudio', note: v.note.trim(), ts: Date.now() }); this.bar.style.width = '0%'; this.stopLive(); await pollNow(); } catch (e) { fail(e); }
  },
  async doCancel() { try { await post('/api/measure/cancel'); await pollNow(); } catch (e) { fail(e); } },
  enable() {
    if (!this.built || !S) return;
    const b = busy(), bl = S.blank || {};
    Object.keys(this.sl).forEach((k) => { this.sl[k].disabled = b; });
    this.btnLive.disabled = b || this.liveBusy; this.btnCont.disabled = b;
    this.bBlank.disabled = b; this.bCancel.disabled = !b;
    const ok = !b && bl.valid && !bl.stale; this.bMeas.disabled = !ok;
    const why = b ? '' : !bl.valid ? 'Para medir primero hay que calibrar el fondo.' : bl.stale ? 'El fondo quedó obsoleto por un cambio de configuración: recalibrá antes de medir.' : '';
    this.why.textContent = why; this.why.className = 'note warn' + (why ? '' : ' hidden');
  },
  upd(st) {
    if (!this.built) return;
    this.enable();
    if (busy()) this.bar.style.width = st.progress.pct + '%';
    this.phase.textContent = busy() ? (st.phase || '…') + (st.progress.of ? ' · paso ' + st.progress.step + ' de ' + st.progress.of : '') : (st.state === 'error' ? 'Error: ' + (st.error || 'desconocido') : ' ');
    if (st.state === 'error') this.phase.style.color = 'var(--bad)'; else this.phase.style.color = '';
    if (!this.sending && !busy() && document.activeElement && document.activeElement.type !== 'range') { this.led = { r: st.led.r, g: st.led.g, b: st.led.b }; this.ledUI(); }
    else if (busy()) { this.led = { r: st.led.r, g: st.led.g, b: st.led.b }; this.ledUI(); }
  },
  async finished(kind) {
    this.bar.style.width = '100%';
    if (kind === 'blank') { toast('Fondo calibrado'); return; }
    try {
      lastResult = await api('/api/measure/result');
      renderResult(lastResult, this.res); this.resBtns.classList.remove('hidden'); toast('Medición completa');
      this.res.scrollIntoView({ behavior: 'smooth', block: 'start' });
    } catch (e) { fail(e); }
  },
  show() { if (!this.built) this.build(); if (S) this.upd(S); },
};

// ============================================================ Vista: Configuración
const FIELDS = {
  led: [['led.pin_r', 'Pin R (GPIO)', 'pin'], ['led.pin_g', 'Pin G (GPIO)', 'pin'], ['led.pin_b', 'Pin B (GPIO)', 'pin'],
    ['led.common_anode', 'Tipo de LED', 'sel', [[1, 'Ánodo común'], [0, 'Cátodo común']]], ['led.freq_hz', 'Frecuencia PWM (Hz)', 'num', 1000, 39000], ['led.max_pct', 'Tope de intensidad (%)', 'num', 1, 100]],
  meas: [['meas.settle_ms', 'Estabilización del LED (ms)', 'num', 0, 5000], ['meas.avg', 'Promedios por paso', 'num', 1, 16], ['meas.discard', 'Lecturas descartadas', 'num', 0, 3]],
  net: [['ap.ssid', 'SSID del punto de acceso', 'txt'], ['ap.pass', 'Clave del punto de acceso (mín. 8)', 'txt'], ['net.hostname', 'Nombre de host (mDNS)', 'txt']],
};
const Cfg = {
  built: false, S: null, W: null,
  build() {
    this.root = $('v-config'); this.built = true;
    this.body = h('div', {}); this.warn = h('div', {});
    this.bSave = h('button', { type: 'button', class: 'primary', onclick: () => this.save() }, 'Guardar cambios');
    this.bReset = h('button', { type: 'button', class: 'danger', onclick: () => this.reset() }, 'Restaurar fábrica');
    clear(this.root).appendChild(h('div', {}, h('h1', {}, 'Configuración'),
      h('div', { class: 'note' }, 'Cambiar sensores, medición o secuencia invalida el fondo calibrado: habrá que recalibrar.'),
      this.warn, this.body, h('div', { class: 'savebar' }, this.bSave, this.bReset)));
  },
  async load() {
    try { const c = await api('/api/config'); this.setCfg(c); } catch (e) { fail(e); }
  },
  setCfg(c) {
    this.warns = c.warnings || []; const o = Object.assign({}, c); delete o.warnings;
    this.S = o; this.W = Object.assign({}, o); this.render();
  },
  dirty() { const d = {}; for (const k in this.W) if (this.W[k] !== this.S[k]) d[k] = this.W[k]; return d; },
  mark() { const n = Object.keys(this.dirty()).length; this.bSave.disabled = !n; this.bSave.textContent = n ? 'Guardar cambios (' + n + ')' : 'Guardar cambios'; },
  field(f) {
    const k = f[0], self = this;
    let inp;
    if (f[2] === 'sel') {
      inp = h('select', {}, f[3].map((o) => h('option', { value: String(o[0]), selected: String(o[0]) === String(this.W[k]) }, o[1])));
      inp.addEventListener('change', () => { self.W[k] = isNaN(+inp.value) ? inp.value : +inp.value; self.mark(); self.tints(); });
    } else if (f[2] === 'txt') {
      inp = h('input', { type: 'text', value: this.W[k] == null ? '' : this.W[k], maxlength: 32 });
      inp.addEventListener('input', () => { self.W[k] = inp.value; self.mark(); });
    } else {
      inp = h('input', { type: 'number', inputmode: 'numeric', step: 1, value: this.W[k], min: f[2] === 'pin' ? -1 : f[3], max: f[2] === 'pin' ? 23 : f[4] });
      inp.addEventListener('input', () => { if (inp.value !== '' && isFinite(+inp.value)) { self.W[k] = Math.round(+inp.value); self.mark(); self.tints(); } });
    }
    return h('label', { class: 'f' }, f[1], inp);
  },
  sensorBlock(id) {
    const k = (s) => 'sensor.' + id + '.' + s, self = this, maxG = id === 'as7341' ? 10 : 12, W = this.W;
    const role = h('select', {}, Object.keys(ROLES).map((r) => h('option', { value: r, selected: W[k('role')] === r }, ROLES[r])));
    role.addEventListener('change', () => { W[k('role')] = role.value; self.mark(); self.roleWarn(); });
    const mux = h('select', {}, [0, 1, 2, 3, 4, 5, 6, 7].map((n) => h('option', { value: n, selected: W[k('mux')] === n }, 'Canal ' + n)));
    mux.addEventListener('change', () => { W[k('mux')] = +mux.value; self.mark(); });
    const gain = h('select', {}, GAINS.slice(0, maxG + 1).map((g, i) => h('option', { value: i, selected: W[k('gain')] === i }, g)));
    gain.addEventListener('change', () => { W[k('gain')] = +gain.value; self.mark(); });
    const num = (key, lab, mx) => { const i = h('input', { type: 'number', inputmode: 'numeric', min: 0, max: mx, value: W[k(key)] }); i.addEventListener('input', () => { if (i.value !== '' && isFinite(+i.value)) { W[k(key)] = Math.round(+i.value); self.mark(); self.tints(); } }); return h('label', { class: 'f' }, lab, i); };
    const tint = h('span', { id: 'tint_' + id, class: 'mono' });
    return h('div', { class: 'card' }, h('h2', {}, id.toUpperCase()),
      h('div', { class: 'fields' }, h('label', { class: 'f wide' }, 'Rol', role), h('label', { class: 'f' }, 'Canal del multiplexor', mux), h('label', { class: 'f' }, 'Ganancia', gain), num('atime', 'ATIME (0–255)', 255), num('astep', 'ASTEP (0–65534)', 65534)),
      h('p', { class: 'muted small', style: 'margin:10px 0 0' }, 'Tiempo de integración por ciclo: ', tint));
  },
  tints() {
    ['as7341', 'as7343'].forEach((id) => {
      const e = $('tint_' + id); if (!e) return;
      const t = (this.W['sensor.' + id + '.atime'] + 1) * (this.W['sensor.' + id + '.astep'] + 1) * 2.78e-3;
      const ok = this.W['led.freq_hz'] * t / 1000 >= 100;
      e.textContent = fmt(t, 2) + ' ms' + (ok ? '' : ' ⚠ f·tint < 100 (rizado del PWM > 1 %)'); e.style.color = ok ? '' : 'var(--warn)';
    });
  },
  seqEditor() {
    const W = this.W, self = this, box = h('div', {});
    const draw = () => {
      clear(box); const n = W['seq.n'];
      for (let i = 0; i < n; i++) {
        const sw = h('i', { class: 'swatch', style: 'width:100%;height:10px;display:block;margin:0' });
        const upd = () => { sw.style.background = ledRGB({ r: W['seq.' + i + '.r'], g: W['seq.' + i + '.g'], b: W['seq.' + i + '.b'] }); };
        const mk = (key, lab) => { const inp = h('input', { type: 'number', inputmode: 'numeric', min: 0, max: 100, value: W['seq.' + i + '.' + key] }); inp.addEventListener('input', () => { if (inp.value !== '' && isFinite(+inp.value)) { W['seq.' + i + '.' + key] = clampN(Math.round(+inp.value), 0, 100); upd(); self.mark(); } }); return h('label', { class: 'f' }, lab, inp); };
        const nm = h('input', { type: 'text', maxlength: 11, value: W['seq.' + i + '.name'] }); nm.addEventListener('input', () => { W['seq.' + i + '.name'] = nm.value.slice(0, 11); self.mark(); });
        box.appendChild(h('div', { class: 'seq-step' }, h('label', { class: 'f nm' }, 'Paso ' + (i + 1) + ' · nombre', nm), mk('r', 'R %'), mk('g', 'G %'), mk('b', 'B %'),
          h('button', { type: 'button', class: 'small danger', 'aria-label': 'Quitar paso ' + (i + 1), disabled: n <= 1, onclick() { self.seqDel(i); draw(); } }, '✕'),
          h('div', { style: 'grid-column:1/-1' }, sw)));
        upd();
      }
      box.appendChild(h('div', { class: 'row' }, h('button', { type: 'button', disabled: n >= 6, onclick() { const j = W['seq.n']; W['seq.' + j + '.name'] = 'Paso ' + (j + 1); ['r', 'g', 'b'].forEach((c) => { W['seq.' + j + '.' + c] = 0; }); W['seq.n'] = j + 1; self.mark(); draw(); } }, '+ Agregar paso'),
        h('span', { class: 'muted small' }, 'Un paso con R = G = B = 0 se usa como referencia de oscuro.')));
    };
    draw(); return box;
  },
  seqDel(i) {
    const W = this.W, n = W['seq.n'];
    for (let j = i; j < n - 1; j++) ['name', 'r', 'g', 'b'].forEach((c) => { W['seq.' + j + '.' + c] = W['seq.' + (j + 1) + '.' + c]; });
    W['seq.n'] = n - 1; this.mark();
  },
  render() {
    clear(this.warn); this.warns.forEach((w) => this.warn.appendChild(h('div', { class: 'note warn' }, '⚠ ' + w)));
    const grp = (t, fs) => h('div', { class: 'card' }, h('h2', {}, t), h('div', { class: 'fields' }, fs.map((f) => this.field(f))));
    clear(this.body).appendChild(h('div', {}, grp('LED RGB', FIELDS.led), this.sensorBlock('as7343'), this.sensorBlock('as7341'), grp('Medición', FIELDS.meas),
      h('div', { class: 'card' }, h('h2', {}, 'Secuencia de iluminación'), this.seqEditor()), grp('Punto de acceso y red', FIELDS.net)));
    this.tints(); this.mark();
    this.roleWarn();
  },
  roleWarn() {
    const old = this.warn.querySelector('.rolewarn'); if (old) old.remove();
    const ra = this.W['sensor.as7341.role'], rb = this.W['sensor.as7343.role'];
    if (ra !== 'none' && ra === rb) this.warn.appendChild(h('div', { class: 'note warn rolewarn' }, '⚠ Ambos sensores tienen el mismo rol (' + ROLES[ra] + '): normalmente uno mide a 180° y el otro a 90°.'));
  },
  async save() {
    const d = this.dirty(); if (!Object.keys(d).length) return;
    this.bSave.disabled = true;
    try { const c = await post('/api/config', d); this.setCfg(c); toast('Configuración guardada' + (this.warns.length ? ' con avisos' : '')); await pollNow(); } catch (e) { fail(e); this.mark(); }
  },
  async reset() {
    if (!(await confirmDlg('Restaurar fábrica', 'Se perderá la configuración actual y el fondo quedará obsoleto.', 'Restaurar'))) return;
    try { this.setCfg(await post('/api/config/reset')); toast('Valores de fábrica restaurados'); await pollNow(); } catch (e) { fail(e); }
  },
  show() { if (!this.built) this.build(); this.load(); },
};

// ============================================================ Vista: Reporte
const Rep = {
  built: false, sel: null, cur: null, list: [],
  build() {
    this.built = true;
    this.listBox = h('div', { class: 'list' }); this.prev = h('div', {});
    this.bPdf = h('button', { type: 'button', class: 'primary', onclick: () => this.cur && pdfFor(this.cur) }, 'Generar PDF');
    this.bCsv = h('button', { type: 'button', onclick: () => this.cur && csvFor(this.cur) }, 'Exportar CSV');
    clear($('v-reporte')).appendChild(h('div', {}, h('h1', {}, 'Reporte'),
      h('div', { class: 'card' }, h('h2', {}, 'Estudios guardados'), this.listBox),
      h('div', { class: 'card' }, h('h2', {}, 'Vista previa'), h('div', { class: 'row' }, this.bPdf, this.bCsv), h('div', { style: 'height:10px' }), this.prev)));
  },
  async load() {
    try { this.list = (await api('/api/studies')).studies || []; } catch (e) { fail(e); return; }
    if (this.sel == null && this.list.length) this.sel = this.list[0].id;
    if (this.sel != null && !this.list.some((s) => s.id === this.sel)) this.sel = this.list.length ? this.list[0].id : null;
    this.drawList(); await this.open(this.sel);
  },
  drawList() {
    clear(this.listBox);
    if (!this.list.length) { this.listBox.appendChild(h('p', { class: 'muted' }, 'No hay estudios guardados. Medí una muestra desde Operación.')); return; }
    this.list.forEach((s) => {
      this.listBox.appendChild(h('div', { class: 'item' + (s.id === this.sel ? ' sel' : '') },
        h('div', { class: 'grow' }, h('b', {}, s.name), h('div', { class: 'muted small' }, '#' + s.id + ' · ' + fdate(s.ts) + ' · ' + s.steps + ' pasos' + (s.note ? ' · ' + s.note : ''))),
        h('button', { type: 'button', class: 'small', onclick: () => { this.sel = s.id; this.drawList(); this.open(s.id); } }, 'Ver'),
        h('button', { type: 'button', class: 'small', onclick: async () => { const st = await this.fetchOne(s.id); if (st) pdfFor(st); } }, 'PDF'),
        h('button', { type: 'button', class: 'small danger', onclick: () => this.del(s) }, 'Borrar')));
    });
  },
  async fetchOne(id) { try { return await api('/api/study?id=' + encodeURIComponent(id), { timeout: 12000 }); } catch (e) { fail(e); return null; } },
  async open(id) {
    this.bPdf.disabled = this.bCsv.disabled = true; this.cur = null;
    if (id == null) { renderResult(null, this.prev); this.prev.firstChild.textContent = 'Seleccioná un estudio.'; return; }
    const st = await this.fetchOne(id);
    if (!st || this.sel !== id) return;
    this.cur = st; this.bPdf.disabled = this.bCsv.disabled = false; renderResult(st, this.prev);
  },
  async del(s) {
    if (!(await confirmDlg('Borrar estudio', '¿Borrar «' + s.name + '»? No se puede deshacer.', 'Borrar'))) return;
    try { await api('/api/study?id=' + encodeURIComponent(s.id), { method: 'DELETE' }); toast('Estudio borrado'); if (this.sel === s.id) this.sel = null; await this.load(); await pollNow(); } catch (e) { fail(e); }
  },
  show() { if (!this.built) this.build(); this.load(); },
};

// ============================================================ Vista: Conexión
const Net = {
  built: false, info: null,
  build() {
    this.built = true; const self = this;
    this.cur = h('div', { class: 'grid' }); this.saved = h('div', { class: 'list' }); this.apNote = h('div', { class: 'note warn hidden' });
    this.ssid = h('input', { type: 'text', maxlength: 32, autocomplete: 'off', autocapitalize: 'off', spellcheck: 'false' });
    this.pass = h('input', { type: 'password', maxlength: 64, autocomplete: 'off' });
    this.now = h('input', { type: 'checkbox', checked: true });
    this.scanBox = h('div', { class: 'list' }); this.bScan = h('button', { type: 'button', onclick: () => this.scan() }, 'Buscar redes');
    clear($('v-conexion')).appendChild(h('div', {}, h('h1', {}, 'Conexión'),
      h('div', { class: 'card' }, h('h2', {}, 'Estado'), this.cur, this.apNote),
      h('div', { class: 'card' }, h('h2', {}, 'Redes guardadas'), this.saved,
        h('p', { class: 'muted small' }, 'Al arrancar se prueban en orden; si ninguna conecta, el equipo crea su propia red (punto de acceso).')),
      h('div', { class: 'card' }, h('h2', {}, 'Agregar red'), h('div', { class: 'stack' },
        h('label', { class: 'f' }, 'SSID', this.ssid),
        h('label', { class: 'f' }, 'Clave', h('div', { class: 'row', style: 'flex-wrap:nowrap' }, this.pass, h('button', { type: 'button', class: 'small', onclick() { self.pass.type = self.pass.type === 'password' ? 'text' : 'password'; this.textContent = self.pass.type === 'password' ? 'Mostrar' : 'Ocultar'; } }, 'Mostrar'))),
        h('label', { class: 'row', style: 'gap:10px' }, this.now, h('span', {}, 'Conectar ahora')),
        h('div', { class: 'row' }, h('button', { type: 'button', class: 'primary', onclick: () => this.add() }, 'Guardar red'), this.bScan),
        this.scanBox,
        h('div', { class: 'note' }, 'Solo se admiten redes de 2,4 GHz (en iPhone activá «Maximizar compatibilidad»). Si estás conectado al punto de acceso del equipo, esta página perderá la conexión al cambiar de red: activá el hotspot del celular y buscá la IP asignada al equipo en la lista de dispositivos conectados (o probá http://espectro.local).'))),
      h('div', { class: 'card' }, h('h2', {}, 'Sistema'), h('button', { type: 'button', class: 'danger', onclick: () => this.reboot() }, 'Reiniciar equipo'))));
  },
  async load() {
    try { this.info = await api('/api/wifi'); this.draw(); } catch (e) { fail(e); }
  },
  draw() {
    const w = this.info, kv = (k, v) => h('div', { class: 'kv' }, h('b', {}, k), h('span', {}, v));
    clear(this.cur).appendChild(h('div', { style: 'display:contents' },
      kv('Modo', { sta: 'Estación (cliente)', ap: 'Punto de acceso', apsta: 'Punto de acceso + cliente' }[w.mode] || w.mode),
      kv('Conexión', w.connected ? 'Conectado a ' + w.ssid : 'Sin conexión'), kv('IP', w.ip || '—'), kv('Señal', w.connected ? w.rssi + ' dBm' : '—'),
      kv('Punto de acceso', w.ap.ssid + ' · ' + w.ap.ip + ' · ' + w.ap.clients + ' cliente(s)')));
    const ap = /ap/.test(w.mode);
    this.apNote.textContent = ap ? 'El equipo está funcionando como punto de acceso. Si guardás o cambiás una red, esta página puede perder la conexión.' : '';
    this.apNote.className = 'note warn' + (ap ? '' : ' hidden');
    clear(this.saved);
    if (!w.saved.length) this.saved.appendChild(h('p', { class: 'muted' }, 'No hay redes guardadas.'));
    w.saved.forEach((n) => this.saved.appendChild(h('div', { class: 'item' },
      h('div', { class: 'grow' }, h('b', {}, n.ssid), n.last ? h('span', { class: 'muted small' }, ' · última usada') : null),
      h('button', { type: 'button', class: 'small', onclick: () => this.connect(n.ssid) }, 'Conectar'),
      h('button', { type: 'button', class: 'small danger', onclick: () => this.del(n.ssid) }, 'Borrar'))));
  },
  async add() {
    const ssid = this.ssid.value.trim(); if (!ssid) { toast('Ingresá el SSID', true); return; }
    try {
      const r = await post('/api/wifi/add', { ssid, pass: this.pass.value, connect: this.now.checked });
      this.pass.value = ''; toast(r && r.ok && !this.now.checked ? 'Red guardada' : 'Red guardada. Conectando…');
      await new Promise((s) => setTimeout(s, 600)); this.load();
    } catch (e) { fail(e); }
  },
  async connect(ssid) { try { await post('/api/wifi/connect', { ssid }); toast('Conectando a ' + ssid + '…'); setTimeout(() => this.load(), 3500); } catch (e) { fail(e); } },
  async del(ssid) {
    if (!(await confirmDlg('Borrar red', '¿Quitar «' + ssid + '» de las redes guardadas?', 'Borrar'))) return;
    try { await post('/api/wifi/delete', { ssid }); this.load(); } catch (e) { fail(e); }
  },
  async scan() {
    this.bScan.disabled = true; this.bScan.textContent = 'Buscando…'; clear(this.scanBox);
    try {
      const r = await api('/api/wifi/scan', { timeout: 15000 });
      (r.aps || []).sort((a, b) => b.rssi - a.rssi).forEach((a) => this.scanBox.appendChild(h('div', { class: 'item ssid-pick', tabindex: 0, role: 'button', onclick: () => { this.ssid.value = a.ssid; this.pass.focus(); }, onkeydown: (ev) => { if (ev.key === 'Enter') { this.ssid.value = a.ssid; this.pass.focus(); } } },
        h('div', { class: 'grow' }, h('b', {}, a.ssid || '(oculta)'), h('span', { class: 'muted small' }, ' · ' + (a.secure ? 'protegida' : 'abierta'))), h('span', { class: 'muted small' }, a.rssi + ' dBm'))));
      if (!(r.aps || []).length) this.scanBox.appendChild(h('p', { class: 'muted' }, 'No se encontraron redes.'));
    } catch (e) { fail(e); }
    this.bScan.disabled = false; this.bScan.textContent = 'Buscar redes';
  },
  async reboot() {
    if (!(await confirmDlg('Reiniciar equipo', 'El equipo se reiniciará y se perderá la conexión unos segundos.', 'Reiniciar'))) return;
    try { await post('/api/system/reboot'); toast('Reiniciando…'); } catch (e) { fail(e); }
  },
  show() { if (!this.built) this.build(); this.load(); },
};

// ============================================================ barra de estado, sondeo y navegación
const VIEWS = { inicio: Inicio, operacion: Op, calibracion: CalView, barridos: BarView, config: Cfg, reporte: Rep, conexion: Net };
function chip(id, cls, text) { const c = $(id); c.firstChild.className = 'dot ' + cls; c.lastChild.textContent = text; c.title = text; }
function renderBar(st) {
  const w = st.wifi || {};
  chip('chipNet', w.ssid ? 'ok' : 'warn', w.ssid ? w.ssid + ' · ' + w.rssi + ' dBm' : 'AP ' + (w.ap_ssid || ''));
  const m = { idle: ['ok', 'Listo'], blank: ['busy', 'Calibrando fondo'], measuring: ['busy', 'Midiendo'], error: ['bad', 'Error'] }[st.state] || ['warn', st.state];
  chip('chipState', m[0], m[1] + (busy() ? ' ' + st.progress.pct + ' %' : ''));
  const b = st.blank || {};
  const cl = st.cal || {}, nc = (cl.sensor ? 1 : 0) + (cl.led ? 1 : 0);
  chip('chipCal', nc === 2 ? 'ok' : 'warn', nc === 2 ? 'Calibrado' : nc ? 'Calibración parcial' : 'Sin calibración');
  chip('chipBlank', b.valid ? (b.stale ? 'warn' : 'ok') : 'bad', b.valid ? (b.stale ? 'Fondo obsoleto' : 'Fondo válido') : 'Sin fondo');
  $('fwVer').textContent = 'fw ' + (st.fw || '—');
}
function onStatus(st) {
  const was = prevState; S = st; prevState = st.state;
  renderBar(st); Inicio.upd(st); Op.upd(st);
  if ((was === 'blank' || was === 'measuring') && st.state === 'idle') Op.finished(was === 'blank' ? 'blank' : 'measure');
  if (was !== st.state && st.state === 'error') toast('Error: ' + (st.error || 'desconocido'), true);
  if (was === 'measuring' && st.state === 'idle' && Rep.built && cur === 'reporte') Rep.load();
}
let fails = 0, pollT = null;
async function pollNow() {
  clearTimeout(pollT);
  try {
    const st = await api('/api/status', { timeout: 4000 });
    if (fails >= 2) toast('Conexión recuperada');
    fails = 0; $('banner').classList.add('hidden'); onStatus(st);
  } catch (e) {
    fails++; if (fails >= 2) $('banner').classList.remove('hidden');
  }
  pollT = setTimeout(pollNow, fails ? Math.min(4000, 1000 + fails * 500) : (busy() ? 400 : 1000));
}
let cur = null;
function route() {
  let v = (location.hash || '#inicio').slice(1); if (!VIEWS[v]) v = 'inicio';
  if (cur === 'operacion' && v !== 'operacion') Op.stopLive();
  cur = v;
  Object.keys(VIEWS).forEach((k) => $('v-' + k).classList.toggle('hidden', k !== v));
  document.querySelectorAll('#side a').forEach((a) => a.classList.toggle('active', a.dataset.v === v));
  setMenu(false); VIEWS[v].show(); window.scrollTo(0, 0); setTimeout(rerenderCharts, 30);
}
function setMenu(o) {
  $('side').classList.toggle('open', o); $('scrim').classList.toggle('hidden', !o);
  $('menuBtn').setAttribute('aria-expanded', o ? 'true' : 'false');
}
$('menuBtn').addEventListener('click', () => setMenu(!$('side').classList.contains('open')));
$('scrim').addEventListener('click', () => setMenu(false));
window.addEventListener('hashchange', route);
function topH() { document.documentElement.style.setProperty('--topH', $('top').offsetHeight + 'px'); }
window.addEventListener('resize', topH); topH();
route(); pollNow();
