import assert from "node:assert/strict";
import { test } from "node:test";
import { randomUUID } from "node:crypto";
import { registerHooks } from "node:module";
import { mkdtemp, mkdir, readFile, writeFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { archivePageOffer, archiveScrollNearEnd, parseArchivePage } from "./preview-content.ts";
import { activateSessionParts, cancelSessionPart, requestSessionPart } from "./session-parts.ts";
import { notifyRequestChange } from "./request-files.ts";

const item = {name:"member.txt",directory:false,encrypted:false,size:0,packed:0,modified:0};
const rows = n => Array.from({length:n}, () => ({...item}));
const overview = (total = 1002) => ({kind:"zip",files:total,folders:0,total,bytes:0,packedBytes:0,
  compression:null,truncated:false,timedOut:false,listLimited:total > 500,skipped:0,entries:rows(Math.min(total,500))});

test("archive paging is opt-in, scoped to the request UUID, and not offered to small or nested catalogs", async t => {
  const hook = registerHooks({resolve(id,context,next) {
    return next(id.startsWith("./") && !/\.[a-z]+$/.test(id) ? id + ".ts" : id,context);
  }});
  t.after(() => hook.deregister());
  const {previewPayload} = await import("./preview-payload.ts");
  const id = randomUUID(), request = join(id,"request.previewreq");
  const payload = {name:"sample.zip",size:200,overview:overview()};
  const offer = {version:1,session:id,generation:1,kind:"archive"};
  assert.equal((await previewPayload(payload,request)).sessionParts,undefined);
  assert.deepEqual((await previewPayload({...payload,sessionParts:offer},request)).sessionParts,offer);
  assert.equal((await previewPayload({...payload,sessionParts:offer},request,undefined,true)).sessionParts,undefined);
  for (const sessionParts of [{...offer,session:randomUUID()},{...offer,kind:"folder"},{...offer,generation:0}])
    assert.equal((await previewPayload({...payload,sessionParts},request)).sessionParts,undefined);
  assert.equal(archivePageOffer(overview(500)),false);
  assert.equal(archivePageOffer({...overview(),truncated:true,timedOut:true}),false);
});

test("scroll requests only near the lower edge; page and member limits fail closed", () => {
  for (const [offset, viewport, content, expect] of [[0,320,16000,false],[15_359,320,16000,false],
    [15_360,320,16000,true],[15_680,320,16000,true],[0,500,400,false],[10,0,20,false]])
    assert.equal(archiveScrollNearEnd(offset,viewport,content),expect);
  const view = overview();
  const second = {entries:rows(500),more:true}, last = {entries:rows(2),more:false};
  assert.deepEqual(parseArchivePage(second,view,2,true),second);
  assert.deepEqual(parseArchivePage(last,view,3,true),last);
  assert.deepEqual(parseArchivePage({entries:rows(1),more:false},overview(501),2,true),{entries:rows(1),more:false});
  assert.equal(parseArchivePage(second,view,1,true),null);
  assert.equal(parseArchivePage(last,view,4,true),null);
  assert.equal(parseArchivePage({...second,more:false},view,2,true),null);
  assert.equal(parseArchivePage({...last,more:true},view,3,true),null);
  assert.equal(parseArchivePage({entries:rows(501),more:true},view,2,true),null);
  assert.equal(parseArchivePage(second,overview(50000),100,true),null);
  assert.equal(parseArchivePage(last,overview(50000),101,true),null);
  const partial = {...overview(501),truncated:true};
  assert.deepEqual(parseArchivePage(second,partial,2,false),second);
  assert.deepEqual(parseArchivePage(last,partial,3,false),last);
  for (const bad of [{name:""},{size:Infinity},{directory:true,extractable:true},{link:true,extractable:true},
    {encrypted:true,extractable:true},{size:32*1024*1024+1,extractable:true},{packed:32*1024*1024+1,extractable:true}]) {
    assert.equal(parseArchivePage({entries:[{...item,...bad},item],more:false},
      {...view,bytes:64*1024*1024,packedBytes:64*1024*1024},3,true),null);
  }
  assert.equal(parseArchivePage({entries:[{...item,extractable:true},item],more:false},partial,3,true),null);
});

test("closing and switching retire the in-flight archive revision without accepting its late reply", async t => {
  const root = await mkdtemp(join(tmpdir(),"flashpeek-archive-page-"));
  t.after(async () => { activateSessionParts(); await rm(root,{recursive:true,force:true}); });
  async function slot() {
    const id = randomUUID(), dir = join(root,id);
    await mkdir(dir);
    return {request:join(dir,"request.previewreq"), command:join(dir,"part-archive-page.json"),
      reply:join(dir,"part-archive-page-result.json"), offer:{version:1,session:id,generation:1,kind:"archive"}};
  }
  async function command(file,index) {
    for (let i=0;i<150;i++) {
      const value = JSON.parse(await readFile(file,"utf8").catch(() => "null"));
      if (value?.index === index) return value;
      await delay(10);
    }
    assert.fail("Missing archive mailbox index " + index);
  }
  const first = await slot(), second = await slot();
  activateSessionParts(first.request,first.offer);
  const page = assert.rejects(requestSessionPart(first.request,"archive-page",2),/closed/);
  const old = await command(first.command,2);
  activateSessionParts(second.request,second.offer);
  const cancelled = await command(first.command,-1);
  assert.ok(cancelled.revision > old.revision);
  await writeFile(first.reply,JSON.stringify({...old,status:"ok",value:"stale"}));
  notifyRequestChange();
  await page;
  const next = assert.rejects(requestSessionPart(second.request,"archive-page",2),/closed/);
  const current = await command(second.command,2);
  cancelSessionPart(second.request,"archive-page");
  activateSessionParts();
  assert.ok((await command(second.command,-1)).revision > current.revision);
  await next;
});
