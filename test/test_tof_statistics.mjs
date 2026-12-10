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

const inFitRange = (hist, i) => {
  const axis = hist.fXaxis, boundaries = axis.fXbins;
  const center = boundaries[i - 1] + (boundaries[i] - boundaries[i - 1]) / 2;
  return center >= -15 && center <= 0;
};
const fitCounts = hist => hist.fArray.slice(1, -1).reduce((sum, count, i) => sum + (inFitRange(hist, i + 1) ? count : 0), 0);
const peak = generated(edges, x => 5 + gaussian(x, -7.2, 2.4, 180));
const before = structuredClone(peak);
const fitted = fitGaussianPeak(peak);
assert.equal(fitted.status, 'ok', fitted.message);
near(fitted.mean, -7.2, 0.03);
near(fitted.sigma, 2.4, 0.04);
near(fitted.background, 5, 0.2);
assert.equal(fitted.rangeLow, -15);
assert.equal(fitted.rangeHigh, 0);
assert.equal(fitted.entries, fitCounts(peak));
assert.equal(fitted.ndf, 11);
assert.ok(fitted.chi2 >= 0 && fitted.iterations > 0);
assert.deepEqual(peak, before);

const outside = structuredClone(peak);
for (let i = 1; i <= outside.fXaxis.fNbins; ++i) if (!inFitRange(outside, i)) outside.fArray[i] = 1e12 + i;
outside.fArray[0] = outside.fArray[outside.fArray.length - 1] = 1e15;
Object.assign(outside, { fEntries: 1e15, fTsumw: 1e15, fTsumwx: 1e20, fTsumwx2: 1e25 });
assert.deepEqual(fitGaussianPeak(outside), fitted);
assert.ok(histogramMoments(outside).entries > histogramMoments(peak).entries);
const invalidOutside = structuredClone(outside);
for (let i = 1; i <= invalidOutside.fXaxis.fNbins; ++i)
  if (!inFitRange(invalidOutside, i)) invalidOutside.fArray[i] = [Number.NaN, Infinity, -1][i % 3];
assert.deepEqual(fitGaussianPeak(invalidOutside), fitted);
const zoomed = structuredClone(outside);
Object.assign(zoomed.fXaxis, { fBits: 1 << 11, fFirst: 51, fLast: 100 });
assert.deepEqual(fitGaussianPeak(zoomed), fitted);
assert.equal(histogramMoments(zoomed).source, 'bins');

