import assert from "node:assert/strict";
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
