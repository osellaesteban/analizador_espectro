'use strict';
/*
 * Módulo Calibración (HTML/JS puro). Contrato: docs/ARQUITECTURA.md §9.
 *  - Sensores: barrido con monocromador. El equipo guarda la tabla cruda; acá se derivan centroide, FWHM y curvas.
 *  - LEDs: barrido de PWM contra un espectrómetro de referencia (se cargan sus archivos). Se deriva la curva
 *    de potencia óptica, la forma espectral y la tabla de linealización que aplica el equipo.
 * Se carga antes que app.js: usa sus utilidades (h, api, post, fmt, toast...) recién cuando se ejecuta.
 */

// ============================================================ constantes y utilidades
const CAL_GRID = { from: 350, to: 1000, step: 5 };                 // grilla común de las curvas guardadas
const CAL_N = (CAL_GRID.to - CAL_GRID.from) / CAL_GRID.step + 1;   // 131 puntos
const calNm = (i) => CAL_GRID.from + i * CAL_GRID.step;
const CAL_XS = Array.from({ length: CAL_N }, (_, i) => CAL_GRID.from + i * CAL_GRID.step);
const CAL_STEPS = [1, 5, 10, 25, 50, 100];
const CAL_IDS = ['as7343', 'as7341'];
const CAL_NAMES = ['AS7343', 'AS7341'];
const CAL_CH = [14, 10];
const calGainX = (g) => 0.5 * Math.pow(2, g);
const CAL_COL = { r: '#d63a2f', g: '#2a9d4b', b: '#2b6fdc', w: '#7a8089' };
const CAL_CNAME = { r: 'Rojo', g: 'Verde', b: 'Azul', w: 'Blanco (R+G+B)' };
const calRound = (v, d) => Number(v.toFixed(d == null ? 3 : d));
const calSel = (opts, val) => {
  const s = h('select', {}, opts.map((o) => h('option', { value: o[0] }, o[1])));
  s.value = String(val); return s;
};
const calNum = (v, def) => { const n = parseFloat(String(v).replace(',', '.')); return Number.isFinite(n) ? n : def; };

/* Parser tolerante de espectros (CSV/TXT de espectrómetros): toma las dos primeras columnas numéricas (nm, valor). */
function calParseSpectrum(text) {
  const NUM = /^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$/;
  const pts = [];
  text.split(/\r?\n/).forEach((raw) => {
    const line = raw.trim();
    if (!line) return;
    let cells;
    if (line.indexOf(';') >= 0) cells = line.split(';').map((c) => c.trim().replace(',', '.'));
    else if (line.indexOf('\t') >= 0) cells = line.split('\t').map((c) => c.trim().replace(',', '.'));
    else {
      const tk = line.split(/\s+/);
      if (tk.length >= 2 && !tk.some((t) => /,$/.test(t))) cells = tk.map((c) => c.replace(',', '.'));
      else cells = line.split(',').map((c) => c.trim());
    }
    if (cells.length < 2 || !NUM.test(cells[0]) || !NUM.test(cells[1])) return;
    pts.push([parseFloat(cells[0]), parseFloat(cells[1])]);
  });
  pts.sort((a, b) => a[0] - b[0]);
  if (pts.length < 10) throw new Error('No se reconocieron datos (nm, valor): hay ' + pts.length + ' filas numéricas');
  if (pts[0][0] < 100 || pts[pts.length - 1][0] > 3000) throw new Error('Las longitudes de onda no parecen estar en nm');
  return pts;
}
function calInterp(pts, x) {
  if (x < pts[0][0] || x > pts[pts.length - 1][0]) return NaN;
  let lo = 0, hi = pts.length - 1;
  while (hi - lo > 1) { const m = (lo + hi) >> 1; if (pts[m][0] <= x) lo = m; else hi = m; }
  const a = pts[lo], b = pts[hi];
  return b[0] === a[0] ? a[1] : a[1] + (b[1] - a[1]) * (x - a[0]) / (b[0] - a[0]);
}
function calTrapz(pts) {
  let s = 0;
  for (let i = 1; i < pts.length; i++) s += (pts[i][0] - pts[i - 1][0]) * (pts[i][1] + pts[i - 1][1]) / 2;
  return s;
}
/* Promedia las muestras que caen a ±step/2 de cada punto de la grilla (o interpola si no hay). NaN fuera de rango. */
function calToGrid(pts) {
  const out = new Array(CAL_N).fill(NaN), h2 = CAL_GRID.step / 2;
  let j = 0;
  for (let i = 0; i < CAL_N; i++) {
    const g = calNm(i);
    if (g < pts[0][0] - h2 || g > pts[pts.length - 1][0] + h2) continue;
    while (j < pts.length && pts[j][0] < g - h2) j++;
    let k = j, s = 0, n = 0;
    while (k < pts.length && pts[k][0] <= g + h2) { s += pts[k][1]; n++; k++; }
    out[i] = n ? s / n : calInterp(pts, g);
  }
  return out;
}
/* Pico, centroide y FWHM de una curva (xs, ys). Interpola linealmente los cruces a media altura. */
function calBand(xs, ys) {
  const n = ys.length;
  let mi = -1;
  for (let i = 0; i < n; i++) if (Number.isFinite(ys[i]) && (mi < 0 || ys[i] > ys[mi])) mi = i;
  if (mi < 0 || !(ys[mi] > 0)) return null;
  const mx = ys[mi], half = mx / 2, fin = (i) => Number.isFinite(ys[i]);
  let l = mi; while (l > 0 && fin(l - 1) && ys[l - 1] >= half) l--;
  let r = mi; while (r < n - 1 && fin(r + 1) && ys[r + 1] >= half) r++;
  const xl = l > 0 && fin(l - 1) ? xs[l - 1] + (half - ys[l - 1]) * (xs[l] - xs[l - 1]) / (ys[l] - ys[l - 1]) : xs[l];
  const xr = r < n - 1 && fin(r + 1) ? xs[r] + (ys[r] - half) * (xs[r + 1] - xs[r]) / (ys[r] - ys[r + 1]) : xs[r];
  const clipped = l === 0 || r === n - 1 || !fin(l - 1) || !fin(r + 1);   // banda cortada por el rango medido
  let a = mi, b = mi;
  while (a > 0 && fin(a - 1) && ys[a - 1] >= 0.05 * mx) a--;
  while (b < n - 1 && fin(b + 1) && ys[b + 1] >= 0.05 * mx) b++;
  let sw = 0, sx = 0;
  for (let i = a; i <= b; i++) { sw += ys[i]; sx += ys[i] * xs[i]; }
  let peak = xs[mi];
  if (mi > 0 && mi < n - 1 && fin(mi - 1) && fin(mi + 1)) {                     // refinamiento parabólico
    const y0 = ys[mi - 1], y1 = ys[mi], y2 = ys[mi + 1], den = y0 - 2 * y1 + y2;
    if (den < 0) peak = xs[mi] + 0.5 * (y0 - y2) / den * (xs[mi + 1] - xs[mi]);
  }
  return { max: mx, peak, centroid: sw > 0 ? sx / sw : peak, fwhm: xr - xl, clipped };
}

