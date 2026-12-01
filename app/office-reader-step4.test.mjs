import assert from "node:assert/strict";
import { test } from "node:test";
import { mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { registerHooks } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { officePosition, officeReader, readOfficeFragment, sheetIndex, validOfficeIndex } from "./office-reader.ts";

const hooks = registerHooks({resolve(s,c,next) {
  return next(s.startsWith("./") && !/\.\w+$/.test(s) ? s+".ts" : s,c);
}});
const {previewPayload} = await import("./preview-payload.ts");
hooks.deregister();
const uuid = "f8637136-6900-4c58-873e-5057124b74fd";
const request = join(uuid,"request.previewreq");
const cap = {kind:"office",version:1,generation:1,session:uuid};
const deck = {kind:"pptx",count:3,names:["One","Two","Three"]};
const base = {name:"Deck.pptx",size:300,bodyFormat:"office-markdown",truncated:false,body:"First"};
const first = {body:"First",more:true};
const reply = body => ({body,more:false,assets:{}});

test("Office snapshots and continuations enforce the same UTF-8 and read-only boundary", async () => {
  const fits = "文".repeat(54613) + "a"; // exactly 160 KiB
  for (const kind of ["docx","xlsx","pptx"]) {
    const file = {...base,name:"Protected." + kind,body:fits};
    const dir = {kind,count:2,names:["One","Two"]};
    assert.equal((await previewPayload(file,request)).editable,false);
    assert.equal((await readOfficeFragment(dir,2,reply(fits),request,()=>true)).body,fits);
    for (const fields of [{body:fits+"a"},{editable:true},{saveMode:"manual"},
        {body:"",visualSource:{kind:"svg",staged:true}}])
      await assert.rejects(previewPayload({...file,...fields},request), /Invalid request/);
    for (const fields of [{body:fits+"a"},{editable:true},{saveMode:"manual"}])
      await assert.rejects(readOfficeFragment(dir,2,{...reply("Part"),...fields},request,()=>true));
  }
});

test("only a top-level validated OOXML snapshot and same-directory offer opt into the Office reader", async () => {
  const accepted = await previewPayload({...base,officeParts:deck,sessionParts:cap},request);
  assert.equal(accepted.officeParts.kind,"pptx");
  assert.equal(accepted.editable,false);
  const noParts = async (fields,nested=false) => {
    const result = await previewPayload({...base,officeParts:deck,sessionParts:cap,...fields},request,undefined,nested);
    assert.equal(result.officeParts,undefined);
    assert.equal(result.sessionParts,undefined);
    return result;
  };
  for (const fields of [{sessionParts:undefined},{sessionParts:{...cap,version:2}},
    {sessionParts:{...cap,session:"210f3b8b-5bef-43ff-9f88-61ecccb92753"}},{sessionParts:{...cap,kind:"folder"}},
    {officeParts:undefined},{officeParts:{...deck,kind:"docx"}},{officeParts:{...deck,count:2}},
    {officeParts:{...deck,names:["A","B","x".repeat(241)]}},{officeParts:{...deck,count:257}},
    {ext:"csv"},{name:"Legacy.ppt"}]) await noParts(fields);
  await noParts({},true);
  const plain = await noParts({name:"notes.txt",bodyFormat:undefined,editable:true,saveMode:"manual"});
  assert.equal(plain.editable,true);
  assert.equal(plain.saveMode,"manual");
  await assert.rejects(previewPayload({...base,editable:true,officeParts:deck,sessionParts:cap},request));
  const old = await noParts({body:"full v1 projection",officeParts:undefined,sessionParts:undefined,
    officeSlides:[{index:1,title:"One",snippet:"First"},{index:2,title:"Two",snippet:"Next"}]});
  assert.equal(old.body,"full v1 projection");
  assert.equal(old.officeSlides.length,2);
  const limited = await previewPayload({...base,officeSlides:old.officeSlides,officeParts:deck,sessionParts:cap},request);
  assert.equal(limited.officeSlides.length,1);
});

test("PPTX selections overtake pending work; returning to the snapshot and closing retire the foreground lease", async () => {
  const pages = [], pending = [], releases = [];
  const r = officeReader(deck,request,first,p=>pages.push(p),(req,op,index)=>new Promise(resolve=>{
    assert.equal(req,request); assert.equal(op,"office-slide"); pending.push({index,resolve});
  }),(req,op)=>releases.push([req,op]));
  await r.select(1); await r.select(4);
  assert.deepEqual(pending,[]); // no handshake at mount, no out-of-range I/O
  const slow = r.select(2), fast = r.select(3);
  assert.deepEqual(pending.map(p=>p.index),[2,3]);
  pending[1].resolve(reply("Three")); await fast;
  pending[0].resolve(reply("Stale")); await slow;
  assert.deepEqual(pages.filter(p=>p.content).map(p=>p.content.body),["Three"]);
  await r.select(1);
  assert.equal(pages.at(-1).content,first);
  const old = r.select(2);
  r.close(); r.close();
  pending[2].resolve(reply("Closed")); await old;
  assert.deepEqual(releases,[[request,"office-slide"],[request,"office-slide"]]);
  assert.equal(pages.some(p=>p.content?.body === "Closed"),false);
});

test("sheet navigation uses disjoint windows; no page-next can accidentally select another worksheet", async () => {
  const sheets = {kind:"xlsx",names:["First","Second"],count:2};
  const indexes = [], published = [];
  const r = officeReader(sheets,request,first,p=>published.push(p),async (_,op,index)=>{
    indexes.push(index); assert.equal(op,"office-sheet");
    return {body:"1 sheets\n## Second\n| Row | A |\n| --- | --- |\n| 2 | Yes |",
      more:index === 1025,assets:{officeSheets:[{name:"Second",columns:[],cells:[]}]}};
  },()=>{});
  await r.select(sheetIndex(1,0));
  assert.deepEqual(officePosition(sheets,published.at(-1)),{group:1,offset:0,previous:false,next:true});
  await r.select(sheetIndex(1,1));
  assert.deepEqual(officePosition(sheets,published.at(-1)),{group:1,offset:1,previous:true,next:false});
  assert.deepEqual(indexes,[1025,1026]);
  assert.equal(officePosition(sheets,{index:1024,content:first}).next,false);
  assert.equal(validOfficeIndex(sheets,sheetIndex(2,0)),false);
  assert.equal(validOfficeIndex(sheets,1.5),false);
  r.close();
});

test("document continuation releases failed fragments and can retry without granting a new session", async () => {
  const doc = {kind:"docx",count:2,names:[]}, pages = [], releases = [];
  let tries = 0;
  const r = officeReader(doc,request,first,p=>pages.push(p),async (_,op,index)=>{
    assert.equal(index,2); assert.equal(op,"office-doc");
    return ++tries === 1 ? {...reply("bad"),assets:{officeImages:[{asset:"../../bad"}]}} : reply("Final section");
  },(_,op)=>releases.push(op));
  await r.select(2); assert.equal(pages.at(-1).failed,true);
  await r.select(2); assert.equal(pages.at(-1).content.body,"Final section");
  assert.equal(officePosition(doc,pages.at(-1)).next,false);
  r.close();
  assert.deepEqual(releases,["office-doc","office-doc"]);
});

test("fragment assets repeat snapshot schema, staging, size and cancellation checks before the renderer sees them", async t => {
  const root = await mkdtemp(join(tmpdir(),"preview-step4-office-client-"));
  t.after(()=>rm(root,{recursive:true,force:true}));
  const req = join(root,uuid,"request.previewreq"), asset = "image-"+"1".repeat(64)+".png";
  const image = {asset,width:800,height:600,imageWidth:400,imageHeight:300};
  const frame = {asset,width:640,height:360}, slide = {index:2,title:"Second",snippet:"Safe",frame};
  const build = (assets,body="Independent Markdown")=>({body,assets,more:false});
  const parse = (assets,current=()=>true)=>readOfficeFragment(deck,2,build(assets),req,current);
  await mkdir(join(root,uuid));
  assert.equal((await parse({officeSlides:[slide]})).officeSlides[0].frame,undefined);
  await writeFile(join(root,asset),"frame");
  assert.deepEqual((await parse({officeSlides:[slide]})).officeSlides[0].frame,frame);
  for (const invalid of [{officeSlides:[{...slide,index:1}]},{officeSlides:[slide,slide]},
    {officeSlides:[{...slide,frame:{...frame,asset:"../"+asset}}]},{officeSlides:[{...slide,frame:{...frame,width:2048}}]},
    {officeImages:[image]},{path:"other-file"},{officeSlides:[{...slide,title:"x".repeat(161)}]}])
    await assert.rejects(parse(invalid));
  await assert.rejects(parse({officeSlides:[slide]},()=>false));
  await assert.rejects(readOfficeFragment(deck,2,build({},"x".repeat(160*1024+1)),req,()=>true));
  const doc = {kind:"docx",count:2,names:[]};
  assert.deepEqual((await readOfficeFragment(doc,2,build({officeImages:[image]}),req,()=>true)).officeImages,[image]);
  const big = {...image,width:2000,height:1500,imageWidth:2000,imageHeight:1500};
  const budgeted = await readOfficeFragment(doc,2,build({officeImages:Array(8).fill(big)}),req,()=>true);
  assert.equal(budgeted.officeImages.length,6);
  await writeFile(join(root,asset),"");
  assert.deepEqual((await readOfficeFragment(doc,2,build({officeImages:[image]}),req,()=>true)).officeImages,[]);
});
