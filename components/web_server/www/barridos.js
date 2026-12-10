'use strict';
/*
 * Vista "Barridos": casos de uso 1 y 2 guiados desde el navegador (el equipo ejecuta la secuencia, ver meas_run).
 *  1. Barrido de LEDs: R, G y B de 0 a 100 % en pasos programables, un sensor por vez (el slider se cambia a mano).
 *  2. Barrido para la sonda comercial: el equipo enciende cada condición y espera; la lectura se hace a mano.
 *  3. Monocromador: está en Calibración → Sensores (sin LED).
 * Se carga antes que app.js; usa sus utilidades (h, api, post, fail, toast, fmt, clear, $) al ejecutarse.
 */
const BAR_IDS = ['as7343', 'as7341'];
const BAR_NAMES = { as7343: 'AS7343', as7341: 'AS7341' };
const BAR_COL = ['Rojo', 'Verde', 'Azul'];

const BarView = {
  built: false, st: null, rowsShown: 0, timer: null, tbody: null, mode: 'led',

  build() {
    this.built = true;
    this.elCfg = h('div', {});
    this.elRun = h('div', {});
    this.elForm = h('div', {});
    this.elRows = h('div', {});
    clear($('v-barridos')).appendChild(h('div', {},
      h('h1', {}, 'Barridos'),
      h('p', { class: 'muted' }, 'Secuencias de iluminación R, G y B de 0 a 100 % en pasos programables. El equipo enciende cada condición y registra las cuentas crudas (sin normalizar) de los sensores. El cambio de sensor en el slider lo hacés vos.'),
      h('div', { class: 'card' }, h('h2', {}, 'Condiciones de registro de los sensores'), this.elCfg),
      h('div', { class: 'card' }, h('h2', {}, 'Nuevo barrido'), this.elForm),
      h('div', { class: 'card' }, h('h2', {}, 'Estado'), this.elRun),
      h('div', { class: 'card' }, h('h2', {}, 'Registro'), this.elRows)));
    this.buildForm();
    document.addEventListener('keydown', (ev) => {
      if ($('v-barridos').classList.contains('hidden') || !this.st) return;
      const t = ev.target && ev.target.tagName;
      if (t === 'INPUT' || t === 'SELECT' || t === 'TEXTAREA' || ev.ctrlKey || ev.altKey || ev.metaKey) return;
      if (this.st.state === 'wait_step' || this.st.state === 'wait_slider') {
        if (ev.key === 'Enter') { ev.preventDefault(); this.cmd('next'); }
        else if (ev.key === 'ArrowLeft' && this.st.state === 'wait_step') { ev.preventDefault(); this.cmd('back'); }
      }
    });
  },

  show() {
    if (!this.built) this.build();
    this.rowsShown = 0; this.tbody = null;
    clearInterval(this.timer);
    this.tick();
    this.timer = setInterval(() => this.tick(), 600);
  },

  buildForm() {
    const num = (v, min, max, step) => h('input', { type: 'number', value: v, min, max, step: step || 1, inputmode: 'numeric' });
    this.fMode = h('select', { onchange: () => { this.mode = this.fMode.value; this.syncForm(); } },
      h('option', { value: 'led' }, '1 · Medir LEDs con los sensores'),
      h('option', { value: 'probe' }, '2 · Iluminar y medir con la sonda comercial'));
    this.fStep = num(store('bar.step') || 10, 1, 50);
    this.fSens = h('select', {}, h('option', { value: 'both' }, 'Ambos (uno después del otro)'),
      h('option', { value: 'as7343' }, 'Solo AS7343'), h('option', { value: 'as7341' }, 'Solo AS7341'));
    this.fAvg = num(store('bar.avg') || 4, 1, 32);
    this.fSettle = num(store('bar.settle') || 150, 0, 5000, 10);
    this.lbl = (t, el) => h('label', { class: 'f' }, t, el);
    this.fSens.parentWrap = this.lbl('Sensores', this.fSens);
    this.fAvg.parentWrap = this.lbl('Promedios por punto', this.fAvg);
    this.fSettle.parentWrap = this.lbl('Espera tras encender (ms)', this.fSettle);
    this.fCount = h('div', { class: 'muted small' });
    this.bStart = h('button', { type: 'button', class: 'primary', onclick: () => this.start() }, 'Iniciar');
    this.elForm.appendChild(h('div', {},
      h('div', { class: 'fields' },
        this.lbl('Tipo de barrido', this.fMode),
        this.lbl('Paso (% de PWM)', this.fStep),
        this.fSens.parentWrap, this.fAvg.parentWrap, this.fSettle.parentWrap),
      this.fCount, h('div', { style: 'height:8px' }), this.bStart,
      h('p', { class: 'muted small' }, 'Monocromador (sin LED): Calibración → Sensores.')));
    this.fStep.addEventListener('input', () => this.syncForm());
    this.syncForm();
  },

  planLen() {
    const s = Math.max(1, Math.min(50, parseInt(this.fStep.value, 10) || 10));
    return 3 * (Math.ceil(100 / s) + 1);
  },

  syncForm() {
    const probe = this.mode === 'probe';
    [this.fSens.parentWrap, this.fAvg.parentWrap].forEach((e) => { e.style.display = probe ? 'none' : ''; });
    const n = this.planLen();
    const ns = probe ? 1 : (this.fSens.value === 'both' ? 2 : 1);
    this.fCount.textContent = n + ' condiciones' + (probe ? ' (se mide cada una a mano con la sonda)' : ' por sensor · ' + (n * ns) + ' filas en total (máximo 700)');
  },

  async tick() {
    if ($('v-barridos').classList.contains('hidden')) { clearInterval(this.timer); return; }
    try {
      const st = await api('/api/meas/status');
      this.st = st;
      this.drawCfg(st); this.drawRun(st);
      this.bStart.disabled = st.busy;
      await this.pullRows(st);
    } catch (e) { /* reintenta en el próximo ciclo */ }
  },

  drawCfg(st) {
    const key = JSON.stringify(st.cfg);
    if (key === this.cfgKey && this.elCfg.firstChild) return;
    this.cfgKey = key;
    const box = h('div', { class: 'fields' });
    st.cfg.forEach((c) => {
      const mx = c.id === 'as7341' ? 10 : 12;
      const ig = h('input', { type: 'number', min: 0, max: mx, value: c.gain });
      const ia = h('input', { type: 'number', min: 0, max: 255, value: c.atime });
      const is = h('input', { type: 'number', min: 0, max: 65534, value: c.astep });
      const info = h('div', { class: 'muted small' }, 'Ganancia ×' + fmt(c.gain_x, 1) + ' · Tint ' + fmt(c.tint_ms, 2) + ' ms');
      const save = h('button', { type: 'button', class: 'small', disabled: st.busy, onclick: async () => {
        const b = {};
        b['sensor.' + c.id + '.gain'] = parseInt(ig.value, 10);
        b['sensor.' + c.id + '.atime'] = parseInt(ia.value, 10);
        b['sensor.' + c.id + '.astep'] = parseInt(is.value, 10);
        try { await post('/api/config', b); toast(BAR_NAMES[c.id] + ': condiciones guardadas'); this.cfgKey = ''; this.tick(); } catch (e) { fail(e); }
      } }, 'Aplicar');
      box.appendChild(h('div', {}, h('b', {}, BAR_NAMES[c.id]),
        h('label', { class: 'f' }, 'Ganancia (0–' + mx + ')', ig), h('label', { class: 'f' }, 'ATIME', ia), h('label', { class: 'f' }, 'ASTEP', is), info, save));
    });
    clear(this.elCfg).appendChild(box);
  },

  drawRun(st) {
    const el = clear(this.elRun);
    const sname = BAR_NAMES[st.sensor] || '';
    const pct = st.total ? Math.round(100 * st.i / st.total) : 0;
    const cond = st.total ? 'Condición ' + st.i + '/' + st.total + ' · ' + BAR_COL[st.color] + ' ' + st.pwm[st.color] + ' % (PWM R/G/B = ' + st.pwm.join('/') + ')' : '';
    const bar = h('div', { class: 'progress' }, h('i', { style: 'width:' + pct + '%' }));
    const btn = (t, f, cls) => h('button', { type: 'button', class: cls || '', onclick: f }, t);
    if (st.state === 'idle') { el.appendChild(h('p', { class: 'muted' }, 'Sin barrido en curso.')); return; }
    if (st.state === 'wait_slider') {
      el.appendChild(h('div', {},
        h('div', { class: 'note warn' }, st.msg), h('p', { class: 'muted small' }, 'Cuando el slider esté en posición, confirmá (Enter).'),
        h('div', { class: 'row' }, btn('Continuar', () => this.cmd('next'), 'primary'), btn('Cancelar', () => this.cmd('cancel'), 'danger'))));
    } else if (st.state === 'running') {
      el.appendChild(h('div', {}, h('p', {}, h('b', {}, st.msg), ' — ', cond), bar, h('div', { style: 'height:8px' }),
        btn('Cancelar', () => this.cmd('cancel'), 'danger')));
    } else if (st.state === 'wait_step') {
      el.appendChild(h('div', {},
        h('div', { class: 'note' }, st.msg), h('p', {}, cond), bar,
        h('p', { class: 'muted small' }, 'Medí con la sonda y guardá el espectro; después pasá al siguiente (Enter = siguiente, ← = atrás).'),
        h('div', { class: 'row' }, btn('Atrás', () => this.cmd('back')), btn('Siguiente', () => this.cmd('next'), 'primary'), btn('Terminar', () => this.cmd('cancel'), 'danger'))));
    } else {
      const ok = st.state === 'done';
      el.appendChild(h('div', {}, h('div', { class: 'note ' + (ok ? 'ok' : (st.state === 'error' ? 'bad' : 'warn')) }, st.msg || st.state),
        st.mode === 'led' && st.rows ? h('a', { class: 'btn', href: '/api/meas/csv', download: 'barrido_leds.csv' }, 'Descargar CSV (' + st.rows + ' filas)') : null));
    }
  },

  async pullRows(st) {
    if (st.mode !== 'led') { if (!st.rows && this.rowsShown) { clear(this.elRows); this.rowsShown = 0; this.tbody = null; } if (!this.tbody) this.drawRowsEmpty(); return; }
    if (st.rows < this.rowsShown) { this.rowsShown = 0; this.tbody = null; }
    if (!this.tbody) this.buildTable();
    let guard = 0;
    while (this.rowsShown < st.rows && guard++ < 10) {
      const d = await api('/api/meas/rows?from=' + this.rowsShown, { timeout: 10000 });
      if (!d.rows.length) break;
      d.rows.forEach((r) => {
        const tr = h('tr', {}, h('td', {}, r.i + 1), h('td', {}, BAR_NAMES[r.sensor] || r.sensor),
          h('td', {}, r.pwm_r + '/' + r.pwm_g + '/' + r.pwm_b), h('td', {}, r.sat ? 'sí' : ''),
          h('td', { class: 'mono' }, r.v.join(' ')));
        this.tbody.insertBefore(tr, this.tbody.firstChild);
        while (this.tbody.childNodes.length > 60) this.tbody.removeChild(this.tbody.lastChild);
      });
      this.rowsShown += d.rows.length;
    }
    this.cnt.textContent = this.rowsShown + ' filas (se muestran las últimas 60)';
  },
  drawRowsEmpty() {
    this.tbody = null;
    clear(this.elRows).appendChild(h('p', { class: 'muted' }, 'El barrido para la sonda no registra datos en el equipo.'));
  },
  buildTable() {
    this.tbody = h('tbody', {});
    this.cnt = h('div', { class: 'muted small' });
    clear(this.elRows).appendChild(h('div', {}, this.cnt,
      h('div', { class: 'tablewrap' }, h('table', {},
        h('thead', {}, h('tr', {}, ['#', 'Sensor', 'PWM R/G/B', 'Sat.', 'Cuentas por canal'].map((t) => h('th', {}, t)))), this.tbody))));
  },

  async start() {
    const body = { mode: this.mode, step: parseInt(this.fStep.value, 10), sensor: this.fSens.value,
      avg: parseInt(this.fAvg.value, 10), settle_ms: parseInt(this.fSettle.value, 10) };
    store('bar.step', body.step); store('bar.avg', body.avg); store('bar.settle', body.settle_ms);
    try { await post('/api/meas/start', body); this.rowsShown = 0; this.tbody = null; toast('Barrido iniciado'); this.tick(); } catch (e) { fail(e); }
  },
  async cmd(c) { try { await post('/api/meas/' + c); this.tick(); } catch (e) { fail(e); } },
};
