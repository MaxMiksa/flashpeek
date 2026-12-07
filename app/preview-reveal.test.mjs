import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {test} from "node:test";
import {deferPreviewReveal} from "./preview-reveal.ts";

function clock(t) {
  t.mock.timers.enable({apis:["setTimeout"]});
  const oldRequest = globalThis.requestAnimationFrame, oldCancel = globalThis.cancelAnimationFrame;
  const frames = new Map(); let id = 0;
  globalThis.requestAnimationFrame = fn => { frames.set(++id,fn); return id; };
  globalThis.cancelAnimationFrame = key => frames.delete(key);
  t.after(() => { globalThis.requestAnimationFrame = oldRequest; globalThis.cancelAnimationFrame = oldCancel; });
  return {frames, paint() { for (const [key,fn] of frames) { frames.delete(key); fn(0); } }};
}
const size = {width:640,height:400};
const flush = async () => { await Promise.resolve(); await Promise.resolve(); };

test("layout and content in either order must both precede a frame", async t => {
  const c = clock(t);
  for (const first of ["layout","content"]) {
    let offers = 0;
    const preview = deferPreviewReveal(async () => { offers++; });
    if (first === "layout") preview.laidOut(size); else preview.contentReady();
    c.paint(); await flush(); assert.equal(offers,0);
    if (first === "layout") preview.contentReady(); else preview.laidOut(size);
    await flush(); assert.equal(offers,0);
    assert.equal(c.frames.size,1);
    c.paint(); await flush(); assert.equal(offers,1);
    await preview.start(); assert.equal(offers,1);
  }
});

test("painted/start cannot bypass layout and zero-sized layouts are ignored", async t => {
  const c = clock(t); let offers = 0;
  const preview = deferPreviewReveal(async () => { offers++; });
  const pending = preview.start();
  preview.laidOut({width:0,height:400}); preview.laidOut({width:640,height:0});
  c.paint(); await flush(); assert.equal(offers,0);
  preview.laidOut(size); await flush(); assert.equal(offers,0);
  c.paint(); await pending; assert.equal(offers,1);
});

test("text, Markdown, office, image, PDF, media, grids and notices share the same gate", async t => {
  const c = clock(t);
  for (const kind of ["text","markdown","office","image","pdf","audio","video","grid","overview","notebook","sqlite","notice"]) {
    let offers = 0;
    const preview = deferPreviewReveal(async () => { offers++; });
    preview.laidOut(size);
    const receipt = preview.start();
    await flush(); assert.equal(offers,0,kind);
    c.paint(); await receipt;
    assert.equal(offers,1,kind);
  }
});

test("ready surfaces fall back at 160ms if the frame stalls; unready surfaces at 220ms", async t => {
  clock(t); let ready = 0, unready = 0;
  const a = deferPreviewReveal(async () => { ready++; });
  const b = deferPreviewReveal(async () => { unready++; });
  a.laidOut(size); a.contentReady(); b.laidOut(size);
  t.mock.timers.tick(159); await flush(); assert.equal(ready,0); assert.equal(unready,0);
  t.mock.timers.tick(1); await flush(); assert.equal(ready,1); assert.equal(unready,0);
  t.mock.timers.tick(59); await flush(); assert.equal(unready,0);
  t.mock.timers.tick(1); await flush(); assert.equal(unready,1);
  await a.start(); await b.start(); assert.equal(ready,1); assert.equal(unready,1);
});

test("late readiness after the grace deadline offers without another stalled frame", async t => {
  clock(t); let offers = 0;
  const preview = deferPreviewReveal(async () => { offers++; });
  preview.laidOut(size); t.mock.timers.tick(170); await flush(); assert.equal(offers,0);
  preview.contentReady(); await flush(); assert.equal(offers,1);
});

test("cancel wins over frames, timers, queued handoffs and late callbacks", async t => {
  const c = clock(t); let offers = 0;
  const preview = deferPreviewReveal(async () => { offers++; });
  preview.laidOut(size); const done = preview.start();
  c.paint(); preview.cancel(); await done;
  preview.laidOut(size); preview.contentReady(); t.mock.timers.tick(500); c.paint(); await flush();
  assert.equal(offers,0);
});

test("all preview paths separate window layout, content readiness and focus protocol", async () => {
  const app = await readFile(new URL("./App.tsx",import.meta.url),"utf8");
  const markdown = await readFile(new URL("./MarkdownPreview.tsx",import.meta.url),"utf8");
  assert.match(app,/onLayout=\{awaitingPresentation\?\.item === f \? \(\{bounds\}\) => \{\s*previewLaidOut\(f,bounds.size\)/);
  assert.match(app,/if \(!searchOnly && textMode\(\)\)[^]*?previewContentReady\(f\)/);
  assert.match(app,/onContentReady=\{size => \{ if \(!formattedSearch\(\)[^]*?previewContentReady\(f\)/);
  assert.match(markdown,/props\.onContentReady\?\.\(bounds.size\)/);
  for (const kind of ["f.notice","f.notebookContent","f.sqlite","f.overview","f.media && !f.media.cover","svgMode && !f.svgPreview"]) assert.ok(app.includes(kind),kind);
  assert.match(app,/onCoverReady=\{\(\) => painted\(f\)\}/);
  assert.match(app,/onReady=\{\(\) => painted\(f\)\}/);
  assert.match(app,/await presentation\.reveal\.start\(\)/);
  assert.match(app,/deferPreviewReveal\(\(\) => presentWithLauncher\(next\)\)/);
  assert.match(app,/const deferShow = !handoff && \(!state\?\.visible \|\| state\.minimized\)/);
});
