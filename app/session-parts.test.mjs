import { test } from "node:test";
import assert from "node:assert/strict";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { mkdtemp, mkdir, writeFile, readFile, rm } from "node:fs/promises";
import { setTimeout as delay } from "node:timers/promises";
import { activateSessionParts, cancelSessionPart, hasSessionParts, partOffer, releaseSessionPart, requestSessionPart } from "./session-parts.ts";
import { notifyRequestChange } from "./request-files.ts";

const id = "2307aeb1-c53b-4403-9f06-1b6ee630a7d9";
const offer = {version:1, session:id, generation:1, kind:"pdf"};
test("undeclared v1 snapshots and foreign/unknown offers cannot activate part mailboxes", () => {
  const request = join(id,"request.previewreq");
  for (const v of [null,undefined,{}, {...offer,session:"../file"}, {...offer,generation:0}, {...offer,version:2}])
    assert.equal(partOffer(v,request,"pdf"),undefined);
  assert.equal(partOffer(offer,request,"folder"),undefined);
  assert.deepEqual(partOffer(offer,request,"pdf"),offer);
  activateSessionParts(request,undefined);
  assert.equal(hasSessionParts(request),false);
});

test("Office leases retire after delivery and newer revisions never consume a retired reply", async t => {
  const root = await mkdtemp(join(tmpdir(),"preview-office-lane-"));
  t.after(async () => { activateSessionParts(); await rm(root,{recursive:true,force:true}); });
  const dir = join(root,id), request = join(dir,"request.previewreq");
  await mkdir(dir);
  const cap = {...offer,kind:"office"};
  assert.equal(partOffer(cap,request,"media"),undefined);
  activateSessionParts(request,partOffer(cap,request,"office"));
  await assert.rejects(requestSessionPart(request,"media-playback",1),/Unavailable/);
  const op = "office-slide", file = join(dir,"part-office-slide.json");
  async function awaitIndex(index) {
    for (let n=0; n<150; ++n) {
      const c = JSON.parse(await readFile(file,"utf8").catch(()=>"null"));
      if (c?.index === index) return c;
      await delay(10);
    }
    assert.fail("Missing operation: " + index);
  }
  const next = requestSessionPart(request,op,3), c = await awaitIndex(3);
  const reply = join(dir,"part-office-slide-result.json");
  await writeFile(reply,JSON.stringify({...c,status:"ok",value:3}));
  notifyRequestChange();
  assert.equal(await next,3);
  releaseSessionPart(request,op);
  const retired = await awaitIndex(-2);
  assert.ok(retired.revision > c.revision);
  const later = requestSessionPart(request,op,3);
  const current = await awaitIndex(3);
  assert.ok(current.revision > retired.revision);
  await writeFile(reply,JSON.stringify({...current,status:"ok",value:"fresh"}));
  notifyRequestChange();
  assert.equal(await later,"fresh");
});

test("body request overtakes a live thumbnail; stale session, operation and generation cannot satisfy the reply", async t => {
  const root = await mkdtemp(join(tmpdir(),"preview-parts-"));
  t.after(async () => { activateSessionParts(); await rm(root,{recursive:true,force:true}); });
  const dir = join(root,id), request = join(dir,"request.previewreq");
  await mkdir(dir);
  activateSessionParts(request,offer);
  const command = async (op, predicate = () => true) => {
    for (let i=0;i<100;i++) {
      const raw = await readFile(join(dir,"part-" + op + ".json"),"utf8").catch(()=>"");
      if (raw && predicate(JSON.parse(raw))) return JSON.parse(raw);
      await delay(10);
    }
    assert.fail("no command for " + op);
  };
  const thumb = assert.rejects(requestSessionPart(request,"pdf-thumbnail",1),/closed/);
  await command("pdf-thumbnail");
  let done = false;
  const page = requestSessionPart(request,"pdf-page",2).then(v=>{ done = true; return v; });
  const cmd = await command("pdf-page");
  await thumb;
  await command("pdf-thumbnail",c=>c.index === -1 && c.revision === 2);
  const reply = join(dir,"part-pdf-page-result.json");
  for (const change of [{generation:2},{operation:"folder-page"},{session:"other"},{revision:8},{index:3}]) {
    await writeFile(reply,JSON.stringify({...cmd,...change,status:"ok",value:"wrong"}));
    notifyRequestChange(); await delay(20); assert.equal(done,false);
  }
  await writeFile(reply,JSON.stringify({...cmd,status:"ok",value:"right"}));
  notifyRequestChange(); assert.equal(await page,"right");
  cancelSessionPart(request,"../../bad");
  await assert.rejects(requestSessionPart(request,"folder-page",1),/Unavailable/);
  const stale = assert.rejects(requestSessionPart(request,"pdf-text",2),/closed/);
  activateSessionParts();
  await stale;
});
