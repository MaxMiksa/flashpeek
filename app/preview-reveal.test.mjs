import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {test} from "node:test";
import {deferPreviewReveal} from "./preview-reveal.ts";

const size = {width:640,height:400};
const flush = async () => { await Promise.resolve(); await Promise.resolve(); };

test("layout and content in either order reveal immediately without animation frames", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  for (const first of ["layout","content"]) {
    let offers = 0;
    const preview = deferPreviewReveal(async () => { offers++; });
    if (first === "layout") preview.laidOut(size); else preview.contentReady();
    await flush(); assert.equal(offers,0);
    if (first === "layout") preview.contentReady(); else preview.laidOut(size);
    await flush(); assert.equal(offers,1);
    await preview.start(); assert.equal(offers,1);
  }
});

test("content receipt via start immediately reveals even without a repeated layout", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let offers = 0;
  const preview = deferPreviewReveal(async () => { offers++; });
  preview.laidOut({width:0,height:400});
  await preview.start(); assert.equal(offers,1);
  t.mock.timers.tick(500); await flush(); assert.equal(offers,1);
});

test("missing layout or content has a bounded 120ms fallback", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let offers = 0;
  const preview = deferPreviewReveal(async () => { offers++; });
  preview.laidOut(size);
  t.mock.timers.tick(119); await flush(); assert.equal(offers,0);
  t.mock.timers.tick(1); await flush(); assert.equal(offers,1);
  await preview.start(); assert.equal(offers,1);
});

test("cancel wins over queued handoffs, timers and late notifications", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let offers = 0;
  const preview = deferPreviewReveal(async () => { offers++; });
  preview.laidOut(size); preview.contentReady(); preview.cancel();
  await preview.start(); t.mock.timers.tick(500); await flush();
  assert.equal(offers,0);
});

test("preview content readiness and focus protocol stay wired across surfaces", async () => {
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
  assert.match(app,/const deferShow = !handoff && \(!state\?\.visible \|\| state\.minimized\)/);
  assert.doesNotMatch(app,/requestAnimationFrame\(\(\) => requestAnimationFrame\(ready\)\)/);
});
