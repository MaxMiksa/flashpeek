import assert from "node:assert/strict";
import { test } from "node:test";
import { registerHooks } from "node:module";
import { randomUUID } from "node:crypto";
import { mkdtemp, mkdir, readFile, rename, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";
import { playbackPartUrl, requestPlaybackSource } from "./ui/media-playback-part.ts";
import { activateSessionParts, cancelSessionPart, mediaPlaybackCurrent } from "./session-parts.ts";
import { notifyRequestChange } from "./request-files.ts";
import { setTimeout as delay } from "node:timers/promises";

const token = "ab".repeat(32);
const stream = `http://127.0.0.1:49152/flashpeek-media/${token}/media.mp4`;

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
  const withoutCover = await previewPayload({...data,name:"test.MP4",media:{...firstMedia,cover:undefined}},request);
  assert.equal(withoutCover.playbackPending,true);
  assert.equal(withoutCover.media.cover,undefined);
  assert.equal(withoutCover.media.asset,"media.mp4");
  const audio = await previewPayload({...data,name:"test.flac",media:{kind:"audio",width:0,height:0,durationMs:1000}},request);
  assert.equal(audio.playbackPending,true);
  assert.equal(audio.media.asset,"media.flac");
  await writeFile(join(dir,"media-cover.jpg"),"bounded staged poster");
  const first = await previewPayload(data,request);
  assert.equal(first.playbackPending,true);
  assert.deepEqual(first.sessionParts,sessionParts);
  assert.equal(first.editable,false);
  for (const offer of [undefined,{...sessionParts,kind:"office"},{...sessionParts,session:randomUUID()}])
    await assert.rejects(previewPayload({...data,sessionParts:offer},request));
  await assert.rejects(previewPayload({...data,media:{...media,asset:"../media.mp4"}},request));
  await assert.rejects(previewPayload({...data,name:"test.exe"},request));
  await assert.rejects(previewPayload({...data,media:{...firstMedia,cover:false}},request));
  await assert.rejects(previewPayload(data,request,undefined,true),"nested entries never negotiate");
  await assert.rejects(previewPayload({...data,playbackPending:undefined},request),"legacy requires a full copy");
  const text = await previewPayload({name:"a.txt",size:2,body:"ok",sessionParts},request);
  assert.equal(text.sessionParts,undefined);
  await writeFile(join(dir,"media.mp4"),Buffer.alloc(64));
  assert.equal((await previewPayload({...data,media,playbackPending:undefined},request)).sessionParts,undefined);
});

