import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(new URL('../core/monitor/BrowserResetScript.cc', import.meta.url), 'utf8');
const script = source.split('R"JS(')[1].split(')JS"')[0].replace(/^import .*;\n/gm, '');
const folder = 'Channels/192.0.2.16/leading_minus_sc1_pair/';
const histItem = { path: folder + 'ch05', _kind: 'ROOT.TH1D' };
const canvasItem = { path: folder + 'MRPC0_U', _kind: 'ROOT.TCanvas', _nda_canvas_same_folder: true };
const hist = { _typename: 'TH1D', fName: 'ch05', fTitle: 'channel', fArray: [0, 4, 0], fEntries: 4 };
let generation = 'first';
class HierarchyPainter {
  itemFullName(item) { return item.path; }
  forEachItem(fn) { fn(histItem); fn(canvasItem); }
  async getOnlineItem(item) {
    const copy = JSON.parse(JSON.stringify(hist));
    if (item === histItem) return copy;
    return { _typename: 'TCanvas', fPrimitives: { arr: [
      { _typename: 'TPad', fPrimitives: { arr: [copy] } },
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