async function calPostDoc(kind, obj) {
  const text = JSON.stringify(obj);
  if (text.length > 32000) throw new Error('El documento de calibración es demasiado grande (' + text.length + ' bytes)');
  const ctl = new AbortController(), tm = setTimeout(() => ctl.abort(), 30000);
  try {
    const r = await fetch('/api/cal/doc?kind=' + kind, { method: 'POST', body: text, headers: { 'Content-Type': 'application/json' }, signal: ctl.signal, cache: 'no-store' });
    let d = null; try { d = await r.json(); } catch (e) { d = null; }
    if (!r.ok) throw new Error((d && (d.msg || d.error)) || ('Error HTTP ' + r.status));
    return d;
  } catch (e) { if (e.name === 'AbortError') throw new Error('Tiempo de espera agotado'); throw e; } finally { clearTimeout(tm); }
}

// ============================================================ calibración vigente (global)
const CAL = { sensor: null, led: null, lut: null, status: null };

/* Reemplaza las longitudes de onda nominales de META por los centroides calibrados. */
function calApplyMeta() {
  CAL_IDS.forEach((id) => {
    const meta = META[id], d = CAL.sensor && CAL.sensor.sensors && CAL.sensor.sensors[id];
    meta.forEach((m, i) => {
      if (m.nm0 === undefined) m.nm0 = m.nm;
      const c = d && d.ch && d.ch[i];
      m.nm = (c && c.centroid && m.nm0 != null) ? Math.round(c.centroid * 10) / 10 : m.nm0;
    });
  });
}
async function calLoadDocs() {
  try {
    const st = await api('/api/cal/status');
    CAL.status = st;
    CAL.sensor = st.sensor_doc ? await api('/api/cal/doc?kind=sensor', { timeout: 12000 }) : null;
    CAL.led = st.led_doc ? await api('/api/cal/doc?kind=led', { timeout: 12000 }) : null;
    calApplyMeta();
    if (typeof rerenderCharts === 'function') rerenderCharts();
  } catch (e) { /* el equipo puede no estar disponible todavía: se reintenta al abrir la vista */ }
}
window.addEventListener('load', () => setTimeout(calLoadDocs, 1500));

// ============================================================ derivación: sensores
function calDeriveSensor(tbl, opt) {
  opt = opt || {};
  const doc = {
    ver: 1, ts: Date.now(), grid: CAL_GRID, src_corr: !!opt.src, bw: opt.bw || 0,
    source: { ts: tbl.ts, start: tbl.start, end: tbl.end, step: tbl.step, avg: tbl.avg }, sensors: {},
  };
  const srcMax = opt.src ? Math.max.apply(null, opt.src.map((p) => p[1])) : 1;
  CAL_IDS.forEach((id, si) => {
    const pts = tbl.points.filter((p) => p.s === si);
    const dark = pts.find((p) => p.f & 1);
    const lit = pts.filter((p) => !(p.f & 1)).sort((a, b) => a.n - b.n);
    if (lit.length < 3) return;
    const cfg = tbl.cfg[si], tint = (cfg.atime + 1) * (cfg.astep + 1) * 2.78e-3, gx = calGainX(cfg.gain);
    const xs = lit.map((p) => p.n), nm0 = META[id].map((m) => (m.nm0 !== undefined ? m.nm0 : m.nm));
    const ch = [], resp = [];
    for (let c = 0; c < CAL_CH[si]; c++) {
      let ys = lit.map((p) => Math.max(0, p.v[c] - (dark ? dark.v[c] : 0)));
      if (opt.src) ys = ys.map((y, i) => { const s = calInterp(opt.src, xs[i]); return Number.isFinite(s) && s > 0.05 * srcMax ? y / s : NaN; });
      const st = calBand(xs, ys), rawMax = Math.max.apply(null, lit.map((p) => p.v[c] - (dark ? dark.v[c] : 0)));
      if (!st) { ch.push({ n: META[id][c].n, nm0: nm0[c], none: true }); resp.push(new Array(CAL_N).fill(0)); continue; }
      const fw = st.fwhm, fwc = doc.bw > 0 ? Math.sqrt(Math.max(0, fw * fw - doc.bw * doc.bw)) : fw;
      ch.push({
        n: META[id][c].n, nm0: nm0[c], peak: calRound(st.peak, 1), centroid: calRound(st.centroid, 1),
        fwhm: calRound(fw, 1), fwhm_c: calRound(fwc, 1), fwhm_ok: !st.clipped && fw >= 2 * tbl.step,
        max: Math.round(rawMax), bc: calRound(rawMax / (gx * tint), 2),
      });
      resp.push(calToGrid(xs.map((x, i) => [x, ys[i]])).map((v) => (Number.isFinite(v) ? Math.round(v / st.max * 1000) : 0)));
    }
    doc.sensors[id] = {
      gain: cfg.gain, atime: cfg.atime, astep: cfg.astep, gain_x: gx, tint_ms: calRound(tint, 2),
      dark: !!dark, sat: lit.some((p) => p.f & 2), pts: lit.length, ch, resp,
    };
  });
  return doc;
}

// ============================================================ derivación: LEDs
/* data: { off: {P, grid}, 'r|30': {P, grid}, ... } ; levels: PWM % ; colors: ['r','g','b','w'] */
function calDeriveLed(data, levels, colors, units) {
  const doc = { ver: 1, ts: Date.now(), units, grid: CAL_GRID, ref_pwm: 100, colors: {} };
  const off = data.off;
  let gmax = 0;
  const raw = {};
  colors.forEach((c) => {
    const lv = [];
    levels.forEach((p) => {
      const d = data[c + '|' + p];
      if (!d) return;
      const grid = d.grid.map((v, i) => (Number.isFinite(v) ? Math.max(0, v - (off && Number.isFinite(off.grid[i]) ? off.grid[i] : 0)) : NaN));
      const P = Math.max(0, d.P - (off ? off.P : 0));
      lv.push({ pwm: p, P, grid });
    });
    lv.sort((a, b) => a.pwm - b.pwm);
    raw[c] = lv;
    const top = lv.filter((x) => x.pwm === 100)[0];
    if (top) top.grid.forEach((v) => { if (Number.isFinite(v) && v > gmax) gmax = v; });
  });
  doc.gmax = gmax;
  colors.forEach((c) => {
    const lv = raw[c];
    if (lv.length < 2) return;
    const ref = lv.filter((x) => x.pwm === 100)[0] || lv[lv.length - 1];
    const f = lv.map((x) => (ref.P > 0 ? x.P / ref.P : 0));
    const levelsOut = lv.map((x, i) => {
      const st = calBand(CAL_XS, x.grid.map((v) => (Number.isFinite(v) ? v : 0)));
      return { pwm: x.pwm, P: calRound(x.P, 4), f: calRound(f[i], 4), peak: st ? calRound(st.peak, 1) : null, centroid: st ? calRound(st.centroid, 1) : null, fwhm: st ? calRound(st.fwhm, 1) : null };
    });
    // curva monótona (f no decreciente) con (0,0) incluido, para invertirla
    const xsP = [0], ysF = [0];
    lv.forEach((x, i) => { if (x.pwm > 0) { xsP.push(x.pwm); ysF.push(Math.max(ysF[ysF.length - 1], f[i])); } });
    const inv = [0];
    for (let m = 1; m <= 10; m++) {
      const target = m / 10;
      let p = xsP[xsP.length - 1];
      if (ysF[ysF.length - 1] < target) p = 100;                                // no alcanza: pleno
      else for (let i = 1; i < xsP.length; i++) {
        if (ysF[i] >= target) { const y0 = ysF[i - 1], y1 = ysF[i]; p = y1 > y0 ? xsP[i - 1] + (target - y0) / (y1 - y0) * (xsP[i] - xsP[i - 1]) : xsP[i]; break; }
      }
      inv.push(clampN(Math.round(p), 0, 100));
    }
    let maxdev = 0;
    lv.forEach((x, i) => { maxdev = Math.max(maxdev, Math.abs(f[i] - x.pwm / 100)); });
    const cs = levelsOut.map((l) => l.centroid).filter((v) => v != null);
    doc.colors[c] = {
      levels: levelsOut, inv, maxdev: calRound(maxdev, 3), shift: cs.length ? calRound(Math.max.apply(null, cs) - Math.min.apply(null, cs), 1) : 0,
      has_ref: !!lv.filter((x) => x.pwm === 100)[0],
      spec: ref.grid.map((v) => (Number.isFinite(v) && gmax > 0 ? Math.round(v / gmax * 1000) : 0)),
    };
  });
  return doc;
}

