import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {test} from "node:test";
import {deferPreviewReveal} from "./preview-reveal.ts";

test("a hidden preview reveals without a frame; its later frame reuses the handoff", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let offers = 0;
  const preview = deferPreviewReveal(async () => { ++offers; });
  t.mock.timers.tick(119);
  await Promise.resolve();
  assert.equal(offers, 0);
  t.mock.timers.tick(1);
  await Promise.resolve(); // No paint notification has run.
  assert.equal(offers, 1);
  await preview.start();
  assert.equal(offers, 1);
});

test("a frame can reveal immediately; replacing or closing a pending preview cancels its reveal", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  const offered = [];
  const first = deferPreviewReveal(async () => { offered.push("first"); });
  const dropped = deferPreviewReveal(async () => { offered.push("dropped"); });
  dropped.cancel();
  await first.start();
  assert.deepEqual(offered, ["first"]);
  t.mock.timers.tick(500);
  await dropped.start();
  assert.deepEqual(offered, ["first"]);
});

test("the first text, code and Markdown layouts release a hidden launcher without a frame", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  for (const name of ["small.txt", "code.ts", "reading.md"]) {
    let offers = 0;
    const preview = deferPreviewReveal(async () => { ++offers; });
    preview.laidOut({width:640,height:0});
    t.mock.timers.tick(12);
    await Promise.resolve();
    assert.equal(offers, 0, name);
    preview.laidOut({width:640,height:400});
    await Promise.resolve();
    assert.equal(offers, 1, name);
    t.mock.timers.tick(120);
    await preview.start(); // The real frame later joins the same handoff.
    assert.equal(offers, 1, name);
  }
});

test("discarding a generation wins over queued and late layout notifications", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  const preview = deferPreviewReveal(async () => assert.fail("stale layout revealed a window"));
  preview.laidOut({width:640,height:400});
  preview.cancel();
  preview.laidOut({width:650,height:400});
  t.mock.timers.tick(120);
  await preview.start();
});

test("App wires Editor and the Markdown opening viewport to the layout-only handshake", async () => {
  const app = await readFile(new URL("./App.tsx",import.meta.url), "utf8");
  assert.match(app, /if \(!searchOnly && textMode\(\)\) previewLaidOut\(f,bounds.size\)/);
  assert.match(app, /awaitingPresentation\?\.item === f && !isOfficeMarkdown\(f\)[^]*?if \(!formattedSearch\(\)\) previewLaidOut\(f,bounds.size\)/);
  const layout = app.slice(app.indexOf("function previewLaidOut"), app.indexOf("function painted"));
  assert.match(layout, /presentation\?\.item === f && item\(\) === f && !dismissing\(\)/);
  assert.doesNotMatch(layout, /paintedRequest|mark\(|confirmKeyTarget/);
});