const pure = fitGaussianPeak(generated(edges, x => gaussian(x, -7.4, 2.1, 150)));
assert.equal(pure.status, 'ok', pure.message);
near(pure.mean, -7.4, 0.03);
near(pure.sigma, 2.1, 0.04);
for (const [mean, sigma] of [[-14, 2], [-1, 2.5]]) {
  result = fitGaussianPeak(generated(edges, x => 5 + gaussian(x, mean, sigma, 180)));
  assert.equal(result.status, 'ok', result.message);
  near(result.mean, mean, 0.05);
  near(result.sigma, sigma, 0.05);
  assert.equal(result.rangeLow, -15);
  assert.equal(result.rangeHigh, 0);
}
const endpointEdges = Array.from({ length: 42 }, (_, i) => i - 25.5);
for (const mean of [-14.7, -0.3]) {
  const endpoints = generated(endpointEdges, x => 5 + gaussian(x, mean, 1.8, 180));
  result = fitGaussianPeak(endpoints);
  assert.equal(result.status, 'ok', result.message);
  assert.equal(result.entries, fitCounts(endpoints));
  assert.equal(result.ndf, 12);
  near(result.mean, mean, 0.04);
  near(result.sigma, 1.8, 0.04);
  assert.equal(result.rangeLow, -15);
  assert.equal(result.rangeHigh, 0);
}
const variable = [-40];
while (variable.at(-1) < 40) variable.push(Math.min(40, variable.at(-1) + (variable.length % 3 === 0 ? 1.5 : 0.75)));
const typed = generated(variable, x => 4 + gaussian(x, -7.6, 1.7, 180));
typed.fArray = new Float64Array(typed.fArray);
typed.fXaxis.fXbins = new Float64Array(variable);
result = fitGaussianPeak(typed);
assert.equal(result.status, 'ok', result.message);
near(result.mean, -7.6, 0.04);
near(result.sigma, 1.7, 0.04);
assert.equal(result.entries, fitCounts(typed));
assert.ok(typed.fArray.buffer.byteLength > 0);
failed(fitGaussianPeak(generated(variable, () => 20, value => value)));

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
result = fitGaussianPeak(generated(edges, x => 5 + gaussian(x, -7.5, 2.2, 180), poisson));
assert.equal(result.status, 'ok', result.message);
near(result.mean, -7.5, 0.25);
near(result.sigma, 2.2, 0.25);
assert.ok(result.chi2 / result.ndf < 3);
failed(fitGaussianPeak(generated(edges, () => 20, poisson)));
const ambiguous = fitGaussianPeak(generated(edges, x => 3 + gaussian(x, -11.5, 0.8, 300) + gaussian(x, -3.5, 0.8, 300)));
assert.equal(ambiguous.status, 'ambiguous_peak');
failed(ambiguous);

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
low.fArray[43] = 49;
for (let i = 1; i <= low.fXaxis.fNbins; ++i) if (!inFitRange(low, i)) low.fArray[i] = 1e12;
assert.equal(fitGaussianPeak(low).status, 'low_statistics');
low.fArray[43] = 0;
assert.equal(fitGaussianPeak(low).status, 'empty');
const coarse = generated(Array.from({ length: 51 }, (_, i) => 2 * i - 50), x => 5 + gaussian(x, -7, 2, 180));
assert.equal(fitGaussianPeak(coarse).status, 'insufficient_bins');
failed(fitGaussianPeak(generated(edges, () => 10)));
failed(fitGaussianPeak(generated(edges, x => 1000 + gaussian(x, -7, 2, 10))));
for (const value of [Number.NaN, Infinity, -1]) {
  const bad = structuredClone(peak);
  bad.fArray[43] = value;
  assert.equal(fitGaussianPeak(bad).status, 'invalid');
  assert.equal(histogramMoments(bad).status, 'invalid');
  failed(fitGaussianPeak(bad));
}
const badAxis = structuredClone(peak);
badAxis.fXaxis.fXbins[43] = badAxis.fXaxis.fXbins[42];
assert.equal(fitGaussianPeak(badAxis).status, 'invalid');
assert.equal(histogramMoments({ ...peak, _typename: 'TH2D' }).status, 'invalid');
assert.equal(fitGaussianPeak({}).status, 'invalid');

const old = generated(edges, x => 3 + gaussian(x, -12, 1.2, 600));
const total = structuredClone(outside);
for (let i = 0; i < total.fArray.length; ++i) total.fArray[i] += old.fArray[i];
const resetSnapshot = structuredClone(total);
for (let i = 0; i < resetSnapshot.fArray.length; ++i) resetSnapshot.fArray[i] -= old.fArray[i];
Object.assign(resetSnapshot.fXaxis, { fBits: 1 << 11, fFirst: 51, fLast: 100 });
assert.deepEqual(fitGaussianPeak(resetSnapshot), fitted);

class WorkerScope {}
const worker = new WorkerScope();
const messages = [];
worker.postMessage = message => messages.push(message);
vm.runInNewContext(script.replace(/^export /gm, ''), { WorkerGlobalScope: WorkerScope, self: worker });
worker.onmessage({ data: { id: 17, hist: resetSnapshot } });
assert.equal(messages[0].id, 17);
assert.deepEqual(JSON.parse(JSON.stringify(messages[0].result)), fitted);
worker.onmessage({ data: { id: 18, hist: { get fXaxis() { throw new Error('bad snapshot'); } } } });
assert.equal(messages[1].id, 18);
assert.equal(messages[1].result.status, 'failed');
failed(messages[1].result);
console.log('test_tof_statistics: moments, fixed range fit, reset snapshots and worker checks passed');
