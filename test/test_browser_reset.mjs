import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(new URL('../core/monitor/BrowserResetScript.cc', import.meta.url), 'utf8');
const script = source.split('R"JS(')[1].split(')JS"')[0].replace(/^import .*;\n/gm, '');
const folder = 'Channels/192.0.2.16/leading_minus_sc1_pair/';
const histItem = { path: folder + 'ch05', _kind: 'ROOT.TH1D' };
const canvasItem = { path: folder + 'MRPC0_U', _kind: 'ROOT.TCanvas', _nda_canvas_same_folder: true };
const hist = { _typename: 'TH1D', fName: 'ch05', fTitle: 'channel', fArray: [0, 4, 0], fEntries: 4 };
const selectedItem = { path: folder + 'ch05_t1', _kind: 'ROOT.TH1D' };
const selected = { _typename: 'TH1D', fName: 'ch05_t1', fArray: [0, 2, 0], fEntries: 2 };
let overlay = false, flatCanvas = false;
let generation = 'first';
class HierarchyPainter {
  itemFullName(item) { return item.path; }
  forEachItem(fn) { fn(histItem); fn(canvasItem); if (overlay) fn(selectedItem); }
  async getOnlineItem(item) {
    if (item === selectedItem) return JSON.parse(JSON.stringify(selected));
    const copy = JSON.parse(JSON.stringify(hist));
    if (item === histItem) return copy;
    const contents = overlay ? [copy, JSON.parse(JSON.stringify(selected))] : [copy];
    if (flatCanvas) return { _typename: 'TCanvas', fPrimitives: { arr: contents } };
    return { _typename: 'TCanvas', fPrimitives: { arr: [
      { _typename: 'TPad', fPrimitives: { arr: contents } },
      { _typename: 'TPad', fPrimitives: { arr: [] } }
    ] } };
  }
  async executeCommand() { return 'original'; }
}
let now = 0;
class Clock extends Date { static now() { return now += 1000; } }
vm.runInNewContext(script, {
  HierarchyPainter, Date: Clock,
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
for (const flat of [false, true]) {
  flatCanvas = flat;
  const canvas = await painter.getOnlineItem(canvasItem);
  const objects = flat ? canvas.fPrimitives.arr : canvas.fPrimitives.arr[0].fPrimitives.arr;
  assert.equal(objects[0].fEntries, 3);
  assert.equal(objects[1].fEntries, 2);
  assert.equal(objects[1].fArray[1], 2);
}
assert.equal((await painter.getOnlineItem(selectedItem)).fEntries, 2);
assert.equal(selected.fEntries, 4);
generation = 'third';
selected.fArray[1] = selected.fEntries = 1;
assert.equal((await painter.getOnlineItem(canvasItem)).fPrimitives.arr[1].fEntries, 1);
console.log('test_browser_reset: summary and individual overlay checks passed');
