import assert from "node:assert/strict";
import {test} from "node:test";
import {PdfThumbnailQueue} from "./ui/pdf-thumbnail-queue.ts";
import {legacyPdfText, pdfPartFrame, pdfPartText} from "./ui/pdf-part-reply.ts";
import {pdfResize} from "./ui/pdf-resize.ts";
import {pdfReloadPosition} from "./ui/pdf-reading-position.ts";

test("PDF reload waits for the clamped target and layout, then consumes its viewport once", () => {
  const saved = {page:9,zoom:2,pan:{x:-70,y:90}}, view = {width:400,height:400};
  const target = {page:3,width:800,height:400}, reload = pdfReloadPosition(saved,3);
  assert.equal(reload.take({...target,page:1},view,1),undefined);
  assert.equal(reload.take(target,{width:0,height:0},1),undefined);
  assert.deepEqual(reload.pending,{...saved,page:3}); // Available to another reload during decode.
  assert.deepEqual(reload.take(target,view,1),{zoom:2,pan:{x:-70,y:0}});
  assert.equal(reload.take(target,view,1),undefined);
});

test("PDF restore uses the new page bounds and visual scale, and cannot replay after cancellation", () => {
  const view = {width:400,height:400}, page = {...view,page:1};
  const saved = {page:1,zoom:8,pan:{x:5000,y:-5000}};
  const reload = pdfReloadPosition(saved,1);
  assert.deepEqual(reload.take(page,view,0.5),{zoom:5,pan:{x:300,y:-300}});
  const superseded = pdfReloadPosition(saved,1);
  superseded.cancel();
  assert.equal(superseded.take(page,view,1),undefined);
  assert.equal(pdfReloadPosition(undefined,3).pending,undefined);
});

test("a PDF resize burst presents only the final viewport after 160 ms, not on first paint", t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  const seen = [], resize = pdfResize(size => seen.push(size));
  const initial = {width:600,height:800};
  resize.layout(initial);
  assert.deepEqual(seen,[initial]);
  for (let i = 1; i <= 12; i++) {
    resize.layout({width:600+i,height:800+i});
    if (i < 12) t.mock.timers.tick(25);
    assert.deepEqual(seen,[initial]);
  }
  t.mock.timers.tick(159);
  const final = {width:612,height:812};
  resize.layout(final); // An origin-only layout event must not restart the timer.
  assert.deepEqual(seen,[initial]);
  t.mock.timers.tick(1);
  t.mock.timers.tick(500);
  assert.deepEqual(seen,[initial,final]);
});

test("disposing a PDF drops its pending viewport without affecting its replacement", t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  const old = [], next = [];
  const resize = pdfResize(size => old.push(size)), replacement = pdfResize(size => next.push(size));
  const initial = {width:600,height:800}, pending = {width:630,height:750};
  resize.layout(initial);
  resize.layout(pending);
  t.mock.timers.tick(80);
  resize.cancel();
  replacement.layout(pending);
  t.mock.timers.tick(500);
  assert.deepEqual(old,[initial]);
  assert.deepEqual(next,[pending]);
});

test("first visible PDF tile submits synchronously, and foreground revocation interrupts the native lane", async () => {
  let page = 3, abort, published = false, interrupted = 0;
  const q = new PdfThumbnailQueue(() => page, async (_p,current) => {
    await new Promise(done => { abort = done; });
    published = current();
  }, () => { interrupted++; abort(); });
  q.immediate();
  assert.equal(typeof abort,"function"); // No timer or 140 ms quiet period.
  page = undefined; q.cancel();
  await Promise.resolve();
  assert.equal(interrupted,1);
  assert.equal(published,false);
});

test("native thumbnails cannot advertise a body-sized raster, external path, wrong page or count", () => {
  const value = {status:"ok",page:2,pageCount:24,image:"image-" + "1".repeat(64) + ".png",
    width:800,height:1000,imageWidth:166,imageHeight:208};
  assert.equal(pdfPartFrame(value,2,24,true).page,2);
  for (const change of [{imageWidth:177},{imageHeight:209},{page:1},{pageCount:25},
    {revision:99},{image:"../file.png"},{imageWidth:undefined}])
    assert.equal(pdfPartFrame({...value,...change},2,24,true),"failed");
  assert.equal(pdfPartFrame({...value,imageWidth:800,imageHeight:1000},2,24,false).page,2);
});

test("PDF session text reuses the strict v1 text cap and status schema", () => {
  assert.deepEqual(pdfPartText({status:"empty"}),{status:"empty"});
  assert.deepEqual(pdfPartText({status:"ok",text:"page two"}),{status:"ok",text:"page two"});
  for (const invalid of [{status:"ok",text:"x".repeat(16001)}, {status:"ok",text:"x",path:"test"},null])
    assert.deepEqual(pdfPartText(invalid),{status:"failed"});
});

test("a single viewport move starts immediately; only rapid subsequent movement debounces", async t => {
  t.mock.timers.enable({apis:["setTimeout"]});
  let page = 1;
  const seen = [];
  const q = new PdfThumbnailQueue(() => page, async p => { seen.push(p); page = undefined; });
  q.viewport(true,0);
  await Promise.resolve();
  page = 5; q.viewport(false,2000);
  await Promise.resolve();
  page = 6; q.viewport(false,2020);
  page = 8; q.viewport(false,2050);
  assert.deepEqual(seen,[1,5]);
  t.mock.timers.tick(140);
  assert.deepEqual(seen,[1,5,8]);
});

test("v1 page-text supports an echoed page without accepting another page or extra fields", () => {
  const v = {status:"ok",revision:2,page:4,text:"Page 4"};
  assert.deepEqual(legacyPdfText(v,2,4),{status:"ok",text:"Page 4"});
  assert.equal(legacyPdfText(v,2,5),null);
  assert.equal(legacyPdfText(v,1,4),null);
  assert.deepEqual(legacyPdfText(v,2),{status:"failed"});
  assert.deepEqual(legacyPdfText({...v,path:"file"},2,4),{status:"failed"});
});