test("a stream receipt must be a canonical IPv4 loopback URL for the exact offered media format",async t => {
  const {request,media} = await fixture(t);
  const part = (reply,current = () => true) => playbackPartUrl(request,media,64,reply,current);
  assert.equal(await part({url:stream}),stream); // No staged playback file.
  assert.equal(await part({url:stream.replace(":49152",":65535")}),stream.replace(":49152",":65535"));
  const audio = {...media,kind:"audio",asset:"media.flac",width:0,height:0,cover:undefined};
  const flac = stream.replace(".mp4",".flac");
  assert.equal(await playbackPartUrl(request,audio,64,{url:flac},() => true),flac);
  for (const url of [
    stream.replace("http:","https:"), stream.replace("http:","HTTP:"),
    stream.replace("127.0.0.1","localhost"), stream.replace("127.0.0.1","[::1]"),
    stream.replace("127.0.0.1","127.1"), stream.replace("127.0.0.1","2130706433"),
    stream.replace("127.0.0.1","127.0.0.1.example.test"), stream.replace("127.0.0.1","user@127.0.0.1"),
    stream.replace(":49152",""), stream.replace(":49152",":0"), stream.replace(":49152",":01"),
    stream.replace(":49152",":65536"), stream.replace("/flashpeek-media/","/flashpeek-media/../flashpeek-media/"),
    stream.replace("/flashpeek-media/","\\flashpeek-media/"), stream.replace(token,token.toUpperCase()),
    stream.replace(token,token.slice(1)), stream.replace(token,token + "f"), stream.replace(token,"%61" + token.slice(1)),
    stream.replace("media.","%6dedia."), stream.replace(".mp4",".mov"), stream.replace(".mp4",".MP4"),
    stream + "?x=1", stream + "#hash", stream + "/", stream + "\n", " " + stream, flac, 42
  ]) await assert.rejects(part({url}), /Invalid playback part/);
  for (const reply of [{url:stream,asset:media.asset},{url:stream,other:true},{},[stream]])
    await assert.rejects(part(reply), /Invalid playback part/);
  await assert.rejects(part({url:stream},() => false), /Invalid playback part/);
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

async function readCommand(dir, index) {
  for (let i = 0; i < 100; ++i) {
    const command = JSON.parse(await readFile(join(dir,"part-media-playback.json"),"utf8").catch(() => "null"));
    if (command?.index === index) return command;
    await delay(10);
  }
  assert.fail(`No playback command with index ${index}`);
}

async function publish(dir, command, value) {
  const tmp = join(dir,"reply.tmp");
  await writeFile(tmp,JSON.stringify({...command,status:"ok",value}));
  await rename(tmp,join(dir,"part-media-playback-result.json"));
  notifyRequestChange();
}

test("the player waits for the matching stream receipt even when a full-sized file is already present",async t => {
  const {dir,request,media,sessionParts} = await fixture(t);
  activateSessionParts(request,sessionParts);
  t.after(() => activateSessionParts());
  const target = join(dir,media.asset);
  await writeFile(target,Buffer.alloc(64));
  let unlocked = false;
  const loading = requestPlaybackSource(request,media,64,() => true).then(url => { unlocked = true; return url; });
  const command = await readCommand(dir,0);
  await publish(dir,{...command,generation:2},{url:stream});
  await delay(20);
  assert.equal(unlocked,false);
  await publish(dir,command,{url:stream});
  assert.equal(await loading,stream);
});

test("closing while the stream receipt is pending cancels the mailbox lane and ignores the late URL",async t => {
  const {dir,request,media,sessionParts} = await fixture(t);
  activateSessionParts(request,sessionParts);
  t.after(() => activateSessionParts());
  const closed = assert.rejects(requestPlaybackSource(request,media,64,() => true), /Session closed/);
  const command = await readCommand(dir,0);
  cancelSessionPart(request,"media-playback");
  const cancel = await readCommand(dir,-1);
  assert.equal(cancel.revision,command.revision + 1);
  await publish(dir,command,{url:stream});
  await closed;
});

test("media player failure releases a delivered stream once and prevents re-requesting it",async t => {
  const {dir,request,media,sessionParts} = await fixture(t);
  activateSessionParts(request,sessionParts);
  t.after(() => activateSessionParts());
  const live = mediaPlaybackCurrent(request);
  const loading = requestPlaybackSource(request,media,64,() => true);
  const command = await readCommand(dir,0);
  await publish(dir,command,{url:stream});
  assert.equal(await loading,stream);
  assert.equal(live(),true);
  cancelSessionPart(request,"media-playback");
  assert.equal(live(),false);
  cancelSessionPart(request,"media-playback");
  activateSessionParts(request,{...sessionParts}); // Same generation stays terminal.
  await assert.rejects(requestPlaybackSource(request,media,64,() => true), /Unavailable/);
  activateSessionParts();
  const cancel = await readCommand(dir,-1);
  assert.deepEqual(cancel,{...command,index:-1,revision:command.revision + 1});
});

test("retiring a generation releases its stream after delivery, without blocking the next preview",async t => {
  const first = await fixture(t), next = await fixture(t);
  activateSessionParts(first.request,first.sessionParts);
  t.after(() => activateSessionParts());
  const firstLoading = requestPlaybackSource(first.request,first.media,64,() => true);
  const old = await readCommand(first.dir,0);
  await publish(first.dir,old,{url:stream});
  assert.equal(await firstLoading,stream);
  activateSessionParts(next.request,next.sessionParts);
  const nextLoading = requestPlaybackSource(next.request,next.media,64,() => true);
  const [cancel,newCommand] = await Promise.all([readCommand(first.dir,-1),readCommand(next.dir,0)]);
  assert.deepEqual(cancel,{...old,index:-1,revision:old.revision + 1});
  const newer = stream.replace(":49152",":49153");
  await publish(next.dir,newCommand,{url:newer});
  assert.equal(await nextLoading,newer);
  activateSessionParts();
  assert.deepEqual(await readCommand(next.dir,-1),{...newCommand,index:-1,revision:newCommand.revision + 1});
});

test("a new generation on the same mailbox invalidates the old media lease and can request its own stream",async t => {
  const {dir,request,media,sessionParts} = await fixture(t);
  activateSessionParts(request,sessionParts);
  t.after(() => activateSessionParts());
  const live = mediaPlaybackCurrent(request);
  const firstLoading = requestPlaybackSource(request,media,64,() => true);
  const old = await readCommand(dir,0);
  await publish(dir,old,{url:stream});
  assert.equal(await firstLoading,stream);
  activateSessionParts(request,{...sessionParts,generation:2});
  assert.equal(live(),false);
  assert.deepEqual(await readCommand(dir,-1),{...old,index:-1,revision:old.revision + 1});
  const nextLoading = requestPlaybackSource(request,media,64,() => true);
  const current = await readCommand(dir,0);
  assert.equal(current.generation,2);
  await publish(dir,current,{url:stream});
  assert.equal(await nextLoading,stream);
  activateSessionParts();
  assert.deepEqual(await readCommand(dir,-1),{...current,index:-1,revision:current.revision + 1});
});

test("the app grants only GET over HTTP under the loopback media path",async () => {
  const manifest = JSON.parse(await readFile(new URL("./nsh.json",import.meta.url),"utf8"));
  assert.deepEqual(manifest.capabilities.network,{http:[
    {scheme:"http",host:"127.0.0.1",methods:["GET"],pathPrefix:"/flashpeek-media/"}
  ]});
});
