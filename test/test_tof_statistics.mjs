import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(new URL('../core/monitor/TofStatisticsScript.cc', import.meta.url), 'utf8');
const script = source.split('R"JS(')[1].split(')JS"')[0];
const { histogramMoments, fitGaussianPeak } = await import('data:text/javascript;base64,' + Buffer.from(script).toString('base64'));
const near = (actual, expected, tolerance = 1e-9) => assert.ok(Math.abs(actual - expected) <= tolerance,
  `${actual} differs from ${expected} by more than ${tolerance}`);
const failed = result => {
  assert.notEqual(result.status, 'ok');
  for (const key of ['mean', 'sigma', 'amplitude', 'background', 'chi2']) assert.equal(key in result, false);
  assert.equal(typeof result.message, 'string');
};
const gaussian = (x, mean, sigma, amplitude) => amplitude * Math.exp(-0.5 * ((x - mean) / sigma) ** 2);
const edges = Array.from({ length: 101 }, (_, i) => i - 50);
function generated(axis, model, sample = Math.round) {
  const counts = [0];
  for (let i = 1; i < axis.length; ++i) {
    let integral = 0;
    const step = (axis[i] - axis[i - 1]) / 128;
    for (let j = 0; j < 128; ++j) integral += model(axis[i - 1] + (j + 0.5) * step) * step;
    counts.push(sample(integral));
  }
  counts.push(0);
  return { _typename: 'TH1D', fArray: counts, fXaxis: {
    fNbins: axis.length - 1, fXmin: axis[0], fXmax: axis.at(-1), fXbins: [...axis], fBits: 0
  } };
}
function events(values) {
  const h = generated([0, 1, 2, 3, 4, 5], () => 0);
  h.fEntries = h.fTsumw = values.length;
  h.fTsumwx = values.reduce((sum, x) => sum + x, 0);
  h.fTsumwx2 = values.reduce((sum, x) => sum + x * x, 0);
  for (const x of values) ++h.fArray[Math.floor(x) + 1];
  return h;
}

const exact = events([0.1, 0.2, 1.1, 1.9, 4.9]);
let result = histogramMoments(exact);
assert.equal(result.status, 'ok');
assert.equal(result.source, 'root');
near(result.mean, 1.64);
near(result.stddev, Math.sqrt(5.776 - 1.64 ** 2));
const baseline = events([0.1, 1.1]);
const difference = structuredClone(exact);
for (let i = 0; i < difference.fArray.length; ++i) difference.fArray[i] -= baseline.fArray[i];
for (const key of ['fEntries', 'fTsumw', 'fTsumwx', 'fTsumwx2']) difference[key] -= baseline[key];
result = histogramMoments(difference);
assert.equal(result.source, 'root');
near(result.mean, 7 / 3);
near(result.stddev, Math.sqrt(27.66 / 3 - (7 / 3) ** 2));
assert.equal(result.entries, 3);

const variableMoments = { _typename: 'TH1D', fArray: [1000, 2, 3, 5, 2000],
  fXaxis: { fNbins: 3, fXmin: 0, fXmax: 6, fXbins: { fArray: [0, 1, 3, 6] } } };
result = histogramMoments(variableMoments);
assert.equal(result.source, 'bins');
assert.equal(result.entries, 10);
near(result.mean, 2.95);
near(result.stddev, Math.sqrt(11.375 - 2.95 ** 2));
const ranged = structuredClone(exact);
ranged.fXaxis.fBits = 1 << 11;
ranged.fXaxis.fFirst = 2;
ranged.fXaxis.fLast = 5;
result = histogramMoments(ranged);
assert.equal(result.source, 'bins');
near(result.mean, 2.5);
assert.equal(result.entries, 3);
const overflowStats = structuredClone(variableMoments);
Object.assign(overflowStats, { fTsumw: 3010, fTsumwx: 0, fTsumwx2: 0 });
assert.equal(histogramMoments(overflowStats).source, 'bins');
const staleStats = structuredClone(exact);
staleStats.fTsumwx2 = Number.NaN;
assert.equal(histogramMoments(staleStats).source, 'bins');
const offset = generated([1e12, 1e12 + 1, 1e12 + 2], () => 1);
result = histogramMoments(offset);
near(result.mean, 1e12 + 1);
near(result.stddev, 0.5);

const peak = generated(edges, x => 5 + gaussian(x, 4.2, 3.4, 180));
const before = structuredClone(peak);
result = fitGaussianPeak(peak);
assert.equal(result.status, 'ok', result.message);
near(result.mean, 4.2, 0.03);
near(result.sigma, 3.4, 0.04);
near(result.background, 5, 0.15);
assert.ok(result.rangeLow < result.mean - 2.5 * result.sigma);
assert.ok(result.rangeHigh > result.mean + 2.5 * result.sigma);
assert.ok(result.chi2 >= 0 && result.ndf >= 5 && result.iterations > 0);
assert.deepEqual(peak, before);
const pure = fitGaussianPeak(generated(edges, x => gaussian(x, -3.4, 2.1, 150)));
assert.equal(pure.status, 'ok', pure.message);
near(pure.mean, -3.4, 0.03);
near(pure.sigma, 2.1, 0.04);
const variable = [-40];
while (variable.at(-1) < 40) variable.push(Math.min(40, variable.at(-1) + (variable.length % 3 === 0 ? 1.5 : 0.75)));
const typed = generated(variable, x => 4 + gaussian(x, 2.4, 3.1, 180));
typed.fArray = new Float64Array(typed.fArray);
typed.fXaxis.fXbins = new Float64Array(variable);
result = fitGaussianPeak(typed);
assert.equal(result.status, 'ok', result.message);
near(result.mean, 2.4, 0.04);
near(result.sigma, 3.1, 0.04);
assert.ok(typed.fArray.buffer.byteLength > 0);
failed(fitGaussianPeak(generated(variable, () => 20, value => value)));
const coarse = [...Array.from({ length: 41 }, (_, i) => i - 50), 10,
  ...Array.from({ length: 40 }, (_, i) => 11 + i)];
