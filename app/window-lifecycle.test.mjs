import assert from "node:assert/strict";
import { mkdtemp, mkdir, readFile, readdir, rm, rmdir, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { test } from "node:test";
import { readPreferences, writePreferences } from "./preview-preferences.ts";
import { interpolatePreviewFrame, previewFrame, previewResizeAnchor } from "./preview-zoom.ts";
import { createWarmStandby, primedMarker, standbyMilliseconds, warmMarker } from "./warm-standby.ts";

const source = file => readFile(new URL(file, import.meta.url), "utf8");

test("abandoning a preparing request leaves the receiver available to the next delivery", async () => {
  const app = await source("./App.tsx");
  assert.match(app, /const abandon = \(\) => \{ if \(!stale\(\) && !item\(\)\) arm\(\); \}/);
  assert.match(app, /function receive\([\s\S]*?clearTimeout\(timer\);\s*queued = \{request, ticket:\+\+serial/);
  assert.match(app, /function arm\([\s\S]*?const ticket = serial;[\s\S]*?if \(ticket === serial && !item\(\)\) Application.quit\(\)/);
});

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

test("the dismissible read-only pill floats above the document without reserving a layout row", async () => {
  const chrome = await source("./ui/PreviewChrome.tsx");
  const app = await source("./App.tsx");
  assert.match(chrome, /if \(props.onDismiss\) return <View[\s\S]*?<Button onPress=\{props.onDismiss\}/);
  assert.match(chrome, /if \(props.onDismiss\) return <View[^>]*>[^]*?position:"absolute",bottom:space.md,right:space.md,left:space.md,zIndex:1,\s*flexDirection:"column",alignItems:"flex-end"[^]*?style=\{\{maxWidth:"80%"/);
  assert.match(app, /f.readOnlyReason\) return !readOnlyDismissed\(\).*\s*<PreviewNotice label=\{info\} dismissLabel=/);
  assert.match(app, /onDismiss=\{\(\) => \{[^}]*readOnlyDismissed.set\(true\)/);
});

test("global preferences merge concurrent writers and preserve every unrelated value", async () => {
  const dir = await mkdtemp(join(tmpdir(), "preview-prefs-"));
  const path = join(dir, "FlashPeek", "preferences.json");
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
    assert.deepEqual(await readdir(join(dir, "FlashPeek")),["preferences.json"]);
    await writeFile(path, "{malformed");
    await assert.rejects(writePreferences(path,{pinHeader:true}));
    assert.equal(await readFile(path,"utf8"),"{malformed");
  } finally { await rm(dir,{recursive:true,force:true}); }
});

test("the preference snapshot follows UI writes, external changes, and the caller's legacy fallback", async () => {
  const dir = await mkdtemp(join(tmpdir(),"preview-prefs-cache-"));
  const path = join(dir,"preferences.json");
  try {
    await writeFile(path,'{"overviewSort":{"key":"size","asc":true}}');
    const first = await readPreferences(path,true);
    first.overviewSort.key = "name";
    assert.deepEqual(await readPreferences(path,false),{pinHeader:false,overviewSort:{key:"size",asc:true}});
    await writePreferences(path,{pinHeader:false});
    assert.equal((await readPreferences(path,true)).pinHeader,false);
    await writeFile(path,'{"pinHeader":true}');
    assert.deepEqual(await readPreferences(path),{pinHeader:true,overviewSort:null});
    await writeFile(path,"{malformed");
    await assert.rejects(readPreferences(path));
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

test("primed marker is PID-bound, independently removable, and cancelled publications stay hidden", async () => {
  const dir = await mkdtemp(join(tmpdir(),"preview-primed-"));
  try {
    for (const pid of ["0","../123","4294967296"]) assert.equal(primedMarker(dir,pid),undefined);
    const marker = primedMarker(dir,"4321");
    await marker.publish(() => false);
    assert.deepEqual(await readdir(dir),[]);
    await marker.publish(() => true);
    assert.equal(await readFile(join(dir,"primed-4321"),"utf8"),"4321");
    await marker.remove();
    assert.deepEqual(await readdir(dir),[]);
    const app = await source("./App.tsx");
    assert.match(app,/ready\(\);\s*requestAnimationFrame\(\(\) =>/);
    assert.match(app,/primeCurrent = \(\) => !primeCancelled && serial === 0 && !item\(\) && primingShell\(\)/);
    assert.match(app,/function receive\([\s\S]*?void cancelPrime\(\)/);
    assert.match(app,/primeFile\.publish\(primeCurrent\)/);
  } finally { await rm(dir,{recursive:true,force:true}); }
});

test("resident idle has no expiry, switching back restores a finite lease", async () => {
  let quits = 0, published = 0;
  const standby = createWarmStandby(10, Promise.resolve({
    async publish() { ++published; }, async remove() {},
  }), () => { ++quits; });
  await standby.enter(() => true, true, true);
  await sleep(35);
  assert.equal(quits,0);
  assert.equal(published,1);
  await standby.cancel();
  await standby.enter(() => true);
  await sleep(35);
  assert.equal(quits,1);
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
  for (const statement of ["draft = undefined","tableRevision = undefined","resetChrome()","item.set(null)",
    'viewBody.set("")',"chunk.set(undefined)","cancelAnimationFrame(resizeFrame)","cancelContentFrames()","oldTable?.clear()"])
    assert.ok(release.includes(statement), statement);
  assert.match(app,/win.hide\(\);\s*if \(fullScreen\(\)\) win.setMode\("normal"\);\s*win.set\(\{level:"normal"\}\);\s*releaseContent\(\);[\s\S]*?mark\(request, action\)[\s\S]*?closing === serial\) await standby.enter/);
  assert.match(app,/ticket:\+\+serial, wake:standby.cancel\(\)[\s\S]*?if \(ticket === serial\) await load\(request, ticket, undefined, monitor, wake\)/);
  assert.match(app,/await waitForRequest\(request,[^]*?if \(!status\.isFile\(\)[^]*?await Promise\.all\(\[readFile\(request, "utf8"\), wake\]\);\s*if \(stale\(\)\) return;[^]*?JSON\.parse\(payload\)/);
});

test("the first rail animates from the opening frame, not a stale hidden frame", () => {
  const work = {origin:{x:-1920,y:0},size:{width:1920,height:1000}};
  const otherWork = {origin:{x:0,y:0},size:{width:1920,height:1000}};
  const minimum = {width:280,height:200};
  const previous = previewFrame(minimum,undefined,otherWork,minimum);
  const frame = previewFrame({width:900,height:750},undefined,work,minimum);
  const opening = {frame,work,previous};
  const anchor = previewResizeAnchor(opening,{bounds:structuredClone(previous),display:{visibleBounds:otherWork}});
  assert.deepEqual(anchor.frame,frame);
  assert.deepEqual(anchor.work,work);
  const target = previewFrame({width:anchor.frame.size.width + 196,height:anchor.frame.size.height},
    anchor.frame,anchor.work,minimum);
  assert.deepEqual(interpolatePreviewFrame(anchor.frame,target,0),frame);
  assert.equal(target.size.height,frame.size.height);
  assert.equal(target.origin.x,frame.origin.x - 98);
  assert.deepEqual(previewResizeAnchor(opening,null),opening);

  const moved = {origin:{x:-1700,y:120},size:{width:820,height:690}};
  assert.deepEqual(previewResizeAnchor(opening,{bounds:moved,display:{visibleBounds:work}}),{frame:moved,work});
});

test("small worksheet fits with chrome and rails widen around the existing center", async () => {
  const {registerHooks} = await import("node:module");
  const hooks = registerHooks({resolve:(s,c,next) => next(["./markdown-table", "./ui/preview-theme"].includes(s) ? s + ".ts" : s,c)});
  const {previewWindowSize,sidebarSize} = await import("./preview-layout.ts");
  hooks.deregister();
  const {gridPanel} = await import("./worksheet-preview.ts");
  const work = {size:{width:1600,height:1000},origin:{x:0,y:0}};
  const panel = gridPanel(5,17,new Map(),true);
  assert.ok(panel.width >= 4 * 136 + 52 + 24 + 2 && panel.height >= 18 * 30 + 44 + 80);
  assert.deepEqual(previewWindowSize({panel},work.size),panel);
  const current = previewFrame(panel,undefined,work,{width:280,height:200});
  const target = previewFrame(sidebarSize(panel,108,work.size),current,work,{width:280,height:200});
  assert.equal(target.origin.x,current.origin.x - 54);
  assert.equal(target.size.width,panel.width + 108);
  assert.deepEqual(previewWindowSize({panel:{width:9999,height:9999}},work.size),{width:1280,height:800});
  assert.equal(sidebarSize(panel,9999,work.size).width,1600);
});

test("idle handoff never authorizes closing an open, dirty or newly requested document", async () => {
  const app = await source("./App.tsx");
  const guard = app.slice(app.indexOf('if (arg === "--preview-retire-idle")'),app.indexOf('if (arg === "--preview-resident"'));
  assert.match(guard,/resident && !item\(\) && !draft && !reading && !queued && !recycle/);
  assert.match(guard,/standby\.cancel\(\)\.then\([\s\S]*?ticket === serial && !item\(\) && !reading && !queued && !draft\) Application\.quit\(\)/);
  assert.doesNotMatch(guard,/hide\(|releaseContent\(/);
});
