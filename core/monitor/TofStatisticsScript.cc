#include "monitor/TofStatisticsScript.hh"

namespace nda::monitor {

const char* TofStatisticsScript() {
  return R"JS(const AXIS_RANGE = 1 << 11;
const MIN_COUNTS = 50;
const MIN_SIGNAL = 30;
const MIN_SIGNIFICANCE = 5;
const FIT_RANGE_LOW = -15;
const FIT_RANGE_HIGH = 0;

function failure(status, message) { return { status, message }; }

function arrayOf(value) {
  if (Array.isArray(value) || ArrayBuffer.isView(value)) return value;
  if (value && (Array.isArray(value.fArray) || ArrayBuffer.isView(value.fArray))) return value.fArray;
  if (value && (Array.isArray(value.arr) || ArrayBuffer.isView(value.arr))) return value.arr;
  return null;
}

function binsOf(hist, fitRange = null) {
  if (!hist || (hist._typename && !/^TH1/.test(hist._typename)))
    return failure('invalid', 'A one dimensional histogram is required');
  const axis = hist.fXaxis, values = arrayOf(hist.fArray);
  const n = axis?.fNbins;
  if (!Number.isInteger(n) || n < 1 || n > 100000 || !values || values.length !== n + 2)
    return failure('invalid', 'Invalid histogram bins');
  const variable = arrayOf(axis.fXbins);
  const edges = new Float64Array(n + 1);
  if (variable && variable.length) {
    if (variable.length !== n + 1) return failure('invalid', 'Invalid variable bin edges');
    for (let i = 0; i <= n; ++i) edges[i] = variable[i];
  } else {
    if (!Number.isFinite(axis.fXmin) || !Number.isFinite(axis.fXmax) || axis.fXmax <= axis.fXmin)
      return failure('invalid', 'Invalid axis limits');
    for (let i = 0; i <= n; ++i) edges[i] = axis.fXmin + (axis.fXmax - axis.fXmin) * (i / n);
  }
  for (let i = 0; i <= n; ++i)
    if (!Number.isFinite(edges[i]) || (i && edges[i] <= edges[i - 1]))
      return failure('invalid', 'Bin edges must be finite and increasing');
  const ranged = !fitRange && !!((axis.fBits || 0) & AXIS_RANGE);
  const first = ranged ? Math.max(1, Number.isInteger(axis.fFirst) ? axis.fFirst : 1) : 1;
  const last = ranged ? Math.min(n, Number.isInteger(axis.fLast) ? axis.fLast : n) : n;
  if (first > last || first > n || last < 1) return failure('invalid', 'The axis range contains no regular bins');
  const bins = [];
  let sumw = 0, mean = 0, m2 = 0;
  for (let i = first; i <= last; ++i) {
    const lo = edges[i - 1], hi = edges[i], x = lo + (hi - lo) / 2;
    if (fitRange && (x < fitRange[0] || x > fitRange[1])) continue;
    const raw = values[i];
    if (!Number.isFinite(raw) || raw < -1e-9) return failure('invalid', 'Bin counts must be finite and nonnegative');
    const y = Math.max(0, raw);
    bins.push({ lo, hi, x, width: hi - lo, y });
    if (y) {
      const next = sumw + y, delta = x - mean;
      mean += delta * (y / next);
      m2 += y * delta * (x - mean);
      sumw = next;
    }
  }
  if (!Number.isFinite(sumw) || !Number.isFinite(mean) || !Number.isFinite(m2))
    return failure('invalid', 'Histogram moments overflowed');
  return { status: 'ok', bins, sumw, mean, variance: sumw ? Math.max(0, m2 / sumw) : 0,
    ranged, rangeLow: fitRange ? fitRange[0] : edges[first - 1], rangeHigh: fitRange ? fitRange[1] : edges[last] };
}

export function histogramMoments(hist) {
  const data = binsOf(hist);
  if (data.status !== 'ok') return data;
  if (!data.sumw) return { ...failure('empty', 'No entries in regular bins'), entries: 0, sumw: 0,
    rangeLow: data.rangeLow, rangeHigh: data.rangeHigh };
  let mean = data.mean, variance = data.variance, source = 'bins';
  const sw = hist.fTsumw, sx = hist.fTsumwx, sx2 = hist.fTsumwx2;
  if (!data.ranged && [sw, sx, sx2].every(Number.isFinite) && sw > 0 &&
      Math.abs(sw - data.sumw) <= 1e-7 * Math.max(1, data.sumw)) {
    const exactMean = sx / sw, exactVariance = sx2 / sw - exactMean * exactMean;
    const span = data.rangeHigh - data.rangeLow;
    if (Number.isFinite(exactMean) && Number.isFinite(exactVariance) && exactVariance >= 0 &&
        exactMean >= data.rangeLow && exactMean <= data.rangeHigh && exactVariance <= span * span / 4 &&
        (exactVariance > 1e-12 * exactMean * exactMean || data.variance <= 1e-12 || Math.abs(exactMean) < 1e4)) {
      mean = exactMean;
      variance = exactVariance;
      source = 'root';
    }
  }
  return { status: 'ok', entries: data.sumw, sumw: data.sumw, mean, stddev: Math.sqrt(variance),
    rangeLow: data.rangeLow, rangeHigh: data.rangeHigh, source, message: '' };
}

function quantile(values, q) {
  const sorted = [...values].sort((a, b) => a - b);
  const at = (sorted.length - 1) * q, lo = Math.floor(at), hi = Math.ceil(at);
  return sorted[lo] + (sorted[hi] - sorted[lo]) * (at - lo);
}

// The complementary error function keeps Gaussian integrals accurate in the tails.
function erfcPositive(x) {
  const t = 1 / (1 + 0.5 * x);
  return t * Math.exp(-x * x - 1.26551223 + t * (1.00002368 + t * (0.37409196 +
    t * (0.09678418 + t * (-0.18628806 + t * (0.27886807 + t * (-1.13520398 +
    t * (1.48851587 + t * (-0.82215223 + t * 0.17087277)))))))));
}

function gaussianIntegral(lo, hi, mean, sigma) {
  const a = (lo - mean) / (Math.SQRT2 * sigma), b = (hi - mean) / (Math.SQRT2 * sigma);
  let integral;
  if (a >= 0) integral = erfcPositive(a) - erfcPositive(b);
  else if (b <= 0) integral = erfcPositive(-b) - erfcPositive(-a);
  else integral = 2 - erfcPositive(-a) - erfcPositive(b);
  return Math.max(0, sigma * Math.sqrt(Math.PI / 2) * integral);
}

function evaluate(bins, p, derivatives = true) {
  const [amplitude, mean, logSigma, background] = p, sigma = Math.exp(logSigma);
  const h = Array.from({ length: 4 }, () => [0, 0, 0, 0]), g = [0, 0, 0, 0];
  let deviance = 0, chi2 = 0, signal = 0;
  for (const bin of bins) {
    const integral = gaussianIntegral(bin.lo, bin.hi, mean, sigma);
    const peak = amplitude * integral, value = Math.max(1e-12, peak + background * bin.width);
    const residual = bin.y - value;
    deviance += bin.y > 0 ? 2 * (value - bin.y + bin.y * Math.log(bin.y / value)) : 2 * value;
    chi2 += residual * residual / value;
    signal += peak;
    if (!derivatives) continue;
    const a = bin.lo - mean, b = bin.hi - mean;
    const ea = Math.exp(-0.5 * (a / sigma) ** 2), eb = Math.exp(-0.5 * (b / sigma) ** 2);
    const d = [integral, amplitude * (ea - eb), amplitude * (integral + a * ea - b * eb), bin.width];
    for (let i = 0; i < 4; ++i) {
      g[i] += d[i] * residual / value;
      for (let j = 0; j < 4; ++j) h[i][j] += d[i] * d[j] / value;
    }
  }
  return { deviance: Math.max(0, deviance), chi2, signal, h, g };
}

function solve(matrix, vector) {
  const a = matrix.map((row, i) => [...row, vector[i]]);
  for (let k = 0; k < 4; ++k) {
    let pivot = k;
    for (let i = k + 1; i < 4; ++i) if (Math.abs(a[i][k]) > Math.abs(a[pivot][k])) pivot = i;
    if (!Number.isFinite(a[pivot][k]) || Math.abs(a[pivot][k]) < 1e-12) return null;
    [a[k], a[pivot]] = [a[pivot], a[k]];
    const divisor = a[k][k];
    for (let j = k; j <= 4; ++j) a[k][j] /= divisor;
    for (let i = 0; i < 4; ++i) if (i !== k) {
      const factor = a[i][k];
      for (let j = k; j <= 4; ++j) a[i][j] -= factor * a[k][j];
    }
  }
  const result = a.map(row => row[4]);
  return result.every(Number.isFinite) ? result : null;
}

function bounded(p, bounds) {
  return p.map((value, i) => Math.max(bounds[i][0], Math.min(bounds[i][1], value)));
}

function optimize(bins, initial, bounds) {
  let p = bounded(initial, bounds), current = evaluate(bins, p), damping = 1e-3;
  for (let iteration = 0; iteration < 150; ++iteration) {
    if (!Number.isFinite(current.deviance)) break;
    const scale = current.h.map((row, i) => Math.sqrt(Math.max(1e-20, row[i])));
    const active = current.g.map((g, i) => (p[i] <= bounds[i][0] && g < 0) || (p[i] >= bounds[i][1] && g > 0));
    const gradient = current.g.map((g, i) => active[i] ? 0 : g / scale[i]);
    if (Math.max(...gradient.map(Math.abs)) < 1e-5)
      return { p, ...current, converged: true, iterations: iteration + 1 };
    const matrix = current.h.map((row, i) => row.map((v, j) => {
      if (active[i] || active[j]) return i === j ? 1 : 0;
      return v / (scale[i] * scale[j]) + (i === j ? damping : 0);
    }));
    const step = solve(matrix, gradient);
    if (!step) break;
    const trial = bounded(p.map((v, i) => v + step[i] / scale[i]), bounds);
    const next = evaluate(bins, trial);
    if (Number.isFinite(next.deviance) && next.deviance < current.deviance) {
      const improvement = current.deviance - next.deviance;
      const movement = Math.max(...trial.map((v, i) => Math.abs(v - p[i]) / (1 + Math.abs(p[i]))));
      p = trial;
      current = next;
      damping = Math.max(1e-9, damping / 3);
      if (movement < 1e-6 && improvement < 1e-8 * (1 + current.deviance))
        return { p, ...current, converged: true, iterations: iteration + 1 };
    } else {
      damping *= 10;
      if (damping > 1e14) break;
    }
  }
  return { p, ...current, converged: false };
}

export function fitGaussianPeak(hist) {
  const data = binsOf(hist, [FIT_RANGE_LOW, FIT_RANGE_HIGH]);
  if (data.status !== 'ok') return data;
  if (!data.sumw) return failure('empty', 'No entries in the fixed fit range');
  if (data.sumw < MIN_COUNTS) return failure('low_statistics', 'At least 50 counts are required in the fixed fit range');
  const bins = data.bins;
  if (bins.length < 9) return failure('insufficient_bins', 'At least nine bins are required in the fixed fit range');
  const density = bins.map(bin => bin.y / bin.width);
  const smooth = bins.map((bin, i) => {
    let sum = 0, width = 0;
    for (let j = Math.max(0, i - 1); j <= Math.min(bins.length - 1, i + 1); ++j) {
      const weight = i === j ? 2 : 1;
      sum += weight * bins[j].y;
      width += weight * bins[j].width;
    }
    return sum / width;
  });
  let peak = 0;
  for (let i = 1; i < bins.length; ++i) if (smooth[i] > smooth[peak]) peak = i;
  const background = quantile(density, 0.3), height = smooth[peak] - background;
  if (!(height > 0)) return failure('no_peak', 'No peak above a constant background');
  let localCounts = 0, localBackground = 0;
  for (let i = Math.max(0, peak - 2); i <= Math.min(bins.length - 1, peak + 2); ++i) {
    localCounts += bins[i].y;
    localBackground += background * bins[i].width;
  }
  if (localCounts - localBackground < MIN_SIGNAL ||
      (localCounts - localBackground) / Math.sqrt(Math.max(1, localCounts + localBackground)) < MIN_SIGNIFICANCE)
    return failure('no_peak', 'Peak needs at least 30 excess counts and significance of five');
  const half = background + height / 2;
  let left = peak, right = peak;
  while (left > 0 && smooth[left] > half) --left;
  while (right < bins.length - 1 && smooth[right] > half) ++right;
  const crossing = (a, b) => bins[a].x + (bins[b].x - bins[a].x) * (half - smooth[a]) / (smooth[b] - smooth[a]);
  const medianWidth = quantile(bins.map(bin => bin.width), 0.5);
  const halfWidths = [];
  if (left < peak && smooth[left] <= half) halfWidths.push(bins[peak].x - crossing(left, left + 1));
  if (right > peak && smooth[right] <= half) halfWidths.push(crossing(right - 1, right) - bins[peak].x);
  const width = halfWidths.length ? halfWidths.reduce((sum, value) => sum + value, 0) / (halfWidths.length * 1.177410023) :
    (FIT_RANGE_HIGH - FIT_RANGE_LOW) / 4;
  if (!Number.isFinite(width) || width <= 0) return failure('no_peak', 'Peak width is undefined');
  for (let i = 1; i < bins.length - 1; ++i)
    if (Math.abs(bins[i].x - bins[peak].x) > 2.5 * width && smooth[i] >= smooth[i - 1] && smooth[i] > smooth[i + 1] &&
        smooth[i] - background >= 0.8 * height)
      return failure('ambiguous_peak', 'More than one comparable peak is present');
  // Select complete bins by their centers and integrate over their full edges
  const roi = bins;
  const origin = bins[peak].x, unit = medianWidth;
  const fitBins = roi.map(bin => ({ lo: (bin.lo - origin) / unit, hi: (bin.hi - origin) / unit,
    width: bin.width / unit, y: bin.y }));
  const low = Math.max(fitBins[0].lo, (FIT_RANGE_LOW - origin) / unit);
  const high = Math.min(fitBins.at(-1).hi, (FIT_RANGE_HIGH - origin) / unit);
  const maxDensity = roi.reduce((maximum, bin) => Math.max(maximum, bin.y / bin.width), 0) * unit;
  const bounds = [[1e-9, Math.max(1, maxDensity * 20)], [low, high],
    [Math.log(0.5), Math.log((high - low) / 2)], [0, Math.max(1, maxDensity * 5)]];
  let best = null;
  for (const factor of [0.7, 1, 1.4]) {
    const result = optimize(fitBins, [Math.max(1, height * unit), 0, Math.log(width * factor / unit), background * unit], bounds);
    if (result.converged && (!best || result.deviance < best.deviance)) best = result;
  }
  if (!best) return failure('not_converged', 'Gaussian and constant background fit did not converge');
  const mean = origin + unit * best.p[1], sigma = unit * Math.exp(best.p[2]);
  const amplitude = best.p[0] / unit, backgroundDensity = best.p[3] / unit;
  if (![mean, sigma, amplitude, backgroundDensity, best.chi2, best.deviance, best.signal].every(Number.isFinite))
    return failure('failed', 'Fit parameters are not finite');
  const rangeLow = FIT_RANGE_LOW, rangeHigh = FIT_RANGE_HIGH, ndf = roi.length - 4;
  const centerBin = roi.find(bin => mean >= bin.lo && mean < bin.hi);
  const resolution = Math.max(unit, centerBin?.width || unit);
  if (sigma <= 0.505 * resolution)
    return failure('edge_peak', 'Peak is unresolved at the histogram bin width');
  if (best.signal < MIN_SIGNAL || best.chi2 / ndf > 5)
    return failure('poor_fit', 'Peak does not support a single Gaussian with constant background');
  return { status: 'ok', mean, sigma, amplitude, background: backgroundDensity,
    rangeLow, rangeHigh, chi2: best.chi2, ndf, deviance: best.deviance, entries: data.sumw,
    signal: best.signal, iterations: best.iterations, model: 'gaussian_plus_constant', message: '' };
}

if (typeof WorkerGlobalScope !== 'undefined' && self instanceof WorkerGlobalScope) {
  self.onmessage = event => {
    const id = event?.data?.id;
    try { self.postMessage({ id, result: fitGaussianPeak(event?.data?.hist) }); }
    catch { self.postMessage({ id, result: failure('failed', 'TOF fitting failed') }); }
  };
}
)JS";
}

}  // namespace nda::monitor
