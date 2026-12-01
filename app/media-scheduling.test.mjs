import assert from "node:assert/strict";
import { test } from "node:test";
import { mkdtemp, readFile, rename, rm, writeFile, truncate } from "node:fs/promises";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { PdfThumbnailQueue, foregroundPage, nextThumbnail } from "./ui/pdf-thumbnail-queue.ts";
import { imagePhase, animationAvailable } from "./ui/image-presentation.ts";

test("only the final settled rail viewport can submit; collapse cancels the timer", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let page = 1;
  const seen = [];
  const queue = new PdfThumbnailQueue(() => page, async p => { seen.push(p); page = undefined; });
  queue.settle();
  t.mock.timers.tick(100);
  page = 5; queue.settle();
  t.mock.timers.tick(100);
  assert.deepEqual(seen,[]);
  t.mock.timers.tick(40);
  assert.deepEqual(seen,[5]);
  await Promise.resolve();
  page = 6; queue.settle(); queue.cancel();
  t.mock.timers.tick(1000);
  assert.deepEqual(seen,[5]);
});

test("turn/replace invalidates in-flight pixels; only one broker command runs after settling", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let page = 1, finish;
  const started = [], committed = [];
  const queue = new PdfThumbnailQueue(() => page, async (p,current) => {
    started.push(p);
    await new Promise(resolve => { finish = resolve; });
    if (current()) committed.push(p);
  });
  queue.settle(); t.mock.timers.tick(140);
  queue.cancel(); page = 8;
  queue.settle(); t.mock.timers.tick(140);
  assert.deepEqual(started,[1]);
  finish(); await Promise.resolve(); await Promise.resolve();
  assert.deepEqual(started,[1,8]);
  page = undefined; finish(); await Promise.resolve(); await Promise.resolve();
  assert.deepEqual(committed,[8]);
});

test("a previously rendered visible body wins over a new page render", () => {
  assert.equal(nextThumbnail([2,3,4,5], p => p !== 3, p => p === 3 || p === 5),5);
  assert.equal(nextThumbnail([2,3], () => true, () => false),2);
  assert.equal(nextThumbnail([2,3], () => false, () => true),undefined);
});

test("the first static image has no fade; animation posters still respect reduced motion", async () => {
  const view = await readFile(new URL("./ui/ImagePreview.tsx", import.meta.url), "utf8");
  assert.match(view, /<Image src=\{props\.src\}\s+fadeDuration=\{props\.animated && !reduceMotion\(\) \? motion\.reveal : 0\}/);
  assert.match(view, /<Image src=\{props\.animated!\}\s+fadeDuration=\{0\}/);
});

test("still first, transparent surfaces swap only on animation load, and failures never loop", () => {
  assert.equal(imagePhase("still","enhance",false),"still");
  const warming = imagePhase("still","enhance",true);
  assert.equal(warming,"warming");
  assert.equal(imagePhase(warming,"animationLoad",true),"playing");
  for (const p of [warming,"playing"]) {
    const fallback = imagePhase(p,"animationError",true);
    assert.equal(fallback,"poster");
    assert.equal(imagePhase(fallback,"enhance",true),"poster");
    assert.equal(imagePhase(fallback,"stillError",true),"failed");
  }
  assert.equal(imagePhase("still","stillError",false),"failed");
  assert.equal(imagePhase(imagePhase("still","stillError",true),"animationError",true),"failed");
});

test("deferred animation needs a complete regular bounded asset and a current view", async () => {
  const dir = await mkdtemp(join(tmpdir(),"preview-animation-")), path = join(dir,"visual.webp");
  try {
    assert.equal(await animationAvailable(dir,() => true,false),false);
    assert.equal(await animationAvailable(path,() => true,false),false);
    const staged = animationAvailable(path,() => true,true);
    // Match the broker: the final name is never visible with zero or partial bytes.
    const temporary = join(dir,"visual-copy.tmp");
    await writeFile(temporary,"animation");
    await rename(temporary,path);
    assert.equal(await staged,true);
    assert.equal(await animationAvailable(path,() => false,true),false);
    await truncate(path,32 * 1024 * 1024 + 1);
    assert.equal(await animationAvailable(path,() => true,true),false);
    await truncate(path,0);
    assert.equal(await animationAvailable(path,() => true,true),false);
  } finally { await rm(dir,{force:true,recursive:true}); }
});


test("foreground promotes a matching in-flight render; different pages wait and closed documents never send", async () => {
  const sent = [];
  const fetch = async p => { sent.push(p); return p; };
  const match = {page:3,reply:Promise.resolve(3)};
  assert.equal(await foregroundPage(3,match,() => true,fetch),3);
  assert.deepEqual(sent,[]);
  let resolve;
  const previous = {page:1,reply:new Promise(done => { resolve = done; })};
  const next = foregroundPage(2,previous,() => true,fetch);
  assert.deepEqual(sent,[]);
  resolve(1);
  assert.equal(await next,2);
  assert.equal(await foregroundPage(2,match,() => false,fetch),undefined);
  assert.deepEqual(sent,[2]);
});