failed(fitGaussianPeak(generated(coarse, x => 2 + gaussian(x, 0, 1, 1000))));

let seed = 1729;
const random = () => {
  seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
  return (seed + 0.5) / 4294967296;
};
const poisson = mean => {
  let product = 1, count = 0;
  do { product *= random(); ++count; } while (product > Math.exp(-mean));
  return count - 1;
};
result = fitGaussianPeak(generated(edges, x => 5 + gaussian(x, -1.5, 3.2, 180), poisson));
assert.equal(result.status, 'ok', result.message);
near(result.mean, -1.5, 0.25);
near(result.sigma, 3.2, 0.25);
assert.ok(result.chi2 / result.ndf < 3);
failed(fitGaussianPeak(generated(edges, () => 20, poisson)));

const dominant = fitGaussianPeak(generated(edges, x => 3 + gaussian(x, -15, 2, 150) + gaussian(x, 20, 3, 50)));
assert.equal(dominant.status, 'ok', dominant.message);
near(dominant.mean, -15, 0.04);
near(dominant.sigma, 2, 0.04);
assert.ok(dominant.rangeHigh < 20);
const ambiguous = fitGaussianPeak(generated(edges, x => 3 + gaussian(x, -15, 2, 150) + gaussian(x, 20, 2, 150)));
assert.equal(ambiguous.status, 'ambiguous_peak');
failed(ambiguous);
const cropped = structuredClone(peak);
Object.assign(cropped.fXaxis, { fBits: 1 << 11, fFirst: 51, fLast: 100 });
failed(fitGaussianPeak(cropped));
failed(fitGaussianPeak(generated(edges, x => 3 + gaussian(x, -49, 2, 150))));
failed(fitGaussianPeak(generated(edges, x => gaussian(x, 0, 100, 150))));

const empty = generated(edges, () => 0);
assert.equal(fitGaussianPeak(empty).status, 'empty');
const emptyMoments = histogramMoments(empty);
assert.equal(emptyMoments.status, 'empty');
assert.equal(emptyMoments.entries, 0);
assert.equal(emptyMoments.sumw, 0);
assert.equal(emptyMoments.rangeLow, -50);
assert.equal(emptyMoments.rangeHigh, 50);
assert.equal('mean' in emptyMoments, false);
assert.equal('stddev' in emptyMoments, false);
const low = structuredClone(empty);
low.fArray[50] = 49;
assert.equal(fitGaussianPeak(low).status, 'low_statistics');
failed(fitGaussianPeak(generated(edges, () => 10)));
failed(fitGaussianPeak(generated(edges, x => 1000 + gaussian(x, 0, 3, 10))));
for (const value of [Number.NaN, Infinity, -1]) {
  const bad = structuredClone(peak);
  bad.fArray[50] = value;
  assert.equal(fitGaussianPeak(bad).status, 'invalid');
  assert.equal(histogramMoments(bad).status, 'invalid');
  failed(fitGaussianPeak(bad));
}
const badAxis = structuredClone(peak);
badAxis.fXaxis.fXbins[50] = badAxis.fXaxis.fXbins[49];
assert.equal(fitGaussianPeak(badAxis).status, 'invalid');
assert.equal(histogramMoments({ ...peak, _typename: 'TH2D' }).status, 'invalid');
assert.equal(fitGaussianPeak({}).status, 'invalid');
const tiny = generated(Array.from({ length: 32 }, (_, i) => i), x => gaussian(x, 15.5, 0.6, 190));
tiny.fXaxis.fXbins = tiny.fXaxis.fXbins.map(x => x * 1e-306);
tiny.fXaxis.fXmax *= 1e-306;
failed(fitGaussianPeak(tiny));

const old = generated(edges, x => 3 + gaussian(x, -12, 2, 600));
const total = structuredClone(peak);
for (let i = 0; i < total.fArray.length; ++i) total.fArray[i] += old.fArray[i];
const resetSnapshot = structuredClone(total);
for (let i = 0; i < resetSnapshot.fArray.length; ++i) resetSnapshot.fArray[i] -= old.fArray[i];
result = fitGaussianPeak(resetSnapshot);
assert.equal(result.status, 'ok');
near(result.mean, 4.2, 0.03);
near(result.sigma, 3.4, 0.04);

class WorkerScope {}
const worker = new WorkerScope();
const messages = [];
worker.postMessage = message => messages.push(message);
vm.runInNewContext(script.replace(/^export /gm, ''), { WorkerGlobalScope: WorkerScope, self: worker });
worker.onmessage({ data: { id: 17, hist: peak } });
assert.equal(messages[0].id, 17);
assert.equal(messages[0].result.status, 'ok');
worker.onmessage({ data: { id: 18, hist: { get fXaxis() { throw new Error('bad snapshot'); } } } });
assert.equal(messages[1].id, 18);
assert.equal(messages[1].result.status, 'failed');
failed(messages[1].result);
console.log('test_tof_statistics: moments, peak fit, reset snapshots and worker checks passed');
