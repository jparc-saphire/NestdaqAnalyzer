import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(new URL('../core/monitor/TofMonitorScript.cc', import.meta.url), 'utf8');
const script = source.split('R"JS(')[1].split(')JS"')[0]
  .replace(/^import .*;\n/gm, '').replace('export function createTofMonitor', 'function createTofMonitor')
  .replaceAll('import.meta.url', "'http://localhost/nda/tof-monitor.mjs'");

class Style {
  constructor() { this.values = new Map(); this.priorities = new Map(); }
  setProperty(key, value, priority = '') { this.values.set(key, value); this.priorities.set(key, priority); }
  getPropertyValue(key) { return this.values.get(key) || ''; }
  getPropertyPriority(key) { return this.priorities.get(key) || ''; }
  removeProperty(key) { this.values.delete(key); this.priorities.delete(key); }
}
class Element {
  constructor(tag) {
    this.tag = tag; this.style = new Style(); this.children = []; this.parentElement = null;
    this.clientWidth = 1200; this.textContent = ''; this.scrollTop = 0;
  }
  appendChild(child) { child.parentElement = this; this.children.push(child); return child; }
  replaceChildren(...children) {
    for (const child of this.children) child.parentElement = null;
    this.children = [];
    for (const child of children) this.appendChild(child);
  }
  remove() {
    if (this.parentElement) this.parentElement.children = this.parentElement.children.filter(child => child !== this);
    this.parentElement = null;
  }
  setAttribute(key, value) { this[key] = value; }
}
function allText(element) {
  return [element.textContent, ...element.children.map(allText)].join('\n');
}
class FakeWorker {
  constructor() { this.jobs = []; this.terminated = false; }
  postMessage(job) { this.jobs.push(structuredClone(job)); }
  terminate() { this.terminated = true; }
  reply(job, result) { this.onmessage({ data: { id: job.id, result } }); }
}
const mathSource = readFileSync(new URL('../core/monitor/TofStatisticsScript.cc', import.meta.url), 'utf8');
const mathScript = mathSource.split('R\"JS(')[1].split(')JS\"')[0];
const { histogramMoments } = await import('data:text/javascript;base64,' + Buffer.from(mathScript).toString('base64'));
let momentCalls = 0;
const context = { histogramMoments: hist => { ++momentCalls; return histogramMoments(hist); }, Date, URL, console };
vm.createContext(context);
vm.runInContext(script, context);
const { createTofMonitor } = context;
let time = 0, interval = null, stopped = false, visibleNames = [], resizes = 0;
const host = new Element('main'), drawing = host.appendChild(new Element('div'));
drawing.style.setProperty('right', '0px');
const doc = { hidden: false, createElement: tag => new Element(tag), getElementById: () => drawing };
const workers = [];
const display = {
  getDom: () => 'drawing',
  forEachPainter(callback, onlyVisible) {
    assert.equal(onlyVisible, true);
    for (const name of visibleNames) callback({ getItemName: () => name }, drawing);
  }
};
const hp = { getDisplay: () => display, itemFullName: item => item.path, checkResize: () => ++resizes };
const monitor = createTofMonitor({ document: doc, now: () => time,
  workerFactory: () => { const worker = new FakeWorker(); workers.push(worker); return worker; },
  setInterval: callback => { interval = callback; return 1; }, clearInterval: () => { stopped = true; }
});
const key = 'root/server/Channels/192.0.2.16/leading_minus_mrpc0_pair/ch01';
const alias = { path: 'root/server/DAQ/analysis/REFC/leading_minus_mrpc_pair/leading_minus_mrpc0_pair/REFC0' };
const individual = { path: key };
const hist = (entries, mean = 10) => ({ _typename: 'TH1D', fName: 'ch01', fTitle: 'REFC0;TOF;Entries',
  fArray: [0, entries, 0], fXaxis: { fNbins: 1, fXmin: 0, fXmax: 20, fXbins: [] },
  fEntries: entries, fTsumw: entries, fTsumw2: entries, fTsumwx: entries * mean,
  fTsumwx2: entries * (mean * mean + 4), nonCloneable: () => {}
});
const basis = { generation: 'first', since: null };
monitor.observe(hp, alias, [{ key, hist: hist(100) }], basis);
assert.equal(workers.length, 0, 'A fetched object is not fitted before it is displayed');
assert.equal(host.children.length, 1);
visibleNames = [alias.path];
interval();
assert.equal(workers.length, 1);
assert.equal(workers[0].jobs.length, 1);
assert.equal(host.children.length, 2, 'Statistics are a sibling of the drawing area');
assert.equal(drawing.children.length, 0, 'The plot DOM remains untouched');
assert.match(drawing.style.getPropertyValue('right'), /calc/);
assert.match(allText(host), /Mean: 10.000 ns/);
assert.match(allText(host), /Black TOF statistics/);
assert.doesNotMatch(allText(host), /Red TOF statistics/);
assert.match(allText(host), /Fit range: -15.000 to 0.000 ns/);
const firstJob = workers[0].jobs[0];
assert.equal(firstJob.hist.nonCloneable, undefined, 'Only histogram data is sent to the worker');
workers[0].reply(firstJob, { status: 'ok', mean: 9.8, sigma: 1.8, rangeLow: -15, rangeHigh: 0 });
assert.match(allText(host), /Gaussian mean: 9.800 ns/);
assert.match(allText(host), /Gaussian \+ constant fit/);
assert.match(allText(host), /Fit range: -15.000 to 0.000 ns/);
time = 2000;
monitor.observe(hp, alias, [{ key, hist: hist(110, 11) }], basis);
monitor.observe(hp, { path: 'unrelated/hist' }, [], { generation: null, since: null });
monitor.observe(hp, { path: 'unrelated/hist' }, [], { since: null });
assert.equal(workers[0].terminated, false, 'Non-TOF polls without generation retain the known basis');
monitor.observe(hp, individual, [{ key, hist: hist(110, 11) }], { since: null });
assert.equal(workers.length, 1);
assert.match(allText(host), /Gaussian mean: 9.800 ns/);
visibleNames = [alias.path, individual.path];
monitor.refresh();
assert.match(allText(host), /Mean: 11.000 ns/);
assert.equal(workers[0].jobs.length, 1);
assert.equal(allText(host).match(/Entries: 110/g).length, 1, 'Alias and source share one statistics row');
time = 29999; monitor.refresh();
assert.equal(workers[0].jobs.length, 1);
time = 30000; monitor.refresh();
assert.equal(workers[0].jobs.length, 2, 'Changed data is fitted at the thirty second boundary');
workers[0].reply(workers[0].jobs[1], { status: 'ok', mean: 10.8, sigma: 1.9 });
time = 60000; monitor.refresh();
assert.equal(workers[0].jobs.length, 2, 'Unchanged histograms reuse the completed fit');
visibleNames = ['unrelated/hist'];
monitor.observe(hp, { path: 'unrelated/hist' }, [], basis);
assert.equal(host.children.length, 1);
assert.equal(drawing.style.getPropertyValue('right'), '0px');
monitor.observe(hp, alias, [{ key, hist: hist(120, 12) }], basis);
assert.equal(workers[0].jobs.length, 2, 'Hidden views do not start fits');
visibleNames = [alias.path];
monitor.refresh();
assert.equal(workers[0].jobs.length, 3, 'Returning to a changed view starts a due fit');
const oldWorker = workers[0], oldJob = oldWorker.jobs[2];
monitor.clear('Browser reset');
assert.equal(oldWorker.terminated, true);
assert.equal(host.children.length, 1);
monitor.observe(hp, alias, [{ key, hist: hist(5, 3) }], { generation: 'first', since: '12:00:00' });
assert.equal(workers.length, 2);
assert.match(allText(host), /Entries: 5/);
assert.match(allText(host), /Mean: 3.000 ns/);
assert.match(allText(host), /Since browser reset 12:00:00/);
oldWorker.reply(oldJob, { status: 'ok', mean: 999, sigma: 999 });
oldWorker.onerror();
assert.doesNotMatch(allText(host), /999.000|Worker unavailable/);
assert.equal(workers[1].terminated, false, 'Late errors from an old worker cannot cancel its replacement');
const resetJob = workers[1].jobs[0];
workers[1].reply(resetJob, { status: 'low_statistics', message: 'Not enough entries', mean: 123, sigma: 456 });
assert.match(allText(host), /Not enough entries/);
assert.match(allText(host), /Fit range: -15.000 to 0.000 ns/);
assert.doesNotMatch(allText(host), /Gaussian mean: 123.000|Gaussian sigma: 456.000/);
monitor.observe(hp, alias, [{ key, hist: hist(7, 4) }], { generation: 'second', since: null });
assert.equal(workers[1].terminated, true, 'A server generation change invalidates local results');
assert.equal(workers.length, 3);
assert.doesNotMatch(allText(host), /Not enough entries|Since browser reset/);
assert.match(allText(host), /Cumulative distribution/);
const secondBasis = { generation: 'second', since: null };
const growingJob = workers[2].jobs[0];
monitor.observe(hp, alias, [{ key, hist: hist(9, 5) }], secondBasis);
assert.equal(workers.length, 3, 'Ordinary growth keeps the running fit and its timestamp');
workers[2].reply(growingJob, { status: 'ok', mean: 4.1, sigma: 1.7 });
assert.match(allText(host), /Mean: 5.000 ns/);
assert.match(allText(host), /Gaussian mean: 4.100 ns/);
monitor.observe(hp, alias, [{ key, hist: hist(2, 1) }], secondBasis);
assert.equal(workers[2].terminated, true, 'Decreasing counts invalidate the completed fit without waiting for generation');
assert.equal(workers.length, 4);
assert.doesNotMatch(allText(host), /Gaussian mean: 4.100 ns/);
const decreasingJob = workers[3].jobs[0];
const redistributed = hist(2, 1);
redistributed.fArray = [1, 1, 0];
monitor.observe(hp, alias, [{ key, hist: redistributed }], secondBasis);
assert.equal(workers[3].terminated, true, 'A bin decrease invalidates an in-flight fit even when entries are unchanged');
assert.equal(workers.length, 5);
workers[3].reply(decreasingJob, { status: 'ok', mean: 888, sigma: 888 });
assert.doesNotMatch(allText(host), /888.000/);
const geometryJob = workers[4].jobs[0];
const newGeometry = { ...redistributed, fXaxis: { ...redistributed.fXaxis, fXmax: 30 } };
monitor.observe(hp, alias, [{ key, hist: newGeometry }], secondBasis);
assert.equal(workers[4].terminated, true, 'Axis changes invalidate in-flight results');
assert.equal(workers.length, 6);
workers[4].reply(geometryJob, { status: 'ok', mean: 777, sigma: 777 });
assert.doesNotMatch(allText(host), /777.000/);
monitor.dispose();
assert.equal(stopped, true);
assert.equal(workers[5].terminated, true);
assert.equal(host.children.length, 1);
assert.ok(resizes > 0);

