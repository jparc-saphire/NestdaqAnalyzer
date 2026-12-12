import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(new URL('../core/monitor/BrowserResetScript.cc', import.meta.url), 'utf8');
const script = source.split('R"JS(')[1].split(')JS"')[0].replace(/^import .*;\n/gm, '');
const folder = 'Channels/192.0.2.16/leading_minus_mrpc0_pair/';
const histItem = { path: folder + 'ch05', _kind: 'ROOT.TH1D' };
const canvasItem = { path: folder + 'MRPC0_U', _kind: 'ROOT.TCanvas', _nda_canvas_same_folder: true };
const hist = { _typename: 'TH1D', fName: 'ch05', fTitle: 'channel', fArray: [0, 4, 0], fEntries: 4 };
const selectedItem = { path: folder + 'ch05_t1', _kind: 'ROOT.TH1D' };
const selected = { _typename: 'TH1D', fName: 'ch05_t1', fArray: [0, 2, 0], fEntries: 2 };
const stripItem = { path: folder + 'ch05_strip4', _kind: 'ROOT.TH1D' };
const strip = { _typename: 'TH1D', fName: 'ch05_strip4', fArray: [0, 1, 0], fEntries: 1 };
let overlay = false, flatCanvas = false;
let generation = 'first';
class HierarchyPainter {
  itemFullName(item) { return item.path; }
  forEachItem(fn) {
    fn(histItem); fn(canvasItem);
    if (overlay) { fn(selectedItem); fn(stripItem); }
  }
  async getOnlineItem(item) {
    if (item === selectedItem) return JSON.parse(JSON.stringify(selected));
    if (item === stripItem) return JSON.parse(JSON.stringify(strip));
    const copy = JSON.parse(JSON.stringify(hist));
    if (item === histItem) return copy;
    const contents = [copy];
    if (overlay) contents.push(JSON.parse(JSON.stringify(selected)), JSON.parse(JSON.stringify(strip)));
    if (flatCanvas) return { _typename: 'TCanvas', fPrimitives: { arr: contents } };
    return { _typename: 'TCanvas', fPrimitives: { arr: [
      { _typename: 'TPad', fPrimitives: { arr: contents } },
      { _typename: 'TPad', fPrimitives: { arr: [] } }
    ] } };
  }
  async executeCommand() { return 'original'; }
}
const tofObservations = [], tofClears = [];
const createTofMonitor = () => ({
  observe(hp, item, rows, basis) {
    tofObservations.push({ path: hp.itemFullName(item), rows: JSON.parse(JSON.stringify(rows)), basis: { ...basis } });
  },
  clear(reason) { tofClears.push(reason); }
});
let now = 0;
class Clock extends Date { static now() { return now += 1000; } }
vm.runInNewContext(script, {
  HierarchyPainter, Date: Clock, createTofMonitor,
  httpRequest: async () => ({ fTitle: generation }),
  document: { getElementById: () => ({ style: {}, textContent: '' }) }
});
const painter = new HierarchyPainter();
const inPad = canvas => canvas.fPrimitives.arr[0].fPrimitives.arr[0];
assert.equal(await painter.executeCommand('Control/ResetBrowser'), 'true');
hist.fArray[1] = 9;
hist.fEntries = 9;
assert.equal((await painter.getOnlineItem(histItem)).fEntries, 5);
let displayed = inPad(await painter.getOnlineItem(canvasItem));
assert.equal(displayed.fEntries, 5);
assert.equal(displayed.fArray[1], 5);
assert.equal(hist.fEntries, 9);
assert.equal(await painter.executeCommand('Control/ClearBrowserReset'), 'true');
assert.equal(inPad(await painter.getOnlineItem(canvasItem)).fEntries, 9);
await painter.executeCommand('Control/ResetBrowser');
generation = 'second';
hist.fEntries = 2;
hist.fArray[1] = 2;
assert.equal(inPad(await painter.getOnlineItem(canvasItem)).fEntries, 2);
assert.equal((await painter.getOnlineItem(histItem)).fEntries, 2);
console.log('test_browser_reset: histogram and canvas checks passed');

