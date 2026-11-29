import assert from "node:assert/strict";
import { test } from "node:test";
import { registerHooks } from "node:module";
import { randomUUID } from "node:crypto";
import { mkdtemp, mkdir, readFile, rename, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";
import { playbackPartUrl, requestPlaybackSource } from "./ui/media-playback-part.ts";
import { activateSessionParts } from "./session-parts.ts";
import { notifyRequestChange } from "./request-files.ts";
import { setTimeout as delay } from "node:timers/promises";

async function fixture(t) {
  const base = await mkdtemp(join(tmpdir(),"preview-cross-media-"));
  t.after(() => rm(base,{recursive:true,force:true}));
  const session = randomUUID(), dir = join(base,session), request = join(dir,"request.previewreq");
  await mkdir(dir);
  const media = {kind:"video",asset:"media.mp4",width:640,height:360,durationMs:1000,cover:true};
  const sessionParts = {kind:"media",session,version:1,generation:1};
  return {dir,request,media,sessionParts};
}

test("only validated read-only media with a matching offer can omit the playback file",async t => {
  const hook = registerHooks({resolve(id,context,next) {
    return next(id.startsWith("./") && !/\.[a-z]+$/.test(id) ? id + ".ts" : id,context);
  }});
  t.after(() => hook.deregister());
  const {previewPayload} = await import("./preview-payload.ts");
  const {dir,request,media,sessionParts} = await fixture(t);
  const {asset,...firstMedia} = media;
  const data = {name:"test.mp4",size:64,media:firstMedia,playbackPending:true,sessionParts};
  await assert.rejects(previewPayload(data,request), "missing cover");
  await writeFile(join(dir,"media-cover.jpg"),"bounded staged poster");
  const first = await previewPayload(data,request);
  assert.equal(first.playbackPending,true);
  assert.deepEqual(first.sessionParts,sessionParts);
  assert.equal(first.editable,false);
  for (const offer of [undefined,{...sessionParts,kind:"office"},{...sessionParts,session:randomUUID()}])
    await assert.rejects(previewPayload({...data,sessionParts:offer},request));
  await assert.rejects(previewPayload({...data,media:{...media,asset:"../media.mp4"}},request));
  await assert.rejects(previewPayload({...data,name:"test.exe"},request));
  await assert.rejects(previewPayload({...data,media:{...firstMedia,cover:undefined}},request));
  await assert.rejects(previewPayload(data,request,undefined,true),"nested entries never negotiate");
  await assert.rejects(previewPayload({...data,playbackPending:undefined},request),"legacy requires a full copy");
  const text = await previewPayload({name:"a.txt",size:2,body:"ok",sessionParts},request);
  assert.equal(text.sessionParts,undefined);
  await writeFile(join(dir,"media.mp4"),Buffer.alloc(64));
  assert.equal((await previewPayload({...data,media,playbackPending:undefined},request)).sessionParts,undefined);
});

test("only an exact, complete staged media file acknowledged by the active generation yields a player URL",async t => {
  const {dir,request,media} = await fixture(t);
  const part = (reply,current = () => true) => playbackPartUrl(request,media,64,reply,current);
  const reply = {asset:"media.mp4"}, path = join(dir,reply.asset);
  await assert.rejects(part(reply));
  await writeFile(path,Buffer.alloc(32));
  await assert.rejects(part(reply));
  await writeFile(path,Buffer.alloc(64));
  for (const wrong of [{asset:"../media.mp4"},{asset:path},{asset:"media-playback.copy"},{asset:"media.mov"},
      {...reply,url:"file:///raw.mp4"},null]) await assert.rejects(part(wrong));
  let live = true;
  const superseded = part(reply,() => live);
  live = false;
  await assert.rejects(superseded);
  assert.equal(await part(reply),pathToFileURL(path).href);
});

test("the player waits for the matching mailbox receipt even when a full-sized file is already present",async t => {
  const {dir,request,media,sessionParts} = await fixture(t);
  activateSessionParts(request,sessionParts);
  t.after(() => activateSessionParts());
  const target = join(dir,media.asset);
  await writeFile(target,Buffer.alloc(64));
  let unlocked = false;
  const loading = requestPlaybackSource(request,media,64,() => true).then(url => { unlocked = true; return url; });
  const cmd = join(dir,"part-media-playback.json");
  let requestPart;
  for (let i = 0; i < 100 && !requestPart; ++i) {
    requestPart = JSON.parse(await readFile(cmd,"utf8").catch(() => "null"));
    if (!requestPart) await delay(10);
  }
  assert.equal(requestPart?.index,0);
  async function publish(generation) {
    const tmp = join(dir,"reply.tmp");
    await writeFile(tmp,JSON.stringify({...requestPart,generation,status:"ok",value:{asset:media.asset}}));
    await rename(tmp,join(dir,"part-media-playback-result.json"));
    notifyRequestChange();
  }
  await publish(2);
  await delay(20);
  assert.equal(unlocked,false);
  await publish(1);
  assert.equal(await loading,pathToFileURL(target).href);
  const superseded = assert.rejects(requestPlaybackSource(request,media,64,() => true));
  activateSessionParts();
  await superseded;
});
