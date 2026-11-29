import assert from "node:assert/strict";
import { mkdtemp, mkdir, readFile, readdir, rm, rmdir, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { test } from "node:test";
import { readPreferences, writePreferences } from "./preview-preferences.ts";
import { createWarmStandby, standbyMilliseconds, warmMarker } from "./warm-standby.ts";

const source = file => readFile(new URL(file, import.meta.url), "utf8");

test("catalog stacks summary, header and virtual list vertically while keeping the columns aligned", async () => {
  const overview = await source("./ui/OverviewPreview.tsx");
  assert.match(overview, /const column = \{flexDirection:"column",width:"100%"\}/);
  assert.match(overview, /const stack = \{\.\.\.column,flex:1,minHeight:0\}/);
  assert.match(overview, /flexDirection:"row",justifyContent:"space-between",alignItems:"center",\s*height:38 \* metaScale\(\),flexShrink:0/);
  assert.match(overview, /<List each=\{ordered\(\)\}[\s\S]*?style=\{stack\}/);
  assert.match(overview, /nameStyle = \{flex:1,minWidth:0,.*numberOfLines:1,textOverflow:"ellipsis-middle"/);
  for (const key of ["size", "packed", "modified"]) {
    assert.ok(overview.includes('style={meta("' + key + '",props.metaScale)}'));
    assert.ok(overview.includes('style={meta("' + key + '",metaScale())}'));
  }
});

test("the dismissible read-only pill leaves space for the document without drawing a full-width bar", async () => {
  const chrome = await source("./ui/PreviewChrome.tsx");
  const app = await source("./App.tsx");
  assert.match(chrome, /if \(props.onDismiss\) return <View[\s\S]*?<Button onPress=\{props.onDismiss\}/);
  assert.match(chrome, /if \(props.onDismiss\) return <View[^>]*>[^]*?flexShrink:0,paddingRight:space.md,paddingBottom:space.md,\s*flexDirection:"column",alignItems:"flex-end"[^]*?style=\{\{maxWidth:"80%"/);
  assert.match(app, /f.readOnlyReason\) return !readOnlyDismissed\(\).*\s*<PreviewNotice label=\{info\} dismissLabel=/);
  assert.match(app, /onDismiss=\{\(\) => \{[^}]*readOnlyDismissed.set\(true\)/);
});

test("global preferences merge concurrent writers and preserve every unrelated value", async () => {
  const dir = await mkdtemp(join(tmpdir(), "preview-prefs-"));
  const path = join(dir, "Preview", "preferences.json");
  try {
    assert.deepEqual(await readPreferences(path, true), {pinHeader:true,overviewSort:null});
    await writePreferences(path, {pinHeader:false});
    assert.equal(await readFile(path,"utf8"), '{"pinHeader":false}');
    const unknown = '"enableFontPreview":true,"other":{"pinHeader":false,"n":90071992547409931,"s":"},\\\""}';
    await writeFile(path, '\uFEFF{ ' + unknown + ',"pinHeader":false,"overviewSort":{"key":"name","asc":true} }');
    const overviewSort = {key:"modified",asc:false};
    const lock = path + ".lock";
    await mkdir(lock);
    const writes = Promise.all([writePreferences(path,{pinHeader:true}),writePreferences(path,{overviewSort})]);
    await rmdir(lock);
    await writes;
    assert.deepEqual(await readPreferences(path),{pinHeader:true,overviewSort});
    assert.ok((await readFile(path,"utf8")).includes(unknown));
    assert.deepEqual(await readdir(join(dir, "Preview")),["preferences.json"]);
    await writeFile(path, "{malformed");
    await assert.rejects(writePreferences(path,{pinHeader:true}));
    assert.equal(await readFile(path,"utf8"),"{malformed");
  } finally { await rm(dir,{recursive:true,force:true}); }
});

test("standby removes its PID marker before reuse, then expires on the next close", {timeout:1500}, async () => {
  const dir = await mkdtemp(join(tmpdir(),"preview-warm-"));
  const marker = warmMarker(dir,"4321");
  const exit = Promise.withResolvers();
  let quits = 0;
  const standby = createWarmStandby(65,Promise.resolve(marker),() => { quits++; exit.resolve(); });
  try {
    for (const [input,value] of [[undefined,2500],["invalid",2500],["0",0],["50",50],["7000",5000]])
      assert.equal(standbyMilliseconds(input),value);
    for (const pid of ["0","../123","4294967296"]) assert.equal(warmMarker(dir,pid),undefined);
    await standby.enter(() => true);
    assert.equal(await readFile(join(dir,"warm-4321"),"utf8"),"4321");
    await standby.cancel();
    assert.deepEqual(await readdir(dir),[]);
    await sleep(85);
    assert.equal(quits,0);
    await standby.enter(() => true);
    await exit.promise;
    assert.deepEqual(await readdir(dir),[]);
    await createWarmStandby(0,Promise.resolve(marker),() => { quits++; }).enter(() => true);
    assert.equal(quits,2);
    assert.deepEqual(await readdir(dir),[]);
  } finally { await standby.cancel(); await rm(dir,{recursive:true,force:true}); }
});

test("a request arriving during marker publication cannot be closed by a stale generation", async () => {
  const started = Promise.withResolvers(), allowPublish = Promise.withResolvers();
  let quits = 0, markerExists = false;
  const standby = createWarmStandby(5,Promise.resolve({
    async publish(current) {
      started.resolve();
      await allowPublish.promise;
      assert.equal(current(),false);
      markerExists = true; // Model an atomic rename already in progress.
    },
    async remove() { markerExists = false; },
  }),() => { quits++; });
  const closing = standby.enter(() => true);
  await started.promise;
  const waking = standby.cancel();
  allowPublish.resolve();
  await Promise.all([closing,waking]);
  await sleep(15);
  assert.equal(markerExists,false);
  assert.equal(quits,0);
});

test("closing hides and drops the active document before publishing its terminal and warm markers", async () => {
  const app = await source("./App.tsx");
  const release = app.slice(app.indexOf("function releaseContent()"),app.indexOf("async function hide("));
  for (const statement of ["draft = undefined","initialTable = undefined","resetChrome()","item.set(null)",
    'viewBody.set("")',"chunk.set(undefined)","cancelAnimationFrame(resizeFrame)"])
    assert.ok(release.includes(statement), statement);
  assert.match(app,/win.hide\(\);\s*win.set\(\{level:"normal"\}\);\s*releaseContent\(\);[\s\S]*?mark\(request, action\)[\s\S]*?closing === serial\) await standby.enter/);
  assert.match(app,/ticket:\+\+serial, wake:standby.cancel\(\)[\s\S]*?await wake;\s*if \(ticket === serial\) await load/);
});