await painter.executeCommand('Control/ClearBrowserReset');
histItem._kind = 'ROOT.TH2D';
hist._typename = 'TH2D';
hist.fArray = [0, 0, 0, 0, 4, 0, 0, 0, 0];
hist.fEntries = 4;
await painter.executeCommand('Control/ResetBrowser');
hist.fArray[4] = 7;
hist.fEntries = 7;
const correlation = inPad(await painter.getOnlineItem(canvasItem));
assert.equal(correlation.fArray[4], 3);
assert.equal(correlation.fEntries, 3);
assert.equal(hist.fArray[4], 7);
console.log('test_browser_reset: two dimensional canvas checks passed');

await painter.executeCommand('Control/ClearBrowserReset');
overlay = true;
histItem._kind = 'ROOT.TH1D';
hist._typename = 'TH1D';
hist.fArray = [0, 9, 0];
hist.fEntries = 9;
await painter.executeCommand('Control/ResetBrowser');
hist.fArray[1] = hist.fEntries = 12;
selected.fArray[1] = selected.fEntries = 4;
strip.fArray[1] = strip.fEntries = 2;
for (const flat of [false, true]) {
  flatCanvas = flat;
  const canvas = await painter.getOnlineItem(canvasItem);
  const objects = flat ? canvas.fPrimitives.arr : canvas.fPrimitives.arr[0].fPrimitives.arr;
  assert.equal(objects[0].fEntries, 3);
  assert.equal(objects[1].fEntries, 2);
  assert.equal(objects[1].fArray[1], 2);
  assert.equal(objects[2].fEntries, 1);
  assert.equal(objects[2].fArray[1], 1);
}
assert.equal((await painter.getOnlineItem(selectedItem)).fEntries, 2);
assert.equal((await painter.getOnlineItem(stripItem)).fEntries, 1);
assert.equal(selected.fEntries, 4);
generation = 'third';
selected.fArray[1] = selected.fEntries = 1;
assert.equal((await painter.getOnlineItem(canvasItem)).fPrimitives.arr[1].fEntries, 1);
console.log('test_browser_reset: summary and individual overlay checks passed');


const prefix = 'nested/server/Objects/';
const analysisFolder = 'DAQ/analysis/MRPC/leading_minus_sc_pair/leading_minus_sc1_pair';
const sourceFolders = ['Channels/192.0.2.16/leading_minus_sc1_pair',
                       'Channels/192.0.2.17/leading_minus_sc1_pair', '', '', '', '', '', ''];
const sourceItem = { path: prefix + analysisFolder + '/MRPC0_U', _kind: 'ROOT.TCanvas',
  _nda_canvas_same_folder: true, _nda_canvas_folder: analysisFolder,
  _nda_canvas_histogram_folders: sourceFolders.join('\n') };
const rawItem = { path: prefix + sourceFolders[0] + '/ch05', _kind: 'ROOT.TH1D' };
const rawSelectedItem = { path: prefix + sourceFolders[0] + '/ch05_t1', _kind: 'ROOT.TH1D' };
const otherRawItem = { path: prefix + sourceFolders[1] + '/ch05', _kind: 'ROOT.TH1D' };
const rawCanvasItem = { path: prefix + sourceFolders[0] + '/MRPC0_U',
  _kind: 'ROOT.TCanvas', _nda_canvas_same_folder: true };
