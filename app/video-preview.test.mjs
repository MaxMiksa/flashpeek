import assert from "node:assert/strict";
import { mkdtemp, readFile, rename, rm, unlink, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { test } from "node:test";
import { notifyRequestChange } from "./request-files.ts";
import { pausedVideoFrames, videoFrameLane } from "./ui/video-frame-preview.ts";
import { videoHandoffTimeoutMs, videoPlaybackHandoff } from "./ui/video-playback-handoff.ts";

function playback() {
  let now = 0, id = 0;
  const timers = new Map(), paints = new Map(), visible = [];
  const handoff = videoPlaybackHandoff({now:() => now,
    after:(run, ms) => (timers.set(++id,{run,at:now + ms}),id), clear:key => timers.delete(key),
    paint:run => (paints.set(++id,run),id), cancelPaint:key => paints.delete(key),
  }, result => visible.push(result));
  return {handoff, visible,
    advance(ms) {
      now += ms;
      for (const [key,{run,at}] of timers) if (at <= now) { timers.delete(key); run(); }
    },
    paint() { for (const [key,run] of [...paints]) if (paints.delete(key)) run(); },
  };
}

test("resume rejects old clocks, requires motion near the new target and holds the still for two paints", () => {
  const {handoff,visible,paint,advance} = playback();
  handoff.start(12);
  handoff.progress(39); // A late event from before a backward seek.
  handoff.progress(11.99);
  handoff.progress(12);
  handoff.progress(12);
  paint(); paint();
  assert.deepEqual(visible,[]);
  advance(40);
  handoff.progress(12.04);
  handoff.progress(11.99);
  paint();
  assert.deepEqual(visible,[]);
  handoff.progress(12.05);
  paint();
  assert.deepEqual(visible,[{time:12.05}]);
  advance(videoHandoffTimeoutMs);
  assert.equal(visible.length,1);
});

test("pause, scrub/restart, replacement and buffering interrupt the handoff; a stall never reveals the video", () => {
  const {handoff,visible,paint,advance} = playback();
  handoff.start(5);
  handoff.progress(5.01); handoff.progress(5.05);
  paint();
  handoff.cancel(); // Pause/unmount both use this path.
  paint(); advance(videoHandoffTimeoutMs);
  assert.deepEqual(visible,[]);

  handoff.start(5);
  handoff.progress(5.01); handoff.progress(5.05);
  paint();
  handoff.start(20); // A seek replaces a running attempt.
  paint();
  assert.equal(handoff.acceptsEnd(60),false);
  handoff.progress(20.01); handoff.progress(20.05);
  paint();
  handoff.buffering(true);
  paint();
  handoff.progress(20.09);
  handoff.buffering(false);
  handoff.progress(20.10); // One report after buffering is not proof.
  paint(); paint();
  assert.deepEqual(visible,[]);
  advance(videoHandoffTimeoutMs);
  assert.deepEqual(visible,[{stalled:true}]);
});

function frames() {
  const seen = [], pending = [], shown = [], boundary = [], errors = [], busy = [];
  const nav = pausedVideoFrames(2000,{
    read(positionMs,copy = false) {
      seen.push([positionMs,copy]);
      return new Promise(resolve => pending.push(resolve));
    }, cancel() {},
  },{show:(frame,kind) => shown.push([frame.frameTime100ns,kind]), busy:value => busy.push(value),
    boundary:direction => boundary.push(direction),error:kind => errors.push(kind)});
  async function reply(positionMs,frameTime100ns,nextPositionMs) {
    assert.ok(pending.length,"a frame request is outstanding");
    pending.shift()({positionMs,frameTime100ns,nextPositionMs});
    await Promise.resolve();
  }
  return {nav,seen,pending,shown,boundary,errors,busy,reply};
}

test("key repeats accumulate while a decode runs and use real variable-rate timing in both directions", async () => {
  const {nav,seen,pending,shown,reply,busy} = frames();
  for (let i = 0; i < 3; i++) nav.step(100,1);
  assert.deepEqual(seen,[[100,false]]);
  await reply(100,1000000,133);
  await reply(133,1322500,168);
  await reply(168,1672000,205);
  await reply(205,2042500);
  for (let i = 0; i < 4; i++) nav.step(204,-1);
  assert.equal(pending.length,1);
  await reply(204,1672000,205);
  await reply(167,1322500,168);
  await reply(132,1000000,133);
  await reply(99,660000,100);
  assert.deepEqual(seen.map(([position]) => position),[100,133,168,205,204,167,132,99]);
  assert.deepEqual(shown.map(([pts]) => pts),[1322500,1672000,2042500,1672000,1322500,1000000,660000]);
  assert.equal(busy.at(-1),false);
});

test("a new scrub replaces the step cursor and copy uses the rounded command position of the exact frame", async () => {
  const {nav,seen,shown,boundary,reply} = frames();
  nav.step(100,1);
  nav.step(100,1);
  nav.seek(503);
  await reply(100,1000000,133); // A superseded step reference can't start more work.
  await reply(503,5025000,540);
  nav.copy(502);
  assert.deepEqual(seen,[[100,false],[503,false],[503,true]]);
  await reply(503,5025000,540);
  nav.step(502,-1);
  assert.deepEqual(seen.at(-1),[502,false]);
  await reply(502,5025000,540); // In an edit gap the worker may return the same (first) sample.
  assert.deepEqual(boundary,[-1]);
  assert.deepEqual(shown,[[5025000,"seek"],[5025000,"copy"]]);
});

test("a held frame key leaves at most four pending steps, with opposing repeats reducing the backlog", async () => {
  const {nav,seen,pending,reply} = frames();
  nav.seek(100);
  await reply(100,1000000,140);
  nav.step(100,1); // Already in flight and not part of the pending debt.
  for (let i = 0; i < 50; i++) nav.step(100,1);
  for (let i = 0; i < 2; i++) nav.step(100,-1);
  for (const position of [140,180,220]) await reply(position,position * 10000,position + 40);
  assert.equal(pending.length,0);
  assert.deepEqual(seen.map(([position]) => position),[100,140,180,220]);

  nav.step(220,-1);
  for (let i = 0; i < 50; i++) nav.step(220,-1);
  for (const position of [219,179,139,99,59]) await reply(position,(position - 39) * 10000,position + 1);
  assert.equal(pending.length,0);
  assert.deepEqual(seen.slice(4).map(([position]) => position),[219,179,139,99,59]);
});

test("frame commands are latest-wins before the old decode replies; resume sends a newer cancellation", {timeout:4000}, async t => {
  const dir = await mkdtemp(join(tmpdir(),"flashpeek-video-"));
  const lane = videoFrameLane(join(dir,"request.previewreq"),2000);
  t.after(async () => { lane.cancel(); await rm(dir,{force:true,recursive:true}); });
  const file = join(dir,"video-frame.json"), work = join(dir,"video-frame.work");
  async function command(consume = true) {
    for (let tries = 0; tries < 100; tries++) {
      try {
        if (consume) await rename(file,work);
        const data = JSON.parse(await readFile(consume ? work : file,"utf8"));
        if (consume) { await unlink(work); notifyRequestChange(); }
        return data;
      } catch (error) { if (error.code !== "ENOENT") throw error; }
      await delay(5);
    }
    assert.fail("No frame command published");
  }
  async function reply({revision,positionMs}) {
    const asset = "video-frame-" + revision.toString(16).padStart(32,"0") + ".jpg";
    await writeFile(join(dir,asset),"jpeg");
    const tmp = join(dir,"result.tmp");
    await writeFile(tmp,JSON.stringify({revision,positionMs,status:"ok",asset,frameTime100ns:positionMs * 10000,
      width:640,height:360,imageWidth:640,imageHeight:360}));
    for (let retry = 0; ; retry++) {
      try { await rename(tmp,join(dir,"video-frame-result.json")); break; }
      catch (error) {
        // Windows can briefly hold the old result open while the lane reads it.
        if (retry >= 20 || !["EPERM","EACCES","EBUSY"].includes(error.code)) throw error;
        await delay(5);
      }
    }
    notifyRequestChange();
  }

  const initial = assert.rejects(lane.read(100),/unavailable/);
  const first = await command(false);
  assert.deepEqual(first,{revision:1,positionMs:100});
  const intermediate = assert.rejects(lane.read(200),/unavailable/);
  const latest = lane.read(300);
  await Promise.all([initial,intermediate]);
  assert.deepEqual(await command(),first); // Don't overwrite an unread command.
  const newest = await command(); // Crucially, no result for the first decode yet.
  assert.deepEqual(newest,{revision:3,positionMs:300});
  await reply(first);
  await reply(newest);
  assert.equal((await latest).positionMs,300);

  const copy = assert.rejects(lane.read(400,true),/unavailable/);
  assert.deepEqual(await command(),{revision:4,positionMs:400,copyToClipboard:true});
  lane.cancel(true);
  await copy;
  assert.deepEqual(await command(),{revision:5,cancel:true});
});
