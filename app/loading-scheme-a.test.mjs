import assert from "node:assert/strict";
import {test} from "node:test";
import {readFile} from "node:fs/promises";
import {delimitedRevision} from "./preview-interaction.ts";
import {workbookIndex} from "./worksheet-preview.ts";
import {ImageBudget,skipHighlighting} from "./load-budget.ts";
import {checkAssets} from "./load-generation.ts";
import {notifyRequestChange,requestChanges,saveReply} from "./request-files.ts";
import {createWarmStandby} from "./warm-standby.ts";

test("layout, initial view and sheet re-selection share the document's lazy grid", () => {
  const file = {body:"1 sheets\n## Sheet\n| Row | A |\n| --- | --- |\n| 1 | a |"};
  const layout = workbookIndex(file)[0].grid;
  assert.equal(layout.readRow(0)[1],"a");
  assert.equal(workbookIndex(file)[0].grid,layout);
  assert.notEqual(workbookIndex({...file})[0].grid,layout);
});

test("edit validation and displayed CSV/TSV grid share only an identical body revision", () => {
  for (const separator of [",","\t"]) {
    const parse = delimitedRevision(separator);
    const body = ["name","value"].join(separator) + "\n" + ["item","1"].join(separator);
    const validated = parse(body);
    assert.equal(parse(body),validated);
    parse.clear();
    assert.notEqual(parse(body),validated);
    assert.equal(parse(body + '"'),null);
    assert.deepEqual(parse(body + "2").rows,[["item","12"]]);
  }
});

test("highlight follows the displayed chunk and replacing a file commits the final native frame", async () => {
  assert.equal(skipHighlighting("let a=1\n"),false);
  assert.equal(skipHighlighting("x".repeat(2049)),true);
  const app = await readFile(new URL("./App.tsx",import.meta.url),"utf8");
  assert.match(app,/computed\(\(\) => f.body !== undefined && skipHighlighting\(viewBody\(\)\)\)/);
  assert.match(app,/if \(frame\) win.setBounds\(frame\)/);
});

test("change hints are coalesced across reads; dropped hints retry; cleanup detaches the timer", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  const change = requestChanges();
  notifyRequestChange(); notifyRequestChange(); // During the first authoritative read.
  await change.wait(Infinity);
  let wakes = 0;
  const wait = () => change.wait(Infinity).then(() => ++wakes);
  let pending = wait();
  await Promise.resolve(); assert.equal(wakes,0);
  notifyRequestChange(); await pending;
  pending = wait(); t.mock.timers.tick(239); await Promise.resolve(); assert.equal(wakes,1);
  t.mock.timers.tick(1); await pending;
  pending = wait(); change.close(); await pending;
  assert.equal(wakes,3);
});

test("a superseded Office asset batch never dispatches the remaining filesystem work", async () => {
  let live = true, calls = 0;
  const items = Array.from({length:256},(_,i) => i);
  await assert.rejects(checkAssets(items,() => live,async x => {
    ++calls; await Promise.resolve(); live = false; return x;
  }),/closed/);
  assert.equal(calls,12);
  assert.deepEqual(await checkAssets(items,() => true,async x => x),items);
});

test("no file-change event can authorize a save result for another revision", () => {
  for (const status of ["saved","limit","invalid","conflict"]) {
    assert.equal(saveReply({revision:2,status},2),status);
    assert.equal(saveReply({revision:1,status},2),null);
    assert.equal(saveReply({revision:"2",status},2),null);
  }
  assert.equal(saveReply({revision:2,status:"ok"},2),"error");
});

test("memory pressure survives heavy-to-light replacement, exits without publishing a warm marker", async () => {
  const ledger = new ImageBudget();
  assert.equal(ledger.shouldRecycleOnHide(),false);
  for (const kind of ["image","pdf-body","pdf-thumbnail","office","nested-media","media"]) {
    ledger.account(kind,"asset",1024,512);
    ledger.account(kind,"asset",1024,512);
    assert.deepEqual(ledger.estimate(kind),{count:1,bytes:1024*512*8+65536});
  }
  assert.equal(ledger.shouldRecycleOnHide(),false);
  ledger.account("office","very-large",6400,4000);
  assert.equal(ledger.shouldRecycleOnHide(),true);
  let quits = 0, markers = 0;
  const standby = createWarmStandby(2500,Promise.resolve({
    publish:async () => { markers++; }, remove:async () => {},
  }),() => { quits++; });
  await standby.enter(() => false,true);
  await standby.enter(() => true,ledger.shouldRecycleOnHide());
  assert.equal(markers,0); assert.equal(quits,1);
});

test("one 12 MP image, PDF or 4K video can reopen hot; repeated heavy assets still retire the runner", async () => {
  for (const [kind,width,height] of [["image",4000,3000],["pdf-body",1600,2200],["media",3840,2160]]) {
    const ledger = new ImageBudget();
    let quits = 0, markers = 0;
    const standby = createWarmStandby(2500,Promise.resolve({
      publish:async () => { markers++; }, remove:async () => {},
    }),() => { quits++; });
    ledger.account(kind,"one",width,height);
    ledger.account(kind,"one",width,height);
    await standby.enter(() => true,ledger.shouldRecycleOnHide());
    assert.equal(markers,1); assert.equal(quits,0);
    await standby.cancel();
    ledger.account(kind,"two",width,height);
    assert.equal(ledger.shouldRecycleOnHide(),false);
    ledger.account(kind,"three",width,height);
    assert.equal(ledger.shouldRecycleOnHide(),true);
  }
  const ledger = new ImageBudget();
  assert.equal(ledger.reserve("one",4000,3000),true);
  assert.equal(ledger.reserve("two",4000,3000),true);
  assert.equal(ledger.reserve("three",4000,3000),false,"the independent live bitmap cap is unchanged");
});