const raw = { _typename: 'TH1D', fName: 'ch05', fArray: [0, 4, 0], fSumw2: [0, 4, 0], fEntries: 4 };
const rawSelected = { _typename: 'TH1D', fName: 'ch05_t1', fArray: [0, 2, 0], fEntries: 2 };
const otherRaw = { _typename: 'TH1D', fName: 'ch05', fArray: [0, 10, 0], fEntries: 10 };
let sourceGeneration = 'source-first', sourcesVisible = false;
const sourceRequests = [];
const copy = value => JSON.parse(JSON.stringify(value));
class SourceHierarchyPainter {
  itemFullName(item) { return item.path; }
  forEachItem(fn) {
    fn(sourceItem);
    if (sourcesVisible) for (const item of [rawItem, rawSelectedItem, otherRawItem, rawCanvasItem]) fn(item);
  }
  async getOnlineItem(item) {
    sourceRequests.push(item);
    if (item === rawItem) return copy(raw);
    if (item === rawSelectedItem) return copy(rawSelected);
    if (item === otherRawItem) return copy(otherRaw);
    const contents = [copy(raw), copy(rawSelected)];
    if (item === rawCanvasItem) return { _typename: 'TCanvas', fPrimitives: { arr: contents } };
    return { _typename: 'TCanvas', fPrimitives: { arr: [
      { _typename: 'TPad', fNumber: 2, fPrimitives: { arr: [copy(otherRaw)] } },
      { _typename: 'TPad', fNumber: 1, fPrimitives: { arr: [
        { _typename: 'TPad', fNumber: 7, fPrimitives: { arr: contents } }
      ] } },
      { _typename: 'TPad', fNumber: 4, fPrimitives: { arr: [] } }
    ] } };
  }
  async executeCommand() { return 'source-original'; }
}
vm.runInNewContext(script, {
  HierarchyPainter: SourceHierarchyPainter, Date: Clock, createTofMonitor,
  httpRequest: async () => ({ fTitle: sourceGeneration }),
  document: { getElementById: () => ({ style: {}, textContent: '' }) }
});
const sourcePainter = new SourceHierarchyPainter();
const sourceHistograms = canvas => canvas.fPrimitives.arr[1].fPrimitives.arr[0].fPrimitives.arr;
assert.equal(await sourcePainter.executeCommand('Control/ResetBrowser'), 'true');
assert.deepEqual(sourceRequests, [sourceItem]);
raw.fArray[1] = raw.fSumw2[1] = raw.fEntries = 9;
rawSelected.fArray[1] = rawSelected.fEntries = 5;
otherRaw.fArray[1] = otherRaw.fEntries = 14;
let sourceDisplay = await sourcePainter.getOnlineItem(sourceItem);
assert.equal(sourceDisplay.fPrimitives.arr[0].fPrimitives.arr[0].fEntries, 4);
let sourceHists = sourceHistograms(sourceDisplay);
assert.equal(sourceHists[0].fArray[1], 5);
assert.equal(sourceHists[0].fSumw2[1], 5);
assert.equal(sourceHists[0].fEntries, 5);
assert.equal(sourceHists[1].fArray[1], 3);
assert.equal(sourceHists[1].fEntries, 3);
assert.equal((await sourcePainter.getOnlineItem(rawItem)).fEntries, 5);
assert.equal((await sourcePainter.getOnlineItem(rawSelectedItem)).fEntries, 3);
assert.equal((await sourcePainter.getOnlineItem(otherRawItem)).fEntries, 4);
const rawDisplay = (await sourcePainter.getOnlineItem(rawCanvasItem)).fPrimitives.arr;
assert.equal(rawDisplay[0].fEntries, 5);
assert.equal(rawDisplay[1].fEntries, 3);
assert.equal(raw.fEntries, 9);
assert.equal(rawSelected.fEntries, 5);
assert.equal(await sourcePainter.executeCommand('Control/ClearBrowserReset'), 'true');
assert.equal(sourceHistograms(await sourcePainter.getOnlineItem(sourceItem))[0].fEntries, 9);
sourcesVisible = true;
assert.equal(await sourcePainter.executeCommand('Control/ResetBrowser'), 'true');
raw.fArray[1] = raw.fSumw2[1] = raw.fEntries = 12;
rawSelected.fArray[1] = rawSelected.fEntries = 6;
otherRaw.fArray[1] = otherRaw.fEntries = 16;
sourceDisplay = await sourcePainter.getOnlineItem(sourceItem);
sourceHists = sourceHistograms(sourceDisplay);
assert.equal(sourceHists[0].fEntries, 3);
assert.equal(sourceHists[1].fEntries, 1);
assert.equal(sourceDisplay.fPrimitives.arr[0].fPrimitives.arr[0].fEntries, 2);
assert.equal((await sourcePainter.getOnlineItem(rawItem)).fEntries, 3);
sourceGeneration = 'source-second';
raw.fArray[1] = raw.fSumw2[1] = raw.fEntries = 2;
rawSelected.fArray[1] = rawSelected.fEntries = 1;
assert.equal(sourceHistograms(await sourcePainter.getOnlineItem(sourceItem))[0].fEntries, 2);
assert.equal((await sourcePainter.getOnlineItem(rawItem)).fEntries, 2);
assert.equal(await sourcePainter.executeCommand('Control/Other'), 'source-original');
console.log('test_browser_reset: source canvas and nested hierarchy checks passed');

