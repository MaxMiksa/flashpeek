import assert from "node:assert/strict";
import {readFileSync} from "node:fs";
import {stripTypeScriptTypes} from "node:module";
import {test} from "node:test";
import {createNavigationIntent, hasUnsavedDraft} from "./preview-interaction.ts";

// Exercise the App's draft handlers with deferred host receipts, not a second
// implementation of the state machine or timing-dependent sleeps.
const source = readFileSync(new URL("./App.tsx", import.meta.url), "utf8");
function section(first, last) {
  const start = source.indexOf(first), end = source.indexOf(last, start);
  assert.ok(start >= 0 && end > start);
  return source.slice(start, end);
}
const start = new Function("createNavigationIntent", "hasUnsavedDraft", "return " + stripTypeScriptTypes(`function start(saveMode,extension,initial = "first") {
  const active = {saveMode,name:"example.ts",ext:"ts"};
  const edit = {item:active,value:initial,saved:"original",status:"dirty"};
  const textLimit = 160 * 1024, saveDelay = 450;
  let draft = edit, closing = false, editorBookmark, nextTimer;
  const opened = [], sent = [], hidden = [];
  const navigation = createNavigationIntent();
  const dismissing = Object.assign(() => closing, {set(value) { closing = value; }});
  const item = () => active, sourceMode = () => true, configExtension = () => extension;
  const setStatus = (edit,status) => { edit.status = status; };
  const hide = async action => { hidden.push(action); };
  const AlertDialog = {show:async options => { opened.push(options); return {action:"keep"}; }};
  const saveLabel = status => status;
  const setTimeout = callback => (nextTimer = callback);
  const clearTimeout = callback => { if (nextTimer === callback) nextTimer = undefined; };
  const send = (_edit,body) => new Promise(resolve => { sent.push({body,resolve}); });
  ${section("  function schedule(", "  async function send(")}
  ${section("  function saveExplicit(", "  async function presentWithLauncher(")}
  return {edit, sent, hidden, opened, dismiss, press:() => saveExplicit(edit),
    change:value => changed(active,value), switchDraft:() => { draft = undefined; }, timer:() => nextTimer};
}`))(createNavigationIntent, hasUnsavedDraft);

test("Ctrl+S preserves the latest explicitly requested manual snapshot, not later typing", async () => {
  assert.match(source, /keymap\.bind\("mod\+s", \(\) => \{ if \(draft && !dismissing\(\)\) void saveExplicit\(draft\);/);
  const h = start("manual");
  const first = h.press();
  h.change("second");
  const second = h.press();
  h.change("third");
  assert.equal(h.press(),second);
  h.change("not requested");
  assert.deepEqual(h.sent.map(call => call.body),["first"]);
  h.sent[0].resolve("saved");
  assert.equal(await first,"saved");
  assert.deepEqual(h.sent.map(call => call.body),["first","third"]);
  h.sent[1].resolve("saved");
  assert.equal(await second,"saved");
  assert.equal(h.edit.saved,"third");
  assert.equal(h.edit.value,"not requested");
  assert.equal(h.edit.status,"dirty");
  assert.equal(h.timer(),undefined);
});

test("manual Ctrl+S honors a valid snapshot queued during a definitely rejected save", async () => {
  const h = start("manual","json","{");
  const rejected = h.press();
  h.change('{"corrected":true}');
  const corrected = h.press();
  h.change('{"notRequested":true}');
  assert.equal(await rejected,"invalid");
  assert.deepEqual(h.sent.map(call => call.body),['{"corrected":true}']);
  h.sent[0].resolve("saved");
  assert.equal(await corrected,"saved");
  assert.equal(h.edit.saved,'{"corrected":true}');
  assert.equal(h.edit.status,"dirty");
});

test("queued manual save does not report success after an error, conflict, or draft replacement", async () => {
  for (const [outcome,replacement] of [["error",false],["conflict",false],["saved",true]]) {
    const h = start("manual");
    const first = h.press();
    h.change("second");
    const second = h.press();
    if (replacement) h.switchDraft();
    h.sent[0].resolve(outcome);
    assert.deepEqual(await Promise.all([first,second]),[outcome,replacement ? "error" : outcome]);
    assert.deepEqual(h.sent.map(call => call.body),["first"]);
    if (outcome === "conflict") assert.equal(h.edit.status,"conflict");
  }
});

test("closing waits for an accepted follow-up save and keeps the draft if the write fails", async () => {
  for (const outcome of ["saved","error"]) {
    const h = start("manual");
    const first = h.press();
    h.change("second");
    const second = h.press();
    const closing = h.dismiss();
    h.sent[0].resolve("saved");
    await first;
    assert.deepEqual(h.sent.map(call => call.body),["first","second"]);
    assert.deepEqual(h.opened,[]);
    assert.deepEqual(h.hidden,[]);
    h.sent[1].resolve(outcome);
    assert.equal(await second,outcome);
    await closing;
    assert.equal(h.opened.length,outcome === "saved" ? 0 : 1);
    assert.deepEqual(h.hidden,outcome === "saved" ? ["closed"] : []);
  }
});

test("automatic saves still use the debounce after the active write", async () => {
  const h = start("auto");
  const first = h.press();
  h.change("second");
  assert.equal(h.press(),first);
  h.sent[0].resolve("saved");
  assert.equal(await first,"saved");
  assert.deepEqual(h.sent.map(call => call.body),["first"]);
  assert.equal(typeof h.timer(),"function");
  h.timer()();
  assert.deepEqual(h.sent.map(call => call.body),["first","second"]);
  h.sent[1].resolve("saved");
  assert.equal(await h.edit.pending,"saved");
});
