import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {test} from "node:test";
import {deferPreviewReveal} from "./preview-reveal.ts";

const flush = async () => { await Promise.resolve(); await Promise.resolve(); };

test("layout can immediately start and share the same reveal without a frame", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let offers = 0;
  const preview = deferPreviewReveal(async () => { offers++; return true; });
  const receipt = preview.start();
  assert.equal(preview.start(),receipt);
  assert.equal(await receipt,true);
  assert.equal(offers,1);
  t.mock.timers.tick(500); await flush(); assert.equal(offers,1);
});

test("missing layout has a bounded fallback; a rejected handoff cannot certify presentation", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let offers = 0;
  const preview = deferPreviewReveal(async () => { offers++; return false; });
  t.mock.timers.tick(63); await flush(); assert.equal(offers,0);
  t.mock.timers.tick(1); await flush(); assert.equal(offers,1);
  assert.equal(await preview.start(),false);
  assert.equal(offers,1);
});

test("cancel wins over queued handoffs, timers and late notifications", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let offers = 0;
  const preview = deferPreviewReveal(async () => { offers++; return true; });
  const starting = preview.start();
  preview.cancel();
  assert.equal(await starting,false);
  t.mock.timers.tick(500); await flush();
  assert.equal(offers,0);
});

test("preview content readiness and focus protocol stay wired across surfaces", async () => {
  const app = await readFile(new URL("./App.tsx",import.meta.url),"utf8");
  const markdown = await readFile(new URL("./MarkdownPreview.tsx",import.meta.url),"utf8");
  assert.match(app,/if \(bounds.size.width <= 0 \|\| bounds.size.height <= 0\) return;\s*if \(!searchOnly && textMode\(\)\) void painted\(f\)/);
  assert.match(markdown,/reported = plain;[^]*?const presented = props.onReady\(plain\);\s*if \(firstPaint && !targetLine\)/);
  for (const kind of ["f.notice","f.notebookContent","f.sqlite","f.overview","f.media && !f.media.cover","svgMode && !f.svgPreview"]) assert.ok(app.includes(kind),kind);
  assert.match(app,/onCoverReady=\{\(\) => painted\(f\)\}/);
  assert.match(app,/onReady=\{\(\) => painted\(f\)\}/);
  assert.match(app,/await presentation\.reveal\.start\(\)/);
  assert.match(app,/if \(!shown\) return;[^]*?await publishReady\(request/);
  assert.match(app,/const deferShow = !handoff && \(!state\?\.visible \|\| state\.minimized\)/);
  assert.doesNotMatch(app,/requestAnimationFrame\(\(\) => requestAnimationFrame\(ready\)\)/);
});
