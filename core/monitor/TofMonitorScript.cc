#include "monitor/TofMonitorScript.hh"

namespace nda::monitor {

const char* TofMonitorScript() {
  return R"JS(import { histogramMoments } from './tof-statistics.mjs';

const INTERVAL = 30000;
const FIT_RANGE_LOW = -15;
const FIT_RANGE_HIGH = 0;
const SUMS = ['fEntries', 'fTsumw', 'fTsumw2', 'fTsumwx', 'fTsumwx2'];

function isBlackTofRow(row) {
  if (typeof row?.key !== 'string' ||
      !/(?:^|\/)Channels\/[^/]+\/(?:leading_minus_sc[12]_pair|leading_minus_mrpc[012]_pair)\/ch[0-9]+$/.test(row.key))
    return false;
  return row.hist?.fName === row.key.slice(row.key.lastIndexOf('/') + 1) && !!row.hist.fArray;
}

function arrayValues(value) {
  if (Array.isArray(value) || ArrayBuffer.isView(value)) return Array.from(value);
  if (value && (Array.isArray(value.fArray) || ArrayBuffer.isView(value.fArray))) return Array.from(value.fArray);
  if (value && (Array.isArray(value.arr) || ArrayBuffer.isView(value.arr))) return Array.from(value.arr);
  return [];
}

function snapshot(hist) {
  const axis = hist.fXaxis || {};
  const copy = {
    _typename: hist._typename, fName: hist.fName, fTitle: hist.fTitle,
    fArray: arrayValues(hist.fArray),
    fXaxis: { fNbins: axis.fNbins, fXmin: axis.fXmin, fXmax: axis.fXmax,
              fXbins: arrayValues(axis.fXbins), fBits: axis.fBits || 0,
              fFirst: axis.fFirst, fLast: axis.fLast }
  };
  for (const key of SUMS) copy[key] = hist[key];
  return copy;
}

function sameGeometry(a, b) {
  if (!a || !b || a.fArray.length !== b.fArray.length) return false;
  for (const key of ['fNbins', 'fXmin', 'fXmax', 'fBits', 'fFirst', 'fLast'])
    if (a.fXaxis[key] !== b.fXaxis[key]) return false;
  if (a.fXaxis.fXbins.length !== b.fXaxis.fXbins.length) return false;
  return a.fXaxis.fXbins.every((value, i) => value === b.fXaxis.fXbins[i]);
}

function sameHistogram(a, b) {
  return sameGeometry(a, b) && SUMS.every(key => a[key] === b[key]) &&
         a.fArray.every((value, i) => value === b.fArray[i]);
}

function changedEpoch(a, b) {
  if (!a) return false;
  if (!sameGeometry(a, b)) return true;
  if (Number.isFinite(a.fEntries) && Number.isFinite(b.fEntries) && b.fEntries < a.fEntries - 1e-6)
    return true;
  return b.fArray.some((value, i) => value < a.fArray[i] - 1e-6);
}

function number(value) {
  return Number.isFinite(value) ? value.toFixed(3) : '--';
}

// The caller supplies canonical source keys after applying its browser baseline.
export function createTofMonitor(options = {}) {
  const doc = options.document || globalThis.document;
  const now = options.now || (() => Date.now());
  const repeat = options.setInterval || globalThis.setInterval;
  const stop = options.clearInterval || globalThis.clearInterval;
  const makeWorker = options.workerFactory || (() =>
    new Worker(new URL('./tof-statistics.mjs', import.meta.url), { type: 'module' }));
  const records = new Map(), views = new Map();
  let painter = null, basis = null, basisKey = null, timer = null;
  let worker = null, workerFailed = false, active = null, serial = 0;
  let visible = new Set(), panel = null, drawing = null, oldRight = '', oldRightPriority = '';
  let renderKey = '', disposed = false;

  function resize() { painter?.checkResize?.(); }

  function removePanel() {
    if (!panel) return;
    panel.remove();
    panel = null;
    if (drawing) {
      if (oldRight) drawing.style.setProperty('right', oldRight, oldRightPriority);
      else drawing.style.removeProperty('right');
    }
    drawing = null;
    renderKey = '';
    resize();
  }

  function drawingElement() {
    const display = painter?.getDisplay?.();
    const dom = display?.getDom?.();
    return (typeof dom === 'string' ? doc?.getElementById(dom) : dom) ||
           display?.selectDom?.()?.node?.();
  }

  function ensurePanel() {
    const target = drawingElement();
    if (!target?.parentElement) return false;
    if (target !== drawing) removePanel();
    if (panel) return true;
    drawing = target;
    oldRight = drawing.style.getPropertyValue('right');
    oldRightPriority = drawing.style.getPropertyPriority('right');
    const width = Math.max(180, Math.min(350, Math.round(drawing.parentElement.clientWidth * 0.30)));
    const base = oldRight && oldRight !== 'auto' ? oldRight : '0px';
    panel = doc.createElement('section');
    panel.className = 'nda-tof-statistics';
    panel.setAttribute('aria-label', 'Black TOF statistics');
    panel.style.cssText = 'position:absolute;top:0;bottom:0;overflow:auto;box-sizing:border-box;' +
      'padding:10px;background:#f7f8fa;color:#202124;border-left:1px solid #cbd0d6;' +
      'font:12px/1.45 sans-serif;';
    panel.style.width = `${width}px`;
    panel.style.right = base;
    drawing.style.setProperty('right', `calc(${base} + ${width}px)`);
    drawing.parentElement.appendChild(panel);
    resize();
    return true;
  }

  function textElement(tag, text, parent) {
    const element = doc.createElement(tag);
    element.textContent = text;
    parent.appendChild(element);
    return element;
  }

  function render() {
    const rows = [...visible].map(key => records.get(key)).filter(Boolean);
    if (!rows.length) { removePanel(); return; }
    if (!ensurePanel()) return;
    const key = JSON.stringify([basisKey, workerFailed, rows.map(row =>
      [row.key, row.revision, row.moments, row.fit, row.fitAt, row.pending])]);
    if (key === renderKey) return;
    renderKey = key;
    const scroll = panel.scrollTop;
    panel.replaceChildren();
    textElement('strong', 'Black TOF statistics', panel);
    textElement('div', basis?.since ? `Since browser reset ${basis.since}` : 'Cumulative distribution', panel);
    textElement('div', 'Gaussian + constant fit: at most once per 30 s', panel).style.color = '#626971';
    textElement('div', `Fit range: ${number(FIT_RANGE_LOW)} to ${number(FIT_RANGE_HIGH)} ns`, panel);
    for (const row of rows) {
      const block = doc.createElement('div');
      block.style.cssText = 'border-top:1px solid #d6dbe1;margin-top:9px;padding-top:7px;';
      panel.appendChild(block);
      const name = textElement('div', row.hist.fTitle?.split(';')[0] || row.hist.fName || row.key, block);
      name.title = row.key;
      name.style.cssText = 'font-weight:bold;overflow-wrap:anywhere;';
      textElement('div', row.key.split('/').slice(-2).join('/'), block).style.color = '#626971';
      textElement('div', `Entries: ${Number.isFinite(row.moments.entries) ? row.moments.entries : '--'}`, block);
      textElement('div', `Mean: ${number(row.moments.mean)} ns`, block);
      textElement('div', `StdDev: ${number(row.moments.stddev)} ns`, block);
      if (row.fit?.status === 'ok' && Number.isFinite(row.fit.mean) && Number.isFinite(row.fit.sigma)) {
        textElement('div', `Gaussian mean: ${number(row.fit.mean)} ns`, block);
        textElement('div', `Gaussian sigma: ${number(row.fit.sigma)} ns`, block);
        textElement('div', `Fit data: ${new Date(row.fitAt).toLocaleTimeString()}`, block);
      } else {
        const message = workerFailed ? 'Worker unavailable' : row.fit?.message || row.fit?.status || 'Waiting';
        textElement('div', `Gaussian fit: ${message}`, block);
      }
      if (row.pending) textElement('div', 'Fitting current data...', block);
    }
    panel.scrollTop = scroll;
  }

  function unavailable() {
    worker?.terminate();
    worker = null;
    workerFailed = true;
    if (active) {
      const row = records.get(active.key);
      if (row) row.pending = false;
    }
    active = null;
    render();
  }

  function ensureWorker() {
    if (worker || workerFailed) return worker;
    try {
      worker = makeWorker();
      if (!worker) throw new Error('Worker unavailable');
      const instance = worker;
      worker.onmessage = event => {
        if (worker !== instance) return;
        const job = active;
        if (!job || event.data?.id !== job.id) return;
        active = null;
        const row = records.get(job.key);
        if (row) {
          row.pending = false;
          row.fit = event.data.result || { status: 'failed', message: 'No fit result' };
          row.fitAt = job.at;
        }
        refresh();
      };
      worker.onerror = () => { if (worker === instance) unavailable(); };
      worker.onmessageerror = worker.onerror;
    } catch (_) { unavailable(); }
    return worker;
  }

  function fitNext() {
    if (disposed || doc?.hidden || active || workerFailed) return;
    const time = now();
    for (const key of visible) {
      const row = records.get(key);
      if (!row || row.attemptRevision === row.revision ||
          (row.attemptAt !== null && time - row.attemptAt < INTERVAL)) continue;
      if (!ensureWorker()) return;
      const id = ++serial;
      row.attemptRevision = row.revision;
      row.attemptAt = time;
      row.pending = true;
      active = { id, key, at: time };
      try { worker.postMessage({ id, hist: row.hist }); }
      catch (_) { unavailable(); }
      break;
    }
  }

  function refresh() {
    if (disposed) return;
    visible = new Set();
    painter?.getDisplay?.()?.forEachPainter?.(current => {
      const view = views.get(current.getItemName?.());
      if (view) for (const key of view) visible.add(key);
    }, true);
    fitNext();
    render();
  }

  function clear() {
    worker?.terminate();
    worker = null;
    workerFailed = false;
    active = null;
    records.clear();
    views.clear();
    visible.clear();
    basis = null;
    basisKey = null;
    removePanel();
  }

  function observe(hp, item, rows, context = {}) {
    if (disposed || !item) return;
    if (painter && painter !== hp) clear();
    const nextContext = { ...context, generation: context.generation ?? basis?.generation ?? null,
                          since: context.since ?? null };
    const nextBasis = JSON.stringify([nextContext.generation, nextContext.since]);
    const incoming = (rows || []).filter(isBlackTofRow)
      .map(row => ({ key: row.key, copy: snapshot(row.hist) }));
    if ((basisKey !== null && nextBasis !== basisKey) ||
        incoming.some(row => changedEpoch(records.get(row.key)?.hist, row.copy))) clear();
    painter = hp;
    basis = nextContext;
    basisKey = nextBasis;
    const keys = [];
    for (const { key, copy } of incoming) {
      let row = records.get(key);
      if (!row) {
        row = { key, revision: 0, attemptRevision: -1, attemptAt: null, fit: null, pending: false };
        records.set(key, row);
      }
      if (!sameHistogram(row.hist, copy)) ++row.revision;
      row.hist = copy;
      row.moments = histogramMoments(copy);
      keys.push(key);
    }
    views.set(hp.itemFullName(item), keys);
    if (timer === null) timer = repeat(refresh, 500);
    refresh();
  }

  function dispose() {
    if (timer !== null) stop(timer);
    timer = null;
    clear();
    disposed = true;
  }

  return { observe, clear, invalidate: clear, refresh, dispose };
}
)JS";
}

}  // namespace nda::monitor
