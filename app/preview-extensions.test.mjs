import assert from "node:assert/strict";
import { mkdtemp, readFile, rename, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { setTimeout as sleep } from "node:timers/promises";
import { adjacentFrame, isFontSpecimen, isTextPaging, parseArchiveReply, parseTextReply, parseVideoFrame,
  validOfficeFields } from "./preview-content.ts";
import { boundedFormula, diagramBlock, parseMermaid, prepareRichMarkdown, slideSections } from "./markdown-rich.ts";
import { nextZoom, physicalZoomKey, visualCompensation, zoomBounds } from "./preview-zoom.ts";
import { publishReady, requestOperation, writePinned } from "./request-files.ts";
import { worksheetViewport } from "./worksheet-preview.ts";

test("worksheet merges render one anchor even when scrolling into the middle of its span", () => {
  const span = {row:1,column:1,endRow:3,endColumn:2};
  const sheet = {name:"Sheet",columns:[
    {index:1,label:"A",widthChars:12}, {index:2,label:"B",widthChars:12},
  ], cells:[], merges:[span]};
  const payload = {name:"merged.xlsx",bodyFormat:"office-markdown",body:"cells",truncated:false,officeSheets:[sheet]};
  assert.ok(validOfficeFields(payload));
  assert.ok(!validOfficeFields({...payload,officeSheets:[{...sheet,merges:[span,{...span,row:2}]}]}));
  assert.ok(!validOfficeFields({...payload,officeSheets:[{...sheet,merges:[{...span,endColumn:3}]}]}));
  const grid = {headers:["Row","A","B","C"],rowCount:4,readRow:i => [String(i + 1),i === 0 ? "Anchor" : "", "", "Other"]};
  assert.deepEqual(worksheetViewport(grid,[span],{start:1,end:2},{start:2,end:4}),[
    {row:0,endRow:2,column:1,endColumn:2,text:"Anchor"},
    {row:1,endRow:1,column:3,endColumn:3,text:"Other"},
  ]);
});

test("global zoom preserves center, clamps both screen edges and compounds without double-fitting rasters", () => {
  const bounds = (x,y,width,height) => ({origin:{x,y},size:{width,height}});
  const work = bounds(-1600,40,1600,960), base = {width:600,height:500}, min = {width:280,height:200};
  const current = bounds(-1000,240,600,500);
  assert.deepEqual(zoomBounds(base,current,work,min,1.2),bounds(-1060,190,720,600));
  assert.deepEqual(zoomBounds(base,current,work,min,2),bounds(-1300,40,1200,960));
  assert.deepEqual(zoomBounds(base,bounds(-420,0,410,410),work,min,2),bounds(-1200,40,1200,960));
  assert.deepEqual(zoomBounds({width:300,height:210},current,work,min,.75).size,min);
  assert.equal(visualCompensation({width:900,height:1000},{width:600,height:300},
    {factor:2,delta:{width:300,height:500}}),4/3);
  assert.equal(visualCompensation({width:900,height:1000},{width:200,height:500},
    {factor:2,delta:{width:300,height:500}}),1);
  assert.deepEqual([nextZoom(80,-1),nextZoom(195,1),nextZoom(160,0)],[75,200,100]);
  assert.equal(nextZoom(75,1),80);
  assert.deepEqual(["NumpadAdd","NumpadSubtract","Numpad0","Insert"].map(physicalZoomKey),[1,-1,0,undefined]);
});

test("text chunk replies match the selected mode, preserve byte offsets and reject a different file size", () => {
  const total = 480000, paging = {totalBytes:total,chunkStart:316161,chunkEnd:total,hasPrevious:true,hasNext:false,mode:"tail"};
  assert.ok(isTextPaging(paging,total));
  assert.ok(!isTextPaging({...paging,chunkStart:2},total));
  assert.ok(!isTextPaging({...paging,hasNext:true},total));
  const reply = {revision:3,status:"ok",body:"最后一行",encoding:"gb18030",textPaging:paging};
  assert.equal(parseTextReply(reply,4,total,"tail"),null);
  assert.equal(parseTextReply(reply,3,total+1,"tail").status,"invalid");
  assert.equal(parseTextReply(reply,3,total,"head").status,"invalid");
  assert.equal(parseTextReply(reply,3,total,"tail").body,"最后一行");
  assert.deepEqual(parseTextReply({revision:4,status:"changed"},4,total,"prev"),{status:"changed"});
});

test("video stepping uses sample timestamps rather than assuming a frame rate; copying is explicit", () => {
  const asset = "video-frame-" + "2".repeat(32) + ".jpg";
  const reply = {revision:19,status:"ok",positionMs:600,frameTime100ns:5833333,nextPositionMs:626,asset,
    width:320,height:240,imageWidth:320,imageHeight:240};
  const frame = parseVideoFrame(reply,19,600,2000,false);
  assert.equal(frame.asset,asset);
  assert.equal(adjacentFrame(600,2000,-1,frame),583);
  assert.equal(adjacentFrame(600,2000,1,frame),626);
  assert.equal(adjacentFrame(600,2000,-1,{...frame,frameTime100ns:6000000}),599);
  assert.equal(adjacentFrame(600,2000,1,{...frame,nextPositionMs:undefined}),null);
  assert.equal(parseVideoFrame({...reply,asset:"../" + asset},19,600,2000,false),"failed");
  assert.equal(parseVideoFrame({...reply,clipboardStatus:"ok"},19,600,2000,false),"failed");
  assert.equal(parseVideoFrame({...reply,clipboardStatus:"busy"},19,600,2000,true).clipboardStatus,"busy");
});

test("Office images, sheet styling, slide outlines and archive child IDs stay within their own payload forms", () => {
  const office = {body:"",bodyFormat:"office-markdown",truncated:false};
  const asset = "image-" + "a".repeat(64) + ".png";
  const image = {asset,width:20,height:10,imageWidth:20,imageHeight:10};
  assert.ok(validOfficeFields({...office,name:"Word.docx",officeImages:[image]}));
  assert.ok(!validOfficeFields({...office,name:"Word.docx",officeImages:[{...image,asset:"../" + asset}]}));
  assert.ok(!validOfficeFields({...office,name:"Excel.xlsx",officeImages:[image]}));
  const sheet = {name:"Data",columns:[{index:1,label:"A",widthChars:24.5}],cells:[
    {row:1,column:1,type:"number",align:"right",header:false,bold:true}]};
  assert.ok(validOfficeFields({...office,name:"Excel.xlsx",officeSheets:[sheet]}));
  assert.ok(!validOfficeFields({...office,name:"Excel.xlsx",officeSheets:[{...sheet,cells:[{...sheet.cells[0],row:121}]}]}));
  assert.ok(validOfficeFields({...office,name:"Deck.pptx",officeSlides:[{index:1,title:"Title",snippet:"Excerpt"}]}));
  const page = {index:1,title:"Title",snippet:"Excerpt",frame:{asset,width:1024,height:576}};
  assert.ok(validOfficeFields({...office,name:"Deck.pptx",officeSlides:[page]}));
  for (const frame of [{...page.frame,asset:"../" + asset},{...page.frame,width:0},{...page.frame,height:1025}])
    assert.ok(!validOfficeFields({...office,name:"Deck.pptx",officeSlides:[{...page,frame}]}));
  assert.ok(!validOfficeFields({...office,name:"Deck.ppt",officeSlides:[page]}));
  assert.equal(slideSections("## 第 1/2 页 · 首页\n\nHello\n## 第 2/2 页\nLater").get(2),"## 第 2/2 页\nLater");
  const base = {revision:1,status:"ok",name:"Report.pdf",size:999,asset:"archive-item-" + "a".repeat(32) + ".pdf"};
  const uuid = "8a35daca-6845-4bed-b8c3-23620120ca51";
  assert.equal(parseArchiveReply({...base,previewRequest:uuid},1).previewRequest,uuid);
  assert.equal(parseArchiveReply({...base,previewRequest:"../" + uuid},1),"failed");
  assert.ok(isFontSpecimen({name:"Font Regular",family:"Font",weight:400,style:"normal",hasCjk:false}));
});

test("local diagrams and TeX are bounded and invalid or unsupported Markdown falls back without loading URLs", () => {
  assert.ok(boundedFormula(String.raw`\frac{a_1}{\sqrt{b^2}}`));
  assert.ok(!boundedFormula(String.raw`\def\a{\a}\a`));
  assert.ok(!boundedFormula("{".repeat(17) + "x" + "}".repeat(17)));
  assert.equal(parseMermaid("flowchart LR\nA[Open] -->|yes| B{Save}\nB-.-> C[Close]").edges[0].label,"yes");
  assert.equal(parseMermaid("sequenceDiagram\nparticipant A as Client\nA->>B: Request\nB-->>A: Response").kind,"sequence");
  assert.equal(parseMermaid("stateDiagram-v2\n[*] --> Ready\nReady --> [*]: Stop").nodes.length,3);
  assert.equal(parseMermaid("graph TD\nA --> B\nclick B https://example.test"),undefined);
  assert.equal(parseMermaid("graph TD\nA --> B\n%%{init: {}}%%"),undefined);
  const document = {blocks:[{type:"codeBlock",language:"mermaid",code:"graph TD\nA --> B"},
    {type:"paragraph",content:[{type:"math",tex:"x".repeat(769)},{type:"image",src:"https://example.test/a",alt:"inert"}]}]};
  const ready = prepareRichMarkdown(document,false);
  assert.equal(ready.blocks[0].name,diagramBlock);
  assert.deepEqual(ready.blocks[1].content.map(x => x.type),["text","text"]);
  const images = {blocks:[{type:"paragraph",content:[{type:"image",src:"../asset.png",alt:"local"},
    {type:"image",src:"https://example.test/a",alt:"external"}]}]};
  assert.deepEqual(prepareRichMarkdown(images,true,url => url === "../asset.png" ?
    {src:"file:///stage/asset.png",width:20,height:10} : undefined).blocks[0].content.map(x => x.type),["image","text"]);
});

test("nested ready, pinned PID and large text broker replies use the staged atomic filenames", async () => {
  const dir = await mkdtemp(join(tmpdir(),"preview-extension-test-"));
  const request = join(dir,"request.previewreq");
  try {
    await publishReady(request);
    assert.equal(await readFile(join(dir,"ready"),"utf8"),"dismiss-v1");
    await writePinned(request,"34568");
    assert.equal(await readFile(join(dir,"pinned"),"utf8"),"34568");
    let first = true;
    await writePinned(request,"34569",() => { const allowed = first; first = false; return allowed; });
    assert.equal(await readFile(join(dir,"pinned"),"utf8"),"34568");
    await assert.rejects(readFile(join(dir,"pinned.tmp")));
    await writePinned(request,null);
    await assert.rejects(readFile(join(dir,"pinned")));
    await assert.rejects(writePinned(request,"garbage"));

    const command = join(dir,"text-chunk.json"), result = join(dir,"text-chunk-result.json");
    await writeFile(result,JSON.stringify({revision:6,body:"stale"}));
    const body = "line\n".repeat(2000), pending = requestOperation(request,"text-chunk",{revision:7,action:"tail"},
      value => value.revision === 7 ? value.body : null,() => true);
    let sent;
    for (let i=0; i<100 && !sent; i++) {
      sent = await readFile(command,"utf8").catch(() => undefined);
      if (!sent) await sleep(5);
    }
    assert.deepEqual(JSON.parse(sent),{revision:7,action:"tail"});
    await writeFile(result + ".tmp",JSON.stringify({revision:7,body}));
    await rename(result + ".tmp",result);
    assert.equal(await pending,body);
  } finally { await rm(dir,{recursive:true,force:true}); }
});