await painter.executeCommand('Control/ClearBrowserReset');
Object.assign(hist, {
  fArray: [0, 2, 5, 3, 0], fEntries: 10, fTsumw: 10, fTsumw2: 10,
  fTsumwx: 16, fTsumwx2: 30.5, fXaxis: { fNbins: 3, fXmin: 0, fXmax: 3, fXbins: [] }
});
const clearsBefore = tofClears.length;
await painter.executeCommand('Control/ResetBrowser');
assert.equal(tofClears.length, clearsBefore + 2);
Object.assign(hist, {
  fArray: [0, 3, 6, 11, 0], fEntries: 20, fTsumw: 20, fTsumw2: 20,
  fTsumwx: 38, fTsumwx2: 83
});
await painter.getOnlineItem(histItem);
let observed = tofObservations.at(-1);
assert.equal(observed.rows.length, 1);
assert.equal(observed.rows[0].key, histItem.path);
assert.deepEqual(observed.rows[0].hist.fArray, [0, 1, 1, 8, 0]);
assert.equal(observed.rows[0].hist.fTsumw, 10);
assert.equal(observed.rows[0].hist.fTsumwx, 22);
assert.equal(observed.rows[0].hist.fTsumwx2, 52.5);
assert.ok(observed.basis.since);
assert.deepEqual(hist.fArray, [0, 3, 6, 11, 0]);
await painter.getOnlineItem(selectedItem);
assert.equal(tofObservations.at(-1).rows.length, 0, 'Red histograms are not passed to statistics');
await painter.executeCommand('Control/ClearBrowserReset');
await painter.getOnlineItem(histItem);
observed = tofObservations.at(-1);
assert.equal(observed.rows[0].hist.fTsumw, 20);
assert.equal(observed.rows[0].hist.fTsumwx, 38);
assert.equal(observed.basis.since, null);
await painter.executeCommand('Control/ResetBrowser');
Object.assign(hist, {
  fArray: [0, 0, 1, 1, 0], fEntries: 2, fTsumw: 2, fTsumw2: 2,
  fTsumwx: 4, fTsumwx2: 8.5
});
await painter.getOnlineItem(histItem);
observed = tofObservations.at(-1);
assert.equal(observed.rows[0].hist.fTsumw, 2);
assert.equal(observed.basis.since, null);
assert.match(tofClears.at(-1), /contents changed/);
await painter.executeCommand('Control/ResetBrowser');
generation = 'fourth';
await painter.getOnlineItem(histItem);
assert.equal(tofObservations.at(-1).basis.generation, 'fourth');
assert.equal(tofObservations.at(-1).basis.since, null);
assert.match(tofClears.at(-1), /analyzer was reset/);
await sourcePainter.executeCommand('Control/ClearBrowserReset');
await sourcePainter.getOnlineItem(sourceItem);
observed = tofObservations.at(-1);
assert.equal(observed.rows.length, 2);
const observedSources = new Map(observed.rows.map(row => [row.key, row.hist]));
assert.equal(observedSources.get(rawItem.path).fEntries, raw.fEntries);
assert.equal(observedSources.get(otherRawItem.path).fEntries, otherRaw.fEntries);
assert.equal(observedSources.has(rawSelectedItem.path), false);
for (const observation of tofObservations)
  assert.ok(observation.rows.every(row => !row.key.endsWith('_t1')), 'Red histograms never enter statistics');
console.log('test_browser_reset: TOF statistics use the displayed distribution and canonical sources');