/* Fracción de la luz de cada LED que ve cada canal: Σ R_k·E_j / Σ E_j  (R normalizada a su pico). */
function calCoverage(sdoc, ldoc, id) {
  const sd = sdoc && sdoc.sensors && sdoc.sensors[id];
  if (!sd || !ldoc) return null;
  const rows = [];
  const specOf = (c) => (c === 'w' ? ['r', 'g', 'b'].filter((k) => ldoc.colors[k]).reduce((a, k) => a.map((v, i) => v + ldoc.colors[k].spec[i]), new Array(CAL_N).fill(0)) : ldoc.colors[c] && ldoc.colors[c].spec);
  ['r', 'g', 'b', 'w'].forEach((c) => {
    const E = specOf(c);
    if (!E) return;
    const tot = E.reduce((a, b) => a + b, 0);
    if (!(tot > 0)) return;
    rows.push({ c, v: sd.resp.map((R) => R.reduce((a, r, i) => a + r / 1000 * E[i], 0) / tot) });
  });
  return rows;
}

// ============================================================ vista
const CalView = {
  built: false, lams: [], idx: 0, pts: [], par: null, active: false, busy: false, last: [], auto: true,
  sensorTab: 0, src: null,
  led: { levels: [5, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100], colors: { r: true, g: true, b: true, w: false }, units: 'µW/cm²/nm', data: {}, steps: [], cur: 0, doc: null },

  // ---------------------------------------------------------------- construcción
  build() {
    const self = this;
    this.elStatus = h('div', {});
    this.elSensor = h('div', {});
    this.elLed = h('div', {});
    this.elCov = h('div', {});
    clear($('v-calibracion')).appendChild(h('div', {},
      h('h1', {}, 'Calibración'),
      h('p', { class: 'muted' }, 'Antes de medir muestras se caracterizan los dos extremos del instrumento: la respuesta espectral de cada canal de los sensores (con un monocromador) y lo que emite realmente el LED para cada valor de PWM (con un espectrómetro calibrado).'),
      this.elStatus,
      h('div', { class: 'card' }, h('h2', {}, '1 · Sensores — monocromador'), this.elSensor),
      h('div', { class: 'card' }, h('h2', {}, '2 · LEDs — espectrómetro de referencia'), this.elLed),
      h('div', { class: 'card' }, h('h2', {}, '3 · Cobertura LED × canal'), this.elCov)));
    this.loadLedLocal();
    this.buildSensor();
    this.buildLed();
    document.addEventListener('keydown', (ev) => {
      if ($('v-calibracion').classList.contains('hidden') || !this.active) return;
      const t = ev.target && ev.target.tagName;
      if (t === 'INPUT' || t === 'SELECT' || t === 'TEXTAREA' || ev.ctrlKey || ev.altKey || ev.metaKey) return;
      if (ev.key === 'Enter') { ev.preventDefault(); self.captureCur('all'); }
      else if (ev.key === 'ArrowRight') { ev.preventDefault(); self.go(self.idx + 1); }
      else if (ev.key === 'ArrowLeft') { ev.preventDefault(); self.go(self.idx - 1); }
    });
    this.built = true;
  },
  async show() {
    if (!this.built) this.build();
    await this.refresh();
  },
  async refresh() {
    try {
      const st = await api('/api/cal/status');
      CAL.status = st;
      this.active = !!st.session.active;
      this.cur = null;
      if (this.active) { this.par = st.session; await this.loadTable(); } else { this.pts = []; this.par = null; }
      await calLoadDocs();
    } catch (e) { fail(e); }
    this.drawStatus(); this.drawSensor(); this.drawLed(); this.drawCov();
  },
  async loadTable() {
    try {
      const t = await api('/api/cal/sensor', { timeout: 30000 });
      this.pts = t.points; this.tbl = t;
      this.setLams(t.start, t.end, t.step);
      this.idx = clampN(+store('cal.idx') || 0, 0, this.lams.length - 1);
    } catch (e) { if (e.status !== 404) fail(e); this.pts = []; }
  },
  setLams(a, b, st) {
    this.lams = [];
    for (let n = a; n <= b; n += st) this.lams.push(n);
  },

  // ---------------------------------------------------------------- estado general
  drawStatus() {
    const st = CAL.status || {}, kv = (k, v, cls) => h('div', { class: 'kv' }, h('b', {}, k), h('span', { class: cls || '' }, v));
    const sd = CAL.sensor, ld = CAL.led, sv = st.saved || {};
    const clr = (kind, label, short) => h('button', { type: 'button', class: 'small danger', onclick: async () => {
      if (!(await confirmDlg('Borrar calibración', '¿Borrar ' + label + ' del equipo?', 'Borrar'))) return;
      try { await post('/api/cal/clear', { kind }); toast('Borrado'); this.refresh(); } catch (e) { fail(e); }
    } }, 'Borrar ' + short);
    clear(this.elStatus).appendChild(h('div', { class: 'card' }, h('h2', {}, 'Estado'),
      st.storage === false ? h('div', { class: 'note bad' }, 'Este firmware no encuentra la partición «calib». Revisá que el proyecto use partitions.csv (CONFIG_PARTITION_TABLE_CUSTOM) y volvé a cargar el equipo: sin esa partición la calibración no se puede guardar.') : null,
      h('div', { class: 'grid' },
        kv('Sensores (curvas)', sd ? 'Calibrados · ' + fdate(sd.ts) : 'Sin calibrar', sd ? '' : 'muted'),
        kv('Tabla cruda del monocromador', sv.valid ? fmt(sv.count) + ' puntos · ' + sv.start + '–' + sv.end + ' nm / ' + sv.step + ' nm' : 'No guardada', sv.valid ? '' : 'muted'),
        kv('LEDs (espectros y potencia)', ld ? 'Caracterizados · ' + fdate(ld.ts) : 'Sin caracterizar', ld ? '' : 'muted'),
        kv('Linealización de LEDs', st.lut && st.lut.saved ? (st.lut.enabled ? 'Activa' : 'Guardada, desactivada') : 'Sin tabla', st.lut && st.lut.saved ? '' : 'muted')),
      h('div', { class: 'row', style: 'margin-top:10px' },
        sd ? clr('sensor_doc', 'las curvas de los sensores', 'curvas') : null, sv.valid ? clr('sensor_raw', 'la tabla cruda del monocromador', 'tabla cruda') : null,
        ld ? clr('led_doc', 'la caracterización de los LEDs', 'LEDs') : null, st.lut && st.lut.saved ? clr('lut', 'la linealización', 'linealización') : null),
      st.max_pct && st.max_pct < 100 ? h('div', { class: 'note warn' }, 'El tope de intensidad del LED está en ' + st.max_pct + ' % (Configuración): los niveles de PWM mayores se recortan y no se podrán caracterizar.') : null));
  },

  // ================================================================ SENSORES
  buildSensor() {
    this.inStart = h('input', { type: 'number', min: 300, max: 1100, step: 1, value: store('cal.start') || 380 });
    this.inEnd = h('input', { type: 'number', min: 300, max: 1100, step: 1, value: store('cal.end') || 1000 });
    this.inStep = calSel(CAL_STEPS.map((s) => [s, s + ' nm']), store('cal.step') || 10);
    this.inAvg = h('input', { type: 'number', min: 1, max: 16, step: 1, value: store('cal.avg') || 5 });
    this.ck = [h('input', { type: 'checkbox', checked: true }), h('input', { type: 'checkbox', checked: true })];
    this.inBw = h('input', { type: 'number', min: 0, max: 100, step: 0.1, value: store('cal.bw') || 0 });
    this.inGo = h('input', { type: 'number', min: 300, max: 1100, step: 1 });
  },
  mask() { return [0, 1].filter((i) => this.ck[i].checked); },
  has(s, nm, dark) { return this.pts.some((p) => p.s === s && (dark ? (p.f & 1) : (!(p.f & 1) && p.n === nm))); },

  drawSensor() {
    const self = this, box = clear(this.elSensor);
    if (!this.active) {
      const sv = (CAL.status && CAL.status.saved) || {};
      const est = () => {
        const a = calNum(this.inStart.value, 380), b = calNum(this.inEnd.value, 1000), s = +this.inStep.value, n = Math.floor((b - a) / s) + 1, k = this.mask().length;
        return n > 0 ? n + ' longitudes de onda × ' + k + ' sensor(es) = ' + n * k + ' capturas' + (n * k + k > 2480 ? ' (demasiadas: el equipo guarda hasta 2500 puntos)' : '') : 'rango inválido';
      };
      const note = h('p', { class: 'muted small' }, est());
      [this.inStart, this.inEnd, this.inStep, this.inAvg, this.ck[0], this.ck[1]].forEach((e) => e.addEventListener('input', () => { note.textContent = est(); }));
      box.appendChild(h('div', { class: 'stack' },
        h('p', {}, 'Se mide cada longitud de onda con el haz del monocromador sobre un sensor y luego sobre el otro, y se avanza al siguiente paso. El equipo guarda la tabla; si se corta la conexión con el celular, la sesión sigue abierta.'),
        h('div', { class: 'fields' },
          h('label', { class: 'f' }, 'Desde (nm)', this.inStart), h('label', { class: 'f' }, 'Hasta (nm)', this.inEnd),
          h('label', { class: 'f' }, 'Paso', this.inStep), h('label', { class: 'f' }, 'Lecturas promediadas', this.inAvg),
          h('label', { class: 'f' }, 'Ancho de banda del monocromador (nm, opcional)', this.inBw)),
        h('div', { class: 'row' }, h('label', { class: 'row' }, this.ck[0], 'AS7343'), h('label', { class: 'row' }, this.ck[1], 'AS7341')),
        note,
        h('div', { class: 'row' },
          h('button', { type: 'button', class: 'primary', onclick: () => this.startSession(false) }, 'Iniciar sesión nueva'),
          sv.valid ? h('button', { type: 'button', onclick: () => this.startSession(true) }, 'Retomar la tabla guardada (' + fmt(sv.count) + ' puntos)') : null),
        this.analysisBox(true)));
      return;
    }

    const p = this.par, total = this.lams.length, sel = [0, 1].filter((i) => (i === 0 ? p.as7343 : p.as7341));
    const nm = this.lams[this.idx], done = this.lams.filter((n) => sel.every((s) => this.has(s, n))).length;
    const darkOk = sel.map((s) => this.has(s, 0, true));
    const cfgTxt = (p.cfg || []).filter((c, i) => sel.indexOf(i) >= 0).map((c) => c.id.toUpperCase() + ': ganancia ' + (GAINS[c.gain] || c.gain) + ', ATIME ' + c.atime + ', ASTEP ' + c.astep).join(' · ');
    const nmIn = h('input', { type: 'number', min: p.start, max: p.end, step: 1, value: nm });

    box.appendChild(h('div', { class: 'stack' },
      h('div', { class: 'note' }, 'Sesión activa: ' + p.start + '–' + p.end + ' nm, paso ' + p.step + ' nm, ' + p.avg + ' lectura(s) por punto. ' + cfgTxt + '. No cambies la configuración de los sensores durante la sesión.'),
      h('div', { class: 'card', style: 'background:var(--panel2);margin:0' },
        h('h3', {}, '0. Referencia de oscuro (haz tapado)'),
        h('div', { class: 'row' }, sel.map((s, k) => h('button', { type: 'button', disabled: this.busy, onclick: () => this.captureDark(s) }, (darkOk[k] ? '✓ ' : '') + 'Oscuro ' + CAL_NAMES[s])))),
      h('div', { style: 'text-align:center' },
        h('div', { class: 'muted small' }, 'Punto ' + (this.idx + 1) + ' de ' + total + ' · completos ' + done),
        h('div', { style: 'font-size:2.4rem;font-weight:700;line-height:1.1' }, fmt(nm) + ' nm'),
        h('div', { class: 'progress', style: 'margin:8px 0' }, h('i', { style: 'width:' + Math.round(100 * done / Math.max(1, total)) + '%' }))),
      h('p', { class: 'muted small' }, 'Poné la longitud de onda en el monocromador, apuntá el haz al sensor y registrá. Atajos de teclado: Enter captura todo y avanza; ← → cambian de punto.'),
      h('div', { class: 'row' },
        sel.map((s) => h('button', { type: 'button', disabled: this.busy, onclick: () => this.captureCur(s) }, (this.has(s, nm) ? '✓ ' : '') + 'Registrar ' + CAL_NAMES[s])),
        sel.length > 1 ? h('button', { type: 'button', class: 'primary', disabled: this.busy, onclick: () => this.captureCur('all') }, 'Registrar ambos') : null),
      h('div', { class: 'row' },
        h('button', { type: 'button', class: 'small', onclick: () => this.go(this.idx - 1) }, '← Anterior'),
        h('button', { type: 'button', class: 'small', onclick: () => this.go(this.idx + 1) }, 'Siguiente →'),
        h('button', { type: 'button', class: 'small', onclick: () => this.go(this.firstMissing()) }, 'Primer faltante'),
        h('label', { class: 'row small' }, h('input', { type: 'checkbox', checked: this.auto, onchange: (ev) => { this.auto = ev.target.checked; } }), 'Avanzar solo al completar'),
        h('span', { class: 'row small' }, 'Ir a', nmIn, h('button', { type: 'button', class: 'small', onclick: () => { const i = this.lams.findIndex((n) => n >= +nmIn.value); this.go(i < 0 ? this.lams.length - 1 : i); } }, 'Ir'))),
      this.lastBox(),
      this.neighbours(sel),
      h('div', { class: 'row' },
        h('button', { type: 'button', class: 'primary', disabled: this.busy, onclick: () => this.saveTable() }, 'Guardar tabla en el equipo'),
        h('button', { type: 'button', onclick: () => this.csvRaw() }, 'Exportar CSV crudo'),
        h('button', { type: 'button', class: 'danger', onclick: () => this.endSession() }, 'Cerrar sesión')),
      this.analysisBox(false)));
  },
  firstMissing() {
    const sel = [0, 1].filter((i) => (i === 0 ? this.par.as7343 : this.par.as7341));
    const i = this.lams.findIndex((n) => !sel.every((s) => this.has(s, n)));
    return i < 0 ? this.idx : i;
  },
  go(i) { this.idx = clampN(i, 0, this.lams.length - 1); store('cal.idx', String(this.idx)); this.drawSensor(); },
  lastBox() {
    if (!this.last.length) return null;
    return h('div', {}, this.last.map((pt) => {
      const meta = META[pt.sensor] || [], dk = this.pts.find((p) => p.s === CAL_IDS.indexOf(pt.sensor) && (p.f & 1));
      const net = pt.v.map((v, i) => v - (dk && !pt.dark ? dk.v[i] : 0)), mx = Math.max.apply(null, net);
      return h('div', {},
        h('h3', {}, CAL_NAMES[CAL_IDS.indexOf(pt.sensor)] + (pt.dark ? ' · oscuro' : ' · ' + fmt(pt.nm) + ' nm')),
        pt.sat ? h('div', { class: 'note bad' }, 'Saturación (≥ ' + fmt(SAT) + ' cuentas): bajá la ganancia o el ATIME/ASTEP en Configuración y reiniciá la sesión.') : null,
        !pt.dark && !pt.sat && mx < 30 ? h('div', { class: 'note warn' }, 'Señal muy baja (máximo ' + fmt(mx) + ' cuentas sobre el oscuro): ¿el haz llega al sensor?') : null,
        h('div', { class: 'vgrid' }, pt.v.map((v, i) => h('div', {}, h('b', {}, (meta[i] && meta[i].n) || i), h('span', { class: v >= SAT ? 'sat' : '' }, fmt(v))))));
    }));
  },
  neighbours(sel) {
    const a = Math.max(0, this.idx - 4), b = Math.min(this.lams.length, this.idx + 5);
    const rows = [];
    for (let i = a; i < b; i++) {
      const n = this.lams[i];
      rows.push(h('tr', { style: i === this.idx ? 'font-weight:700;background:var(--panel2)' : '', onclick: () => this.go(i) },
        h('td', {}, fmt(n) + ' nm'), sel.map((s) => h('td', {}, this.has(s, n) ? '✓' : '·'))));
    }
    return h('div', { class: 'tablewrap' }, h('table', {}, h('thead', {}, h('tr', {}, h('th', {}, 'λ'), sel.map((s) => h('th', {}, CAL_NAMES[s])))), h('tbody', {}, rows)));
  },

  async startSession(resume) {
    const a = Math.round(calNum(this.inStart.value, 380)), b = Math.round(calNum(this.inEnd.value, 1000)), s = +this.inStep.value, avg = Math.round(calNum(this.inAvg.value, 5));
    if (!resume) {
      if (!(b > a) || a < 300 || b > 1100) { toast('Rango inválido (300–1100 nm)', true); return; }
      if (!this.mask().length) { toast('Elegí al menos un sensor', true); return; }
      store('cal.start', String(a)); store('cal.end', String(b)); store('cal.step', String(s)); store('cal.avg', String(avg)); store('cal.bw', String(this.inBw.value));
      store('cal.idx', '0');
    }
    try {
      await post('/api/cal/sensor/start', resume ? { resume: true } : { start: a, end: b, step: s, avg, as7343: this.ck[0].checked, as7341: this.ck[1].checked, ts: Date.now() });
      this.last = []; await this.refresh();
    } catch (e) { fail(e); }
  },
  async endSession() {
    if (!(await confirmDlg('Cerrar sesión', 'Se descarta la sesión en memoria. Lo que no hayas guardado en el equipo se pierde.', 'Cerrar'))) return;
    try { await post('/api/cal/sensor/end'); this.last = []; await this.refresh(); } catch (e) { fail(e); }
  },
  addPoint(pt) {
    const s = CAL_IDS.indexOf(pt.sensor), f = (pt.dark ? 1 : 0) | (pt.sat ? 2 : 0);
    this.pts = this.pts.filter((p) => !(p.s === s && (pt.dark ? (p.f & 1) : (!(p.f & 1) && p.n === pt.nm))));
    this.pts.push({ n: pt.nm, s, f, v: pt.v });
  },
  async captureDark(s) {
    if (this.busy) return;
    this.busy = true; this.drawSensor();
    try {
      const r = await post('/api/cal/sensor/capture', { sensor: CAL_IDS[s], dark: true, nm: 0 }, { timeout: 40000 });
      this.addPoint(r.point); this.last = [r.point]; toast('Oscuro ' + CAL_NAMES[s] + ' registrado');
    } catch (e) { fail(e); }
    this.busy = false; this.drawSensor();
  },
  async captureCur(which) {
    if (this.busy) return;
    const nm = this.lams[this.idx], sel = [0, 1].filter((i) => (i === 0 ? this.par.as7343 : this.par.as7341)), list = which === 'all' ? sel : [which];
    this.busy = true; this.last = []; this.drawSensor();
    try {
      for (const s of list) {
        const r = await post('/api/cal/sensor/capture', { sensor: CAL_IDS[s], dark: false, nm }, { timeout: 40000 });
        this.addPoint(r.point); this.last.push(r.point);
      }
      if (this.auto && sel.every((s) => this.has(s, nm)) && this.idx < this.lams.length - 1) { this.idx++; store('cal.idx', String(this.idx)); }
    } catch (e) { fail(e); }
    this.busy = false; this.drawSensor();
  },
  async saveTable() {
    this.busy = true; this.drawSensor();
    try { await post('/api/cal/sensor/save', {}, { timeout: 20000 }); toast('Tabla guardada en el equipo'); const st = await api('/api/cal/status'); CAL.status = st; this.drawStatus(); }
    catch (e) { fail(e); }
    this.busy = false; this.drawSensor();
  },
  csvRaw() {
    const rows = ['sensor;nm;oscuro;saturado;' + Array.from({ length: 14 }, (_, i) => 'c' + (i + 1)).join(';')];
    this.pts.slice().sort((a, b) => a.s - b.s || (b.f & 1) - (a.f & 1) || a.n - b.n).forEach((p) => rows.push([CAL_NAMES[p.s], p.n, p.f & 1, (p.f & 2) ? 1 : 0].concat(p.v).join(';')));
    const meta = '# gain/atime/astep: ' + (this.tbl ? this.tbl.cfg.map((c) => c.id + '=' + c.gain + '/' + c.atime + '/' + c.astep).join(' ') : '');
    download('calibracion_sensores.csv', new Blob([meta + '\n' + rows.join('\n') + '\n'], { type: 'text/csv;charset=utf-8' }));
  },

  /* Análisis: curvas por canal, tabla y guardado del documento. */
  analysisBox(idle) {
    const sd = this.cur || CAL.sensor;
    const can = this.pts.length > 0 && this.active;
    const srcIn = h('input', { type: 'file', accept: '.csv,.txt,.dat,.tsv', class: 'hidden', onchange: async (ev) => {
      const f = ev.target.files[0]; if (!f) return;
      try { this.src = calParseSpectrum(await f.text()); toast('Corrección de la fuente cargada (' + this.src.length + ' puntos)'); this.drawSensor(); } catch (e) { fail(e); }
    } });
    const out = h('div', { class: 'stack' }, h('h3', {}, 'Resultados'));
    if (can) {
      out.appendChild(h('div', { class: 'row' },
        h('button', { type: 'button', class: 'primary', onclick: () => this.analyze() }, 'Analizar y guardar resultados'),
        h('button', { type: 'button', class: 'small', onclick: () => srcIn.click() }, this.src ? 'Corrección de la fuente ✓' : 'Corrección de la fuente (CSV opcional)'),
        this.src ? h('button', { type: 'button', class: 'small', onclick: () => { this.src = null; this.drawSensor(); } }, 'Quitar corrección') : null, srcIn));
      if (!this.src) out.appendChild(h('p', { class: 'muted small' }, 'La respuesta se calcula como cuentas netas (sin el oscuro) por longitud de onda. Si conocés la potencia relativa que entrega el monocromador en cada λ, cargala (columnas nm, potencia relativa) para corregirla.'));
    }
    if (sd) out.appendChild(this.sensorResults(sd));
    else if (idle) return h('div', { class: 'muted small' }, 'Todavía no hay curvas de sensores guardadas.');
    return out;
  },
  async analyze() {
    try {
      if (!this.tbl || !this.tbl.cfg) { toast('No hay tabla de la sesión', true); return; }
      const tbl = Object.assign({}, this.tbl, { points: this.pts });
      const doc = calDeriveSensor(tbl, { src: this.src, bw: calNum(this.inBw.value, 0) });
      if (!Object.keys(doc.sensors).length) { toast('Faltan puntos: se necesitan al menos 3 longitudes de onda por sensor', true); return; }
      await calPostDoc('sensor', doc);
      try { await post('/api/cal/sensor/save', {}, { timeout: 20000 }); } catch (e) { /* ya estaba guardada o falla aparte */ }
      CAL.sensor = doc; calApplyMeta(); this.cur = doc;
      toast('Calibración de sensores guardada en el equipo');
      const st = await api('/api/cal/status'); CAL.status = st;
      this.drawStatus(); this.drawSensor(); this.drawCov();
    } catch (e) { fail(e); }
  },
  sensorResults(doc) {
    const ids = CAL_IDS.filter((id) => doc.sensors && doc.sensors[id]);
    if (!ids.length) return h('p', { class: 'muted' }, 'Sin datos.');
    if (!ids.includes(CAL_IDS[this.sensorTab])) this.sensorTab = CAL_IDS.indexOf(ids[0]);
    const id = CAL_IDS[this.sensorTab], sd = doc.sensors[id], box = h('div', { class: 'chart' });
    const series = sd.ch.map((c, i) => c.none ? null : { name: c.n, color: wlColor(c.centroid), pts: sd.resp[i].map((v, k) => [calNm(k), v / 1000]).filter((p, k) => sd.resp[i][k] > 0 || (sd.resp[i][k - 1] > 0) || (sd.resp[i][k + 1] > 0)) }).filter(Boolean);
    mountChart(box, (W) => svgLine(W, series, { ymin: 0, ymax: 1.05, ylabel: 'Respuesta relativa', title: 'Respuesta espectral', nodots: true, xmin: 350, xmax: 1000 }));
    const bad = sd.ch.filter((c) => !c.none && !c.fwhm_ok).length;
    return h('div', { class: 'stack' },
      h('div', { class: 'row' }, ids.map((i) => h('button', { type: 'button', class: 'small' + (i === id ? ' primary' : ''), onclick: () => { this.sensorTab = CAL_IDS.indexOf(i); this.drawSensor(); } }, CAL_NAMES[CAL_IDS.indexOf(i)]))),
      h('p', { class: 'muted small' }, 'Ganancia ' + (GAINS[sd.gain] || sd.gain) + ' · tint ' + fmt(sd.tint_ms, 2) + ' ms · ' + sd.pts + ' longitudes de onda · ' + (sd.dark ? 'con oscuro' : 'SIN oscuro') + (doc.src_corr ? ' · fuente corregida' : '') + (doc.bw ? ' · ancho de banda del monocromador ' + doc.bw + ' nm' : '')),
      sd.sat ? h('div', { class: 'note bad' }, 'Hubo puntos saturados: las curvas pueden estar deformadas en el pico.') : null,
      !sd.dark ? h('div', { class: 'note warn' }, 'No se registró el oscuro de este sensor: las curvas incluyen el offset.') : null,
      bad ? h('div', { class: 'note warn' }, bad + ' canal(es) con FWHM poco confiable (banda recortada por el rango medido o paso mayor a la mitad del ancho). Medí con paso más fino o ampliá el rango.') : null,
      box,
      h('div', { class: 'tablewrap' }, h('table', {}, h('thead', {}, h('tr', {}, ['Canal', 'Nominal', 'Pico', 'Centroide', 'FWHM', 'Máx. (cuentas)'].map((t) => h('th', {}, t)))),
        h('tbody', {}, sd.ch.map((c) => c.none ? h('tr', {}, h('td', {}, c.n), h('td', { colspan: 5, class: 'muted' }, 'sin señal')) : h('tr', {},
          h('td', {}, h('i', { class: 'swatch', style: 'background:' + wlColor(c.centroid) }), c.n), h('td', {}, c.nm0 == null ? '—' : fmt(c.nm0)), h('td', {}, fmt(c.peak, 1)), h('td', {}, fmt(c.centroid, 1)),
          h('td', { class: c.fwhm_ok ? '' : 'muted', title: c.fwhm_ok ? '' : 'poco confiable' }, fmt(doc.bw ? c.fwhm_c : c.fwhm, 1) + (c.fwhm_ok ? '' : ' ?')), h('td', {}, fmt(c.max))))))));
  },

  // ================================================================ LEDs
  loadLedLocal() {
    try {
      const j = JSON.parse(store('cal.led') || 'null');
      if (j && j.data) { this.led.data = j.data; this.led.units = j.units || this.led.units; if (j.levels) this.led.levels = j.levels; if (j.colors) this.led.colors = j.colors; }
    } catch (e) { /* sesión local ilegible: se ignora */ }
    this.ledSteps();
  },
  saveLedLocal() {
    const L = this.led;
    try { store('cal.led', JSON.stringify({ units: L.units, levels: L.levels, colors: L.colors, data: L.data })); } catch (e) { /* cuota */ }
  },
  ledSteps() {
    const L = this.led, st = [{ key: 'off', label: 'Apagado (fondo del espectrómetro)', rgb: [0, 0, 0] }];
    ['r', 'g', 'b', 'w'].forEach((c) => {
      if (!L.colors[c]) return;
      L.levels.forEach((p) => st.push({ key: c + '|' + p, label: CAL_CNAME[c] + ' · PWM ' + p + ' %', c, pwm: p, rgb: c === 'w' ? [p, p, p] : [c === 'r' ? p : 0, c === 'g' ? p : 0, c === 'b' ? p : 0] }));
    });
    L.steps = st; L.cur = clampN(L.cur, 0, st.length - 1);
  },
  buildLed() {
    this.inUnits = h('input', { type: 'text', maxlength: 24, value: this.led.units });
    this.inLevels = h('input', { type: 'text', value: this.led.levels.join(',') });
    this.ckC = {};
    ['r', 'g', 'b', 'w'].forEach((c) => { this.ckC[c] = h('input', { type: 'checkbox', checked: !!this.led.colors[c] }); });
  },
  drawLed() {
    const L = this.led, box = clear(this.elLed);
    const loaded = L.steps.filter((s) => L.data[s.key]).length;
    const cur = L.steps[L.cur];
    const fileIn = h('input', { type: 'file', accept: '.csv,.txt,.dat,.tsv,.asc,.spc', class: 'hidden', onchange: async (ev) => { const f = ev.target.files[0]; ev.target.value = ''; if (f) await this.loadFile(L.cur, f); } });
    const multi = h('input', { type: 'file', multiple: true, accept: '.csv,.txt,.dat,.tsv,.asc', class: 'hidden', onchange: async (ev) => {
      const fs = Array.from(ev.target.files).sort((a, b) => a.name.localeCompare(b.name, undefined, { numeric: true })); ev.target.value = '';
      let i = L.cur, ok = 0;
      for (const f of fs) { if (i >= L.steps.length) break; if (await this.loadFile(i, f, true)) ok++; i++; }
      if (ok) { toast(ok + ' espectro(s) asignado(s) en orden desde el paso actual'); this.drawLed(); }
    } });
    box.appendChild(h('div', { class: 'stack' },
      h('p', {}, 'La app enciende cada color con un valor de PWM; con el espectrómetro calibrado medís el LED en la posición donde irá la muestra y cargás el archivo exportado (columnas: longitud de onda en nm y valor). Con eso se obtiene qué emite realmente el LED para cada PWM.'),
      h('div', { class: 'fields' },
        h('label', { class: 'f' }, 'Niveles de PWM (%)', this.inLevels), h('label', { class: 'f' }, 'Unidades del espectrómetro', this.inUnits)),
      h('div', { class: 'row' }, ['r', 'g', 'b', 'w'].map((c) => h('label', { class: 'row' }, this.ckC[c], h('i', { class: 'swatch', style: 'background:' + CAL_COL[c] }), CAL_CNAME[c])),
        h('button', { type: 'button', class: 'small', onclick: () => this.rebuildSteps() }, 'Armar pasos')),
      h('div', { class: 'note' }, 'Incluí el 100 % (es la referencia de la linealización) y dejá el LED apagado en el primer paso para restar la luz ambiente. Con la linealización desactivada el equipo apaga y enciende exactamente el PWM indicado.'),
      h('div', { class: 'progress' }, h('i', { style: 'width:' + Math.round(100 * loaded / Math.max(1, L.steps.length)) + '%' })),
      h('p', { class: 'muted small' }, loaded + ' de ' + L.steps.length + ' espectros cargados · paso actual ' + (L.cur + 1)),
      h('div', { class: 'card', style: 'background:var(--panel2);margin:0' },
        h('h3', {}, 'Paso actual'),
        h('div', { style: 'font-size:1.4rem;font-weight:700' }, cur ? cur.label : '—'),
        h('div', { class: 'led-prev', style: 'margin:8px 0;background:' + (cur ? ledRGB({ r: cur.rgb[0], g: cur.rgb[1], b: cur.rgb[2] }) : '#000') }),
        h('div', { class: 'row' },
          h('button', { type: 'button', class: 'primary', onclick: () => this.ledOn(cur) }, 'Encender este paso'),
          h('button', { type: 'button', onclick: () => fileIn.click() }, L.data[cur && cur.key] ? 'Reemplazar espectro' : 'Cargar espectro'),
          h('button', { type: 'button', class: 'small', onclick: () => this.ledStep(-1) }, '← Anterior'),
          h('button', { type: 'button', class: 'small', onclick: () => this.ledStep(1) }, 'Siguiente →'),
          h('button', { type: 'button', class: 'small danger', onclick: () => this.ledOff() }, 'Apagar LED'), fileIn),
        L.data[cur && cur.key] ? h('p', { class: 'small', style: 'margin:8px 0 0' }, '✓ ' + L.data[cur.key].file + ' · ' + L.data[cur.key].range + ' nm · potencia integrada ' + fmt(L.data[cur.key].P, 3) + ' ' + L.units) : null),
      h('div', { class: 'row' }, h('button', { type: 'button', class: 'small', onclick: () => multi.click() }, 'Cargar varios archivos (en orden, desde el paso actual)'), multi,
        h('button', { type: 'button', class: 'small danger', onclick: () => this.ledReset() }, 'Descartar datos cargados')),
      h('div', { class: 'list', style: 'max-height:300px;overflow:auto;border:1px solid var(--line);border-radius:8px;padding:0 8px' }, L.steps.map((s, i) => h('div', { class: 'item' + (i === L.cur ? ' sel' : ''), onclick: () => { L.cur = i; this.drawLed(); }, style: 'cursor:pointer' },
        h('div', { class: 'grow' }, h('b', {}, s.label), L.data[s.key] ? h('span', { class: 'muted small' }, ' · ' + L.data[s.key].file) : null),
        h('span', { class: L.data[s.key] ? '' : 'muted' }, L.data[s.key] ? '✓' : '—')))),
      h('div', { class: 'row' }, h('button', { type: 'button', class: 'primary', disabled: !loaded, onclick: () => this.ledAnalyze() }, 'Calcular calibración de LEDs')),
      this.ledResults()));
  },
  rebuildSteps() {
    const L = this.led, lv = this.inLevels.value.split(/[;, ]+/).map((s) => Math.round(calNum(s, NaN))).filter((n) => n > 0 && n <= 100);
    const uniq = Array.from(new Set(lv)).sort((a, b) => a - b);
    if (!uniq.length) { toast('Ingresá al menos un nivel entre 1 y 100', true); return; }
    L.levels = uniq; L.units = this.inUnits.value.trim() || 'u.a.';
    ['r', 'g', 'b', 'w'].forEach((c) => { L.colors[c] = this.ckC[c].checked; });
    if (!['r', 'g', 'b', 'w'].some((c) => L.colors[c])) { toast('Elegí al menos un color', true); return; }
    this.ledSteps(); this.saveLedLocal(); this.drawLed();
  },
  async ledOn(s) {
    if (!s) return;
    try { await post('/api/led', { r: s.rgb[0], g: s.rgb[1], b: s.rgb[2], raw: true }); toast('LED encendido: ' + s.label); } catch (e) { fail(e); }
  },
  async ledOff() { try { await post('/api/led', { r: 0, g: 0, b: 0, raw: true }); } catch (e) { fail(e); } },
  async ledStep(d) {
    const L = this.led; L.cur = clampN(L.cur + d, 0, L.steps.length - 1); this.drawLed();
    await this.ledOn(L.steps[L.cur]);
  },
  ledReset() {
    confirmDlg('Descartar', 'Se borran los espectros cargados en este navegador (no los guardados en el equipo).', 'Descartar').then((ok) => {
      if (!ok) return; this.led.data = {}; this.led.doc = null; this.saveLedLocal(); this.drawLed();
    });
  },
  async loadFile(i, f, quiet) {
    const L = this.led, s = L.steps[i];
    try {
      const pts = calParseSpectrum(await f.text());
      const grid = calToGrid(pts), P = calTrapz(pts.filter((p) => p[0] >= CAL_GRID.from - 2.5 && p[0] <= CAL_GRID.to + 2.5));
      L.data[s.key] = { file: f.name, P: calRound(P, 5), range: Math.round(pts[0][0]) + '–' + Math.round(pts[pts.length - 1][0]), grid: grid.map((v) => (Number.isFinite(v) ? Number(v.toPrecision(5)) : null)) };
      this.saveLedLocal();
      if (!quiet) { toast('Cargado: ' + f.name); this.drawLed(); }
      return true;
    } catch (e) { toast((s ? s.label + ': ' : '') + e.message, true); return false; }
  },
  ledAnalyze() {
    const L = this.led, data = {};
    for (const k in L.data) data[k] = { file: L.data[k].file, P: L.data[k].P, grid: L.data[k].grid.map((v) => (v == null ? NaN : v)) };
    const cols = ['r', 'g', 'b', 'w'].filter((c) => L.colors[c]);
    const doc = calDeriveLed(data, L.levels, cols, L.units);
    if (!Object.keys(doc.colors).length) { toast('Cargá al menos dos niveles de PWM de un color', true); return; }
    L.doc = doc; this.drawLed();
  },
  ledResults() {
    const d = this.led.doc || CAL.led;
    if (!d) return null;
    const cols = ['r', 'g', 'b', 'w'].filter((c) => d.colors[c]);
    const boxP = h('div', { class: 'chart' }), boxS = h('div', { class: 'chart' });
    const sP = cols.map((c) => ({ name: CAL_CNAME[c], color: CAL_COL[c], pts: d.colors[c].levels.map((l) => [l.pwm, l.f]) }));
    sP.push({ name: 'Ideal (lineal)', color: '#8b95a3', pts: [[0, 0], [100, 1]] });
    mountChart(boxP, (W) => svgLine(W, sP, { ymin: 0, xmin: 0, xmax: 100, ymax: 1.1, xlabel: 'PWM (%)', ylabel: 'Potencia óptica relativa', title: 'Potencia vs PWM', nodots: false }));
    const sS = cols.map((c) => ({ name: CAL_CNAME[c], color: CAL_COL[c], pts: d.colors[c].spec.map((v, i) => [calNm(i), v / 1000]).filter((p, i, a) => p[1] > 0.002 || (a[i - 1] && a[i - 1][1] > 0.002) || (a[i + 1] && a[i + 1][1] > 0.002)) }));
    mountChart(boxS, (W) => svgLine(W, sS, { ymin: 0, ymax: 1.05, xlabel: 'Longitud de onda (nm)', ylabel: 'Intensidad relativa (100 % de PWM)', title: 'Espectro de los LEDs', nodots: true }));
    const pend = this.led.doc && this.led.doc !== CAL.led;
    const lutBtn = h('button', { type: 'button', class: 'primary', onclick: () => this.ledSave(false) }, 'Guardar en el equipo');
    return h('div', { class: 'stack' }, h('h3', {}, 'Resultados' + (pend ? ' (sin guardar)' : ' (guardados)')),
      h('div', { class: 'tablewrap' }, h('table', {}, h('thead', {}, h('tr', {}, ['Color', 'Pico (nm)', 'Centroide (nm)', 'FWHM (nm)', 'Desvío de linealidad', 'Corrimiento del centroide'].map((t) => h('th', {}, t)))),
        h('tbody', {}, cols.map((c) => {
          const top = d.colors[c].levels[d.colors[c].levels.length - 1];
          return h('tr', {}, h('td', {}, h('i', { class: 'swatch', style: 'background:' + CAL_COL[c] }), CAL_CNAME[c]), h('td', {}, fmt(top.peak, 1)), h('td', {}, fmt(top.centroid, 1)), h('td', {}, fmt(top.fwhm, 1)),
            h('td', {}, fmt(d.colors[c].maxdev * 100, 1) + ' %'), h('td', {}, fmt(d.colors[c].shift, 1) + ' nm'));
        })))),
      cols.some((c) => !d.colors[c].has_ref) ? h('div', { class: 'note warn' }, 'Falta el nivel de 100 % en algún color: la potencia se normaliza al nivel más alto cargado y la linealización no cubre todo el rango.') : null,
      boxP, boxS,
      h('div', { class: 'tablewrap' }, h('table', {}, h('thead', {}, h('tr', {}, [h('th', {}, 'Potencia pedida')].concat(Array.from({ length: 11 }, (_, k) => h('th', {}, k * 10 + ' %'))))),
        h('tbody', {}, ['r', 'g', 'b'].filter((c) => d.colors[c]).map((c) => h('tr', {}, [h('td', {}, 'PWM ' + CAL_CNAME[c])].concat(d.colors[c].inv.map((v) => h('td', {}, String(v))))))))),
      h('p', { class: 'muted small' }, 'La tabla indica qué PWM hay que aplicar para obtener cada fracción de la potencia óptica a PWM 100 %. Con la linealización activa, los pasos de la secuencia (en %) pasan a ser potencia óptica relativa y no ciclo de trabajo.'),
      h('div', { class: 'row' }, lutBtn,
        h('button', { type: 'button', onclick: () => this.ledSave(true) }, 'Guardar y activar linealización'),
        h('button', { type: 'button', class: 'small', onclick: () => this.ledCsv(d) }, 'Exportar CSV')));
  },
  async ledSave(activate) {
    const d = this.led.doc || CAL.led;
    try {
      if (this.led.doc) { await calPostDoc('led', d); CAL.led = d; }
      const c = d.colors, t = (k) => (c[k] ? c[k].inv.join(',') : '0,10,20,30,40,50,60,70,80,90,100');
      await post('/api/cal/led/lut', { enabled: !!activate, r: t('r'), g: t('g'), b: t('b') });
      toast(activate ? 'Guardado. Linealización activa' : 'Guardado en el equipo (linealización sin activar)');
      this.led.doc = null; await this.refresh();
    } catch (e) { fail(e); }
  },
  ledCsv(d) {
    const rows = ['color;pwm;potencia (' + d.units + ');fraccion;pico_nm;centroide_nm;fwhm_nm'];
    Object.keys(d.colors).forEach((c) => d.colors[c].levels.forEach((l) => rows.push([CAL_CNAME[c], l.pwm, l.P, l.f, l.peak, l.centroid, l.fwhm].join(';'))));
    download('calibracion_leds.csv', new Blob([rows.join('\n') + '\n'], { type: 'text/csv;charset=utf-8' }));
  },

  // ================================================================ cobertura
  drawCov() {
    const box = clear(this.elCov);
    if (!CAL.sensor || !CAL.led) { box.appendChild(h('p', { class: 'muted' }, 'Aparece cuando están calibrados los sensores y los LEDs: indica qué fracción de la luz de cada LED ve cada canal, o sea con qué pasos de la secuencia se puede medir cada longitud de onda.')); return; }
    box.appendChild(h('p', { class: 'muted small' }, 'Fracción de la luz de cada LED que detecta cada canal (respuesta del canal × espectro del LED). Por debajo de 5 % el canal casi no recibe luz de ese paso.'));
    CAL_IDS.forEach((id, si) => {
      const rows = calCoverage(CAL.sensor, CAL.led, id), sd = CAL.sensor.sensors[id];
      if (!rows) return;
      box.appendChild(h('h3', {}, CAL_NAMES[si]));
      box.appendChild(h('div', { class: 'tablewrap' }, h('table', {}, h('thead', {}, h('tr', {}, [h('th', {}, '')].concat(sd.ch.map((c) => h('th', {}, c.n + (c.centroid ? ' ' + Math.round(c.centroid) : '')))))),
        h('tbody', {}, rows.map((r) => h('tr', {}, [h('td', {}, h('i', { class: 'swatch', style: 'background:' + CAL_COL[r.c] }), CAL_CNAME[r.c])].concat(r.v.map((v) => h('td', { style: 'background:rgba(11,110,153,' + (Math.min(1, v) * 0.55).toFixed(2) + ');' + (v < 0.05 ? 'color:var(--muted)' : '') }, fmt(v * 100, 0) + '%')))))))));
    });
  },
};
