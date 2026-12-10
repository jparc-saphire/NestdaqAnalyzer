#include "monitor/ControlServer.hh"

namespace nda::monitor {

// ES module loaded by the JSROOT page (item field _autoload of the top folder). It makes a Reset that only changes
// what this browser tab shows: when the button is pressed it reads every cumulative histogram once and keeps the
// bin contents; from then on every object the page receives has those contents subtracted. The monitor program
// and other browsers are not affected.
const char* BrowserResetScript() {
  return R"JS(import { HierarchyPainter } from '../jsrootsys/modules/gui/HierarchyPainter.mjs';
import { httpRequest } from '../jsrootsys/modules/core.mjs';
import { createTofMonitor } from './tof-monitor.mjs';

const GENERATION = 'Control/generation';
const SUMS = ['fEntries', 'fTsumw', 'fTsumw2', 'fTsumwx', 'fTsumwx2', 'fTsumwy', 'fTsumwy2', 'fTsumwxy'];
const state = { baselines: new Map(), generation: null, since: null, note: null, revision: 0, resetting: false };
const tofMonitor = createTofMonitor();
const proto = HierarchyPainter.prototype;
const origGet = proto.getOnlineItem;
const origExecute = proto.executeCommand;
let genCache = null, genTime = 0;

function isHist(obj) {
  return obj && /^TH[123]/.test(obj._typename || '') && obj.fArray && obj.fArray.length > 0;
}

function showNote() {
  let el = document.getElementById('nda-browser-reset-note');
  if (!el) {
    el = document.createElement('div');
    el.id = 'nda-browser-reset-note';
    el.style.cssText = 'position:fixed;right:8px;bottom:8px;z-index:10;padding:2px 8px;border-radius:4px;' +
                       'background:#fe9;color:#000;font:12px sans-serif;display:none';
    document.body.appendChild(el);
  }
  el.style.display = state.note ? 'block' : 'none';
  el.textContent = state.note || '';
}

function clearBaselines(note) {
  ++state.revision;
  tofMonitor.clear(note || 'Cumulative distribution');
  state.baselines = new Map();
  state.generation = null;
  state.since = null;
  state.note = note || null;
  showNote();
}

// Identifier of the monitor's histograms: it changes at the Reset button and when the program starts again.
function currentGeneration(hp) {
  const now = Date.now();
  if (!genCache || now - genTime > 300) {
    genTime = now;
    genCache = httpRequest((hp.h?._online ?? '') + GENERATION + '/root.json?compact=3', 'object')
                 .then(o => o?.fTitle ?? null, () => null);
  }
  return genCache;
}

function titleWithTag(title, tag) {
  const i = (title || '').indexOf(';');
  return i < 0 ? `${title || ''} ${tag}` : `${title.slice(0, i)} ${tag}${title.slice(i)}`;
}

function subtract(obj, base) {
  const a = obj.fArray;
  if (a.length !== base.arr.length)
    return obj;
  const out = new a.constructor(a.length);
  for (let i = 0; i < a.length; ++i) {
    out[i] = a[i] - base.arr[i];
    if (out[i] < -1e-6)
      return null;  // the histogram holds less than at the browser reset
    if (out[i] < 0) out[i] = 0;
  }
  obj.fArray = out;
  if (obj.fSumw2?.length && obj.fSumw2.length === base.sumw2?.length)
    obj.fSumw2 = obj.fSumw2.map((v, i) => Math.max(0, v - base.sumw2[i]));
  for (const k of SUMS) {
    if (typeof obj[k] === 'number' && typeof base.sums[k] === 'number')
      obj[k] = k === 'fEntries' ? Math.max(0, obj[k] - base.sums[k]) : obj[k] - base.sums[k];
  }
  obj.fTitle = titleWithTag(obj.fTitle, `(since ${state.since})`);
  return obj;
}

function visitCanvasHistograms(hp, item, canvas, callback) {
  const path = hp.itemFullName(item);
  const folder = path.slice(0, path.lastIndexOf('/') + 1);
  const seen = new Set();
  const visit = (node, source) => {
    if (!node || seen.has(node)) return;
    seen.add(node);
    if (isHist(node)) {
      callback(node, source + node.fName);
    } else {
      for (const child of node.fPrimitives?.arr || []) visit(child, source);
    }
  };
  const sources = item._nda_canvas_histogram_folders;
  if (typeof sources !== 'string') {
    visit(canvas, folder);
    return;
  }
  const declared = (item._nda_canvas_folder || '').replace(/^\/+|\/+$/g, '');
  const actual = folder.slice(0, -1);
  if (!declared || (actual !== declared && !actual.endsWith('/' + declared))) return;
  const prefix = actual.slice(0, actual.length - declared.length);
  const folders = sources.split('\n');
  for (const pad of canvas.fPrimitives?.arr || []) {
    if (pad?._typename !== 'TPad' || !Number.isInteger(pad.fNumber) || pad.fNumber < 1) continue;
    const source = folders[pad.fNumber - 1];
    if (source) visit(pad, prefix + source.replace(/^\/+|\/+$/g, '') + '/');
  }
}

function isBlackTof(key) {
  return /\/leading_minus_(?:sc[12]|mrpc[012])_pair\/ch[0-9]+$/.test(key);
}

function baselineMatches(hist, base) {
  if (hist.fArray.length !== base.arr.length) return false;
  for (let i = 0; i < hist.fArray.length; ++i)
    if (hist.fArray[i] - base.arr[i] < -1e-6) return false;
  return true;
}

proto.getOnlineItem = async function(item, itemname, option) {
  const revision = state.revision;
  let obj = await origGet.call(this, item, itemname, option);
  if (revision !== state.revision) obj = await origGet.call(this, item, itemname, option);
  const canvas = (item?._nda_canvas_same_folder || typeof item?._nda_canvas_histogram_folders === 'string') &&
                 obj?._typename === 'TCanvas';
  if (!item || item._nda_instant || (!isHist(obj) && !canvas)) {
    if (item && !state.resetting) tofMonitor.observe(this, item, [], { since: state.since });
    return obj;
  }
  const histograms = new Map();
  if (canvas) visitCanvasHistograms(this, item, obj, (hist, key) => histograms.set(key, hist));
  else histograms.set(this.itemFullName(item), obj);
  const hasBlackTof = Array.from(histograms.keys()).some(isBlackTof);
  const generation = state.baselines.size || hasBlackTof ? await currentGeneration(this) : null;
  if (state.baselines.size && generation !== null && generation !== state.generation)
    clearBaselines('Browser reset cleared: the analyzer was reset or restarted');
  for (const [key, hist] of histograms) {
    const base = state.baselines.get(key);
    if (base && !baselineMatches(hist, base)) {
      clearBaselines('Browser reset cleared: histogram contents changed');
      break;
    }
  }
  for (const [key, hist] of histograms) {
    const base = state.baselines.get(key);
    if (base) subtract(hist, base);
  }
  if (!state.resetting) {
    const rows = [];
    for (const [key, hist] of histograms)
      if (isBlackTof(key)) rows.push({ key, hist });
    tofMonitor.observe(this, item, rows, { generation, since: state.since });
  }
  return obj;
};

async function resetHere(hp) {
  const generation = await currentGeneration(hp);
  const items = [], canvases = [];
  hp.forEachItem(it => {
    if (it._nda_instant) return;
    if (/^ROOT\.TH[123]/.test(it._kind || '')) items.push(it);
    else if (typeof it._nda_canvas_histogram_folders === 'string') canvases.push(it);
  });
  const baselines = new Map();
  const capture = (obj, key) => {
    if (baselines.has(key)) return;
    const sums = {};
    for (const k of SUMS) sums[k] = obj[k];
    baselines.set(key, { arr: Float64Array.from(obj.fArray), sumw2: obj.fSumw2 ? Array.from(obj.fSumw2) : null, sums });
  };
  const collect = async list => {
    let next = 0;
    const worker = async () => {
      while (next < list.length) {
        const it = list[next++];
        const obj = await origGet.call(hp, it, hp.itemFullName(it));
        if (isHist(obj)) capture(obj, hp.itemFullName(it));
        else if (obj?._typename === 'TCanvas') visitCanvasHistograms(hp, it, obj, capture);
      }
    };
    await Promise.all([worker(), worker(), worker(), worker(), worker(), worker()]);
  };
  await collect(items);
  await collect(canvases);
  genCache = null;
  if (await currentGeneration(hp) !== generation)
    throw new Error('the analyzer was reset during the browser reset');
  state.baselines = baselines;
  state.generation = generation;
  state.since = new Date().toLocaleTimeString();
  state.note = `Browser reset at ${state.since}: ${baselines.size} histograms (other browsers are not affected)`;
  showNote();
}

proto.executeCommand = async function(itemname, elem, ...rest) {
  const isReset = itemname.endsWith('/ResetBrowser') || itemname === 'ResetBrowser';
  const isClear = itemname.endsWith('/ClearBrowserReset') || itemname === 'ClearBrowserReset';
  if (!isReset && !isClear)
    return origExecute.call(this, itemname, elem, ...rest);
  const flash = color => {
    if (!elem) return;
    elem.style.backgroundColor = color;
    if (color) setTimeout(() => { elem.style.backgroundColor = ''; }, 2000);
  };
  flash('yellow');
  try {
    if (isReset) {
      state.resetting = true;
      ++state.revision;
      tofMonitor.clear('Browser reset in progress');
      await resetHere(this);
      ++state.revision;
      tofMonitor.clear('Since browser reset ' + state.since);
    } else {
      clearBaselines(null);
    }
    flash('green');
    return 'true';
  } catch (err) {
    clearBaselines(`Browser reset failed: ${err.message}`);
    flash('red');
    return 'false';
  } finally {
    state.resetting = false;
  }
};
)JS";
}

}  // namespace nda::monitor
