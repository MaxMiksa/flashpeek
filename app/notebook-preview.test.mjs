import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { registerHooks } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { parseNotebook } from "./notebook-preview.ts";

const png = "iVBORw0KGgoAAAANSUhEUgAAAAQAAAADCAIAAAA7ljmRAAAADElEQVR4nGNgIAoAAAAnAAHKRxGqAAAAAElFTkSuQmCC";
const jpeg = "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjL/wAARCAABAAEDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAj/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFAEBAAAAAAAAAAAAAAAAAAAAAP/EABQRAQAAAAAAAAAAAAAAAAAAAAD/2gAMAwEAAhEDEQA/AJ/AB//Z";
const display = data => ({output_type:"display_data",data});
const code = outputs => ({cell_type:"code",source:["print(42)","\n"],execution_count:0,outputs});
const source = cells => JSON.stringify({nbformat:4,metadata:{kernelspec:{language:"python"}},cells});

test("Notebook accepts v4 cells and only saved, allowlisted representations", () => {
  const md = "<script>literal()</script>\n# Findings";
  const {content:b} = parseNotebook(source([{cell_type:"markdown",source:md},code([
    display({"image/png":[png.slice(0,32),png.slice(32)],"text/plain":"repr"}),display({"image/jpeg":jpeg}),
    display({"text/html":"untrusted","text/plain":"safe"}),{output_type:"stream",name:"stderr",text:["a","b"]},
    {output_type:"error",ename:"ValueError",evalue:"bad",traceback:["untrusted"]},
    display({"application/javascript":"untrusted","image/svg+xml":"untrusted"}),
    display({"image/jpeg":Buffer.from("<svg>untrusted</svg>").toString("base64")})])]));
  assert.equal(b.language,"python");
  assert.equal(b.cells[0].source,md);
  const c = b.cells[1];
  assert.equal(c.source,"print(42)\n");
  assert.equal(c.count,0);
  assert.deepEqual(c.outputs.map(o => o.kind),["image","image","text","stderr","error"]);
  assert.deepEqual(c.outputs.map(o => o.text ?? o.width),[4,1,"safe","ab","ValueError: bad"]);
  assert.ok(!JSON.stringify(b).includes("untrusted"));
  assert.ok(b.skipped);
});

test("Notebook clips cell, source, image, pixel and output budgets without decoding oversized Base64", () => {
  const large = Buffer.from(png,"base64");
  large.writeUInt32BE(100_000,16);
  const cells = [code([display({"image/png":"a".repeat(512*1024+1),"text/plain":"fallback"}),
    display({"image/png":large.toString("base64")}),...Array(18).fill(display({"text/plain":"line"}))]),
    ...Array(200).fill({cell_type:"markdown",source:["line".repeat(3000),"tail"]})];
  const {content:b} = parseNotebook(source(cells));
  assert.ok(b.limited);
  assert.equal(b.cells.length,200);
  assert.equal(b.total,201);
  assert.equal(b.cells[0].outputs.length,15);
  assert.equal(b.cells[0].outputs[0].text,"fallback");
  assert.ok(!b.cells[0].outputs.some(o => o.kind === "image"));
  assert.equal(b.cells[1].source.length,8192);
  assert.ok(b.cells[1].source.endsWith("…"));
  assert.ok(b.cells.reduce((sum,c) => sum+c.source.length,0) <= 128*1024);
  assert.equal(parseNotebook("[".repeat(65)+"]".repeat(65)).code,"notebook-limit");
});

test("Host staging and inline Notebook requests share parsing, notices and the read-only boundary", async t => {
  const hook = registerHooks({resolve(id,ctx,next) {
    return next(id.startsWith("./") && !/\.[a-z]+$/.test(id) ? id+".ts" : id,ctx);
  }});
  t.after(() => hook.deregister());
  const {previewPayload} = await import("./preview-payload.ts");
  const dir = await mkdtemp(join(tmpdir(),"notebook-test-")), request = join(dir,"request.previewreq");
  t.after(() => rm(dir,{recursive:true,force:true}));
  for (const body of [source([code([])]),"{","{}",'{"nbformat":3,"cells":[]}']) {
    const data = {name:"Note.IPYNB",size:Buffer.byteLength(body)};
    await writeFile(join(dir,"notebook.json"),body);
    const inline = await previewPayload({...data,body},request);
    const staged = await previewPayload({...data,notebook:true},request);
    assert.deepEqual(inline,staged);
    assert.equal(staged.editable,false);
    assert.equal(staged.body,undefined);
    if (body.includes("print")) assert.equal(staged.notebookContent.cells[0].count,0);
    else assert.equal(staged.notice.code,"invalid-notebook");
    for (const extra of [{editable:true},{saveMode:"manual"},{body},{notebookContent:{}}])
      await assert.rejects(previewPayload({...data,notebook:true,...extra},request));
  }
});