const unavailable = createTofMonitor({ document: doc, now: () => time,
  workerFactory: () => { throw new Error('Worker unavailable'); }, setInterval: () => 1, clearInterval: () => {}
});
unavailable.observe(hp, alias, [{ key, hist: hist(200) }], basis);
assert.match(allText(host), /Mean: 10.000 ns/);
assert.match(allText(host), /Gaussian fit: Worker unavailable/);
assert.match(allText(host), /Fit range: -15.000 to 0.000 ns/);
unavailable.dispose();

const axisWorkers = [];
const axisMonitor = createTofMonitor({ document: doc, now: () => time,
  workerFactory: () => { const worker = new FakeWorker(); axisWorkers.push(worker); return worker; },
  setInterval: () => 1, clearInterval: () => {}
});
const variable = { _typename: 'TH1D', fName: 'ch01', fTitle: 'Variable bins',
  fArray: { arr: new Float64Array([0, 2, 3, 5, 0]) },
  fXaxis: { fNbins: 3, fXmin: 0, fXmax: 6, fXbins: { fArray: new Float64Array([0, 1, 3, 6]) } }
};
axisMonitor.observe(hp, alias, [{ key, hist: variable }], basis);
assert.match(allText(host), /Mean: 2.950 ns/);
assert.deepEqual(axisWorkers[0].jobs[0].hist.fArray, [0, 2, 3, 5, 0]);
assert.deepEqual(axisWorkers[0].jobs[0].hist.fXaxis.fXbins, [0, 1, 3, 6]);
const originalJob = axisWorkers[0].jobs[0];
const ranged = { ...variable, fXaxis: { ...variable.fXaxis, fBits: 1 << 11, fFirst: 2, fLast: 2 } };
axisMonitor.observe(hp, alias, [{ key, hist: ranged }], basis);
assert.equal(axisWorkers[0].terminated, true, 'Selecting an axis range invalidates the old fit');
assert.match(allText(host), /Mean: 2.000 ns/);
assert.match(allText(host), /Entries: 3/);
const rangedAxis = axisWorkers[1].jobs[0].hist.fXaxis;
assert.equal(rangedAxis.fBits, 1 << 11);
assert.equal(rangedAxis.fFirst, 2);
assert.equal(rangedAxis.fLast, 2);
axisWorkers[0].reply(originalJob, { status: 'ok', mean: 555, sigma: 555 });
assert.doesNotMatch(allText(host), /555.000/);
const anotherRange = { ...ranged, fXaxis: { ...ranged.fXaxis, fFirst: 3, fLast: 3, fXbins: { arr: [0, 1, 3, 6] } } };
axisMonitor.observe(hp, alias, [{ key, hist: anotherRange }], basis);
assert.equal(axisWorkers[1].terminated, true, 'Changing range endpoints invalidates the old fit');
assert.match(allText(host), /Mean: 4.500 ns/);
assert.match(allText(host), /Entries: 5/);
assert.deepEqual(axisWorkers[2].jobs[0].hist.fXaxis.fXbins, [0, 1, 3, 6]);
axisMonitor.dispose();

