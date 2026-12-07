import assert from "node:assert/strict";
import {test} from "node:test";
import {readFile} from "node:fs/promises";
import {idleVisualPreload} from "./idle-visual-preload.ts";

test("only idle resident work starts, once, without blocking and failures are silent", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let idle = false, calls = 0;
  const prime = idleVisualPreload(() => idle, async () => { calls++; throw Error("optional"); });
  prime.schedule(); t.mock.timers.tick(500); assert.equal(calls,0);
  idle = true; prime.schedule(); idle = false; t.mock.timers.tick(250);
  await Promise.resolve(); assert.equal(calls,0);
  idle = true; prime.schedule(); prime.cancel(); t.mock.timers.tick(250);
  await Promise.resolve(); assert.equal(calls,0);
  prime.schedule(); t.mock.timers.tick(250); prime.cancel();
  await Promise.resolve(); assert.equal(calls,0);
  prime.schedule(); t.mock.timers.tick(250); await Promise.resolve(); await Promise.resolve();
  assert.equal(calls,1);
  prime.schedule(); t.mock.timers.tick(250); await Promise.resolve(); assert.equal(calls,1);
});

test("ordinary prewarm primes the hidden shell and schedules optional work after standby", async () => {
  const app = await readFile(new URL("./App.tsx",import.meta.url),"utf8");
  assert.match(app,/primingShell = signal\(process.env.FLASHPEEK_RESIDENT === "renew" \|\| process.env.FLASHPEEK_RESIDENT === "prewarm"\)/);
  assert.match(app,/idleVisualPreload\(\(\) => resident && !item\(\) && !reading && !queued && !recycle/);
  assert.match(app,/primeVisuals.cancel\(\)/);
  assert.match(app,/standby.enter\([^]*?primeVisuals.schedule\(\)/);
});