const guardedWorkers = [];
const guarded = createTofMonitor({ document: doc, now: () => time,
  workerFactory: () => { const worker = new FakeWorker(); guardedWorkers.push(worker); return worker; },
  setInterval: () => 1, clearInterval: () => {}
});
const redKey = key + '_t1';
const redHist = { _typename: 'TH1D', fName: 'ch01_t1',
  get fArray() { assert.fail('Red histogram bins must not be read'); },
  get fXaxis() { assert.fail('Red histogram axes must not be read'); }
};
const rejected = [
  { key: redKey, hist: redHist },
  { key: key + '_strip4', get hist() { assert.fail('Blue source payloads must not be read'); } },
  { key, hist: redHist },
  { key: redKey, get hist() { assert.fail('Red source payloads must not be read'); } },
  { key: key.replace('leading_minus_mrpc0_pair', 'tot_channels'), hist: redHist }
];
const callsBeforeRed = momentCalls;
guarded.observe(hp, alias, rejected, basis);
assert.equal(momentCalls, callsBeforeRed, 'Red rows never reach histogramMoments');
assert.equal(guardedWorkers.length, 0, 'Red rows never create a fit worker');
assert.equal(host.children.length, 1, 'Red rows do not produce a statistics panel');
guarded.observe(hp, alias, [...rejected, { key, hist: hist(50) }], basis);
assert.equal(momentCalls, callsBeforeRed + 1, 'Only the black row is evaluated');
assert.equal(guardedWorkers.length, 1);
assert.equal(guardedWorkers[0].jobs.length, 1);
assert.equal(guardedWorkers[0].jobs[0].hist.fName, 'ch01');
const redItem = { path: redKey };
visibleNames = [redItem.path];
time += 30000;
guarded.observe(hp, redItem, rejected, basis);
assert.equal(momentCalls, callsBeforeRed + 1);
assert.equal(guardedWorkers[0].jobs.length, 1, 'Opening a red histogram cannot enqueue a fit');
assert.equal(host.children.length, 1);
guarded.dispose();
console.log('test_tof_monitor: visibility, shared cache, fit interval, reset, stale jobs and worker failure passed');
