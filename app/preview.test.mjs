import assert from "node:assert/strict";
import { mkdtemp, readFile, rename, rm, unlink, writeFile } from "node:fs/promises";
import { registerHooks } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { test } from "node:test";
import { ImageBudget } from "./load-budget.ts";
import { control, isOfficeMarkdown, isOverview, isPlayback, mediaByteLimit, mediaTime, pageTarget, parsePageReply, parsePdfTextReply, pdfTextLimit,
  transport, validOfficeFields, validPixels } from "./preview-content.ts";
import { isNotice, isReadOnlyReason, noticeReason, readOnlyLabel } from "./preview-notice.ts";
import { worksheetPreview } from "./worksheet-preview.ts";
import { waitForRequest } from "./request-files.ts";
import { interpolatePreviewFrame, previewFrame } from "./preview-zoom.ts";

const layoutUrl = new URL("./preview-layout.ts", import.meta.url);
const layoutHooks = registerHooks({
  resolve(specifier, context, nextResolve) {
    return nextResolve(context.parentURL === layoutUrl.href && ["./markdown-table", "./ui/preview-theme"].includes(specifier)
      ? specifier + ".ts" : specifier, context);
  },
});
const { documentExceedsTwoViewports, markdownReadingSize, previewWindowSize } = await import(layoutUrl.href);
layoutHooks.deregister();

test("folder panels fit the available work height without changing ordinary panels", () => {
  const screen = {width:1440,height:900}, work = {width:1440,height:860};
  const panel = {width:630,height:720};
  assert.equal(previewWindowSize({panel,folder:true},screen,work).height,720);
  assert.equal(previewWindowSize({panel},screen,work).height,645);
  assert.equal(previewWindowSize({panel:{...panel,height:3200},folder:true},screen,work).height,828);
});

test("in-place file revisions commit the new content size at current zoom around the same center", async () => {
  const work = {origin:{x:-1280,y:32},size:{width:1280,height:768}}, minimum = {width:280,height:200};
  const base = content => previewWindowSize(content,work.size,work.size);
  const current = previewFrame(base({body:"small text",markdown:false,lineNumbers:false}),undefined,work,minimum,1.3);
  const picture = base({width:500,height:900});
  const target = previewFrame(picture,current,work,minimum,1.3);
  assert.notDeepEqual(current.size, target.size);
  assert.equal(target.size.height,Math.round(picture.height * 1.3));
  assert.deepEqual(interpolatePreviewFrame(current,target,0),current);
  assert.deepEqual(interpolatePreviewFrame(current,target,1),target);
  const mid = interpolatePreviewFrame(current,target,0.5);
  for (const rect of [mid,target]) {
    assert.ok(Math.abs(rect.origin.x + rect.size.width / 2 - current.origin.x - current.size.width / 2) <= 1);
    assert.ok(Math.abs(rect.origin.y + rect.size.height / 2 - current.origin.y - current.size.height / 2) <= 1);
  }
  const edge = previewFrame(base({panel:{width:630,height:520}}),{...current,origin:work.origin},work,minimum,2);
  assert.equal(edge.origin.x,work.origin.x);
  assert.equal(edge.origin.y,work.origin.y);
  assert.equal(edge.size.height,work.size.height);
  const app = await readFile(new URL("./App.tsx", import.meta.url),"utf8");
  assert.match(app,/windowBase = size;\s*const frame = work && previewFrame\(frameSize, old \? state\?\.bounds : undefined, work, minWindow, factor,\s*next\.overview\?\.kind === "folder"\)/);
  assert.match(app,/if \(frame\) win.setBounds\(frame\)/);
});

test("the opening Markdown reading size accounts for a fully reserved rail and narrow screens", () => {
  assert.deepEqual(markdownReadingSize({width:950,height:380},294),{width:656,height:380});
  assert.deepEqual(markdownReadingSize({width:400,height:380},294),{width:240,height:380});
});

test("the packaged runner and native hosts agree on the FlashPeek identity", async () => {
  const read = path => readFile(new URL(path, import.meta.url), "utf8");
  const [manifest, launcher, cli] = await Promise.all([read("./nsh.json"),
    read("../windows/launch/PreviewLauncher.cpp"), read("../windows/PreviewCli.cs")]);
  const {name, window, id, singleInstance, dataDir} = JSON.parse(manifest);
  assert.equal(name, "FlashPeek");
  assert.equal(window.title, name);
  assert.equal(id, "dev.flashpeek.windows.v2");
  assert.equal(singleInstance, true);
  assert.equal(dataDir, "${homeDir}/dev.flashpeek.windows");
  const property = `"nsh.app.${id}"`;
  assert.ok(launcher.includes(property) && cli.includes(property), "native hosts must recognize the same channel as NSH");
});

test("opening width trades near-cap wrapping for height without stretching short notes", () => {
  const work = {width:1920,height:900};
  const markdown = body => ({body,markdown:true,lineNumbers:false});
  const paragraph = "字".repeat(53);
  const compact = previewWindowSize(markdown("# Hello\n\nA short note."), work);
  assert.deepEqual(compact,{width:400,height:220});
  const nearCap = Array(8).fill(paragraph).join("\n\n");
  const size = previewWindowSize(markdown(nearCap), work);
  assert.ok(size.width > 760 && size.width <= 920);
  assert.ok(size.height <= 420);
  const long = previewWindowSize(markdown(Array(65).fill(paragraph).join("\n\n")), work);
  assert.ok(long.width > 760 && long.width < 920);
  assert.equal(long.height, 675);
  assert.deepEqual(previewWindowSize({panel:{width:800,height:800}},work,{width:900,height:600}),{width:675,height:450});
});

test("opening Markdown leaves room for chrome, list starts, and heading gaps without an extra outline row", () => {
  const body = "# Index\n\nShort introduction.\n- First\n- Second\n- Third\n- Fourth\n\n" +
    "## Details\n- Alpha\n- Beta\n- Last line";
  const markdown = {body,markdown:true,lineNumbers:false};
  assert.deepEqual(previewWindowSize(markdown,{width:1920,height:1080}),{width:400,height:445});
  assert.deepEqual(previewWindowSize(markdown,{width:1920,height:540}),{width:400,height:405});
});

test("source previews keep internal blank lines and size for wrapping with or without a gutter", () => {
  const work = {width:1280,height:800};
  const body = Array.from({length:10}, (_, i) => "Record " + i).join("\n\n");
  for (const lineNumbers of [false,true]) {
    const text = {body,markdown:false,lineNumbers};
    assert.deepEqual(previewWindowSize(text,work),{width:400,height:448});
    assert.deepEqual(previewWindowSize({...text,body:body.replaceAll("\n","\r\n") + "\r\n"},work),
      {width:400,height:448});
    assert.equal(previewWindowSize({...text,body:("字".repeat(180) + "\n").repeat(30)},work).height,600);
  }
});

test("the outline threshold measures wrapped content at the opening width, strictly above two heights", () => {
  const doc = body => ({body,markdown:true,lineNumbers:false});
  const viewport = {width:650,height:300};
  const paragraphs = n => Array(n).fill("A short paragraph.").join("\n\n");
  assert.equal(documentExceedsTwoViewports(doc(paragraphs(14)), viewport), false);
  assert.equal(documentExceedsTwoViewports(doc(paragraphs(15)), viewport), true);
  const long = Array(11).fill("字".repeat(55)).join("\n\n");
  assert.equal(documentExceedsTwoViewports(doc(long), viewport), true);
  assert.equal(documentExceedsTwoViewports(doc(long), {...viewport,width:930}), false);
});

test("very tall tables reserve a bounded viewport in the outline height estimate", () => {
  const doc = body => ({body, markdown:true, lineNumbers:false});
  const viewport = {width:650, height:320};
  const wrap = table => "# Report\n\n" + table + "\n## Summary\n\nA short paragraph.";
  for (const [header, row] of [
    ["| A | B |\n| --- | --- |", "| Data | Value |"],
    ["Header\n:--:", "A long cell without pipes"],
    ["Header  \n:--:", "A long cell without pipes"],
    ["Header\n:---", "A long cell without pipes"],
    ["Header\n---:", "A long cell without pipes"],
  ]) {
    const body = wrap(header + "\n" + (row + "\n").repeat(600));
    assert.equal(documentExceedsTwoViewports(doc(body), viewport), false);
    assert.equal(documentExceedsTwoViewports(doc(body.replaceAll("\n", "\r\n")), viewport), false);
    assert.equal(documentExceedsTwoViewports(doc(body + "\n\n" + "Another paragraph.\n\n".repeat(12)), viewport), true);
  }
  for (const underline of ["---", "==="]) {
    const body = wrap(`Heading | Title\n${underline}\n` + "Long prose without table syntax.\n".repeat(600));
    assert.equal(documentExceedsTwoViewports(doc(body), viewport), true, "Setext preserves the estimated prose height");
  }
  const prose = wrap("Short line  \n".repeat(16));
  assert.equal(documentExceedsTwoViewports(doc(prose), viewport), true, "non-table hard breaks still occupy separate rows");
});

test("PDF text accepts only bounded replies for the current revision", () => {
  const revision = 2;
  const parse = fields => parsePdfTextReply({revision, ...fields}, revision);
  const text = "字".repeat(pdfTextLimit);
  assert.deepEqual(parse({status:"truncated", text}), {status:"truncated", text});
  assert.deepEqual(parse({status:"ok", text:" Line\n"}), {status:"ok", text:" Line\n"});
  for (const status of ["empty", "failed", "invalid", "timeout"])
    assert.deepEqual(parse({status}), {status});
  for (const fields of [{status:"ok",text:text + "x"}, {status:"ok",text:" \n "},
    {status:"empty",text:"no"}, {status:"ok",text:"text",page:1}, {status:"unknown"}])
    assert.deepEqual(parse(fields), {status:"failed"});
  assert.equal(parse({status:"ok",text:"Old text",revision:1}), null);
  assert.equal(parsePdfTextReply({status:"ok",text:"Text",revision:0}, 0), null);
});

test("worksheet table keeps escaped cells, blank coordinates and the last column as one lazy grid", () => {
  const source = [
    "2 张工作表", "", "## Budget", "", "3 × 3 行 × 列", "",
    "| 行 | A | B | C |", "| --- | --- | --- | --- |",
    String.raw`| 1 | Title \| with a slash \\ |  |  |`,
    "| 2 |  |  |  |", "", "| 行 | A | B | C |", "| --- | --- | --- | --- |", "| 3 |  |  | Right |", "",
    "## Notes", "", "No cell values in the preview range.",
  ].join("\r\n");
  const sheets = worksheetPreview(source);
  assert.equal(sheets.length,2);
  assert.deepEqual(sheets[0].grid.headers,["行","A","B","C"]);
  assert.equal(sheets[0].grid.rowCount,3);
  assert.deepEqual(sheets[0].grid.readRow(0),["1","Title | with a slash \\","",""]);
  assert.deepEqual(sheets[0].grid.readRow(1),["2","","",""]);
  assert.deepEqual(sheets[0].grid.readRow(2),["3","","","Right"]);
  assert.deepEqual(sheets[0].grid.readRow(0,{start:2,end:4}),["1","","",""]);
  assert.equal(sheets[1].grid,undefined);
});

test("six large staged images fit; repeated content is not charged twice", () => {
  const budget = new ImageBudget();
  for (let i = 0; i < 6; i++) assert.equal(budget.reserve("image-" + i, 2000, 1500), true);
  for (let i = 6; i < 8; i++) assert.equal(budget.reserve("image-" + i, 2000, 1500), true);
  assert.equal(budget.reserve("image-8", 2000, 1500), false);
  assert.equal(budget.reserve("image-0", 2000, 1500), true);
});

test("large display dimensions do not relax the staged raster budget", () => {
  assert.equal(validPixels(6000, 4000), true);
  assert.equal(validPixels(10_000, 5000), true);
  assert.equal(validPixels(12_001, 1000), false);
  assert.equal(validPixels(10_000, 5001), false);
  assert.equal(validPixels(6000, 4000, true), false);
  assert.equal(validPixels(2049, 1000, true), false);
  assert.equal(validPixels(2048, 1500, true), false);
  assert.equal(validPixels(2048, 1365, true), true);
  assert.equal(validPixels(2048, undefined, true), false);
});

const row = {name:"Notes", directory:false, encrypted:false, size:500, packed:0, modified:1700000000000};
const folder = {kind:"folder", files:1, folders:1, total:2, bytes:500, packedBytes:0, compression:null,
  truncated:false, timedOut:false, listLimited:false, skipped:0, entries:[row]};

test("folder overview accepts bounded rows and reports partial totals independently of the visible list", () => {
  assert.equal(isOverview(folder), true);
  assert.equal(isOverview({...folder, timedOut:true, truncated:true, skipped:1}), true);
  assert.equal(isOverview({...folder, timedOut:true}), false);
  assert.equal(isOverview({...folder, total:5001, files:5000}), false);
  assert.equal(isOverview({...folder, entries:[{...row, name:"../../one.txt"}]}), false);
  assert.equal(isOverview({...folder, entries:[{...row, encrypted:true}]}), false);
  assert.deepEqual(previewWindowSize({panel:{width:630,height:520}}, {width:800,height:600}), {width:600,height:450});
});

test("ZIP uses inert entry paths and checks catalog size, encryption and ratios", () => {
  const zip = {...folder, kind:"zip", files:700, total:701, packedBytes:200, compression:0.6, listLimited:true,
    entries:Array(500).fill({...row, name:"../shown-as-text.txt", packed:200, encrypted:true})};
  assert.equal(isOverview(zip), true);
  assert.equal(isOverview({...zip, compression:Infinity}), false);
  assert.equal(isOverview({...zip, entries:[...zip.entries, row]}), false);
  assert.equal(isOverview({...zip, entries:[{...zip.entries[0], name:"z".repeat(257)}]}), false);
  assert.match(noticeReason({kind:"failed",code:"invalid-zip"},false), /ZIP.*damaged/);
});

test("RAR has packed sizes; 7z catalogs never imply packed sizes or encryption metadata", () => {
  const rar = {...folder, kind:"rar", packedBytes:100, compression:0.8,
    entries:[{...row, name:"nested/../report", packed:100, encrypted:true}]};
  assert.equal(isOverview(rar), true);
  assert.equal(isOverview({...rar, truncated:true, timedOut:true, compression:null}), true);
  assert.equal(isOverview({...rar, kind:"7z", packedBytes:0, compression:null}), false);
  const seven = {...folder, kind:"7z", entries:[{...row, name:"nested/report"}]};
  assert.equal(isOverview(seven), true);
  assert.equal(isOverview({...seven, packedBytes:100}), false);
  assert.match(noticeReason({kind:"failed",code:"archive-encrypted"},false), /encrypted/);
  assert.match(noticeReason({kind:"unsupported",code:"archive-unavailable"},true), /Windows 无法列出/);
});

test("Office Markdown is explicit, inert, and cannot carry a save capability", () => {
  const office = {name:"REPORT.DOCX", bodyFormat:"office-markdown", body:"## Title", truncated:false};
  assert.equal(isOfficeMarkdown(office), true);
  assert.equal(validOfficeFields(office), true);
  for (const changed of [{editable:true}, {editable:false}, {saveMode:"manual"}, {body:undefined},
    {bodyFormat:undefined}, {bodyFormat:"html"}, {name:"report.md"}, {truncated:"false"}])
    assert.equal(validOfficeFields({...office, ...changed}), false);
  assert.equal(validOfficeFields({name:"budget.xls", notice:{kind:"unsupported"}}), true);
  assert.equal(validOfficeFields({name:"notes.md", body:"Ordinary Markdown", editable:true}), true);
  assert.match(noticeReason({kind:"failed",code:"office-protected"},false), /password-protected/);
  assert.match(noticeReason({kind:"unsupported",code:"office-legacy"},true), /另存为/);
});

test("PDF pager bounds every turn and only adopts an atomic matching page snapshot", () => {
  assert.equal(pageTarget(1, 2, -1), null);
  assert.equal(pageTarget(1, 2, 1), 2);
  assert.equal(pageTarget(2, 2, 1), null);
  assert.equal(pageTarget(2, 2, -1), 1);
  const image = `image-${"0".repeat(64)}.png`;
  const snapshot = {page:2, status:"ok", pageCount:2, revision:7, image, width:600, height:700, imageWidth:600, imageHeight:700};
  const command = {revision:7, page:2};
  assert.deepEqual(parsePageReply(snapshot,command,2), {page:2,image,width:600,height:700,imageWidth:600,imageHeight:700});
  assert.equal(parsePageReply({...snapshot,revision:6},command,2), null);
  for (const override of [{page:1}, {pageCount:3}, {image:"../source.pdf"}, {imageWidth:700}, {status:"failed"}])
    assert.equal(parsePageReply({...snapshot,...override},command,2), "failed");
});

test("native media request accepts only allowlisted, bounded staging assets", () => {
  const audio = {kind:"audio",asset:"media.flac",durationMs:3480,width:0,height:0};
  const video = {kind:"video",asset:"media.mov",durationMs:3480,width:1920,height:1080};
  assert.equal(isPlayback(audio,16000), true);
  assert.equal(isPlayback(video,mediaByteLimit), true);
  for (const asset of ["../media.flac", "https://example.invalid/media.flac", "media.flac:ads", "media.mp4"])
    assert.equal(isPlayback({...audio,asset},16000), false);
  assert.equal(isPlayback(video,mediaByteLimit + 1), false);
  assert.equal(isPlayback({...video,width:3840,height:2160},16000), true);
  assert.equal(isPlayback({...video,width:3840,height:2160,cover:true},16000), true);
  assert.equal(isPlayback({...video,cover:"../cover.jpg"},16000), false);
  assert.equal(isPlayback({...audio,cover:true},16000), false);
  assert.equal(isPlayback({...video,width:4096,height:2160},16000), true);
  assert.equal(isPlayback({...video,width:4096,height:2198},16000), false);
  assert.equal(isPlayback({...audio,durationMs:0},16000), false);
});

test("playback controls seek without progress fighting the drag, and retain level across mute", () => {
  let state = transport(100);
  assert.equal(state.playing, false);
  const send = (event) => state = control(state, event);
  assert.equal(send({type:"toggle"}).playing, true);
  send({type:"progress",value:12});
  send({type:"scrub",value:60.8});
  assert.equal(send({type:"progress",value:13}).scrubbing, 60.8);
  assert.equal(send({type:"seek",value:60.8}).time, 60.8);
  assert.equal(state.scrubbing, null);
  assert.equal(send({type:"mute"}).muted, true);
  assert.equal(state.volume, 0.75);
  assert.equal(send({type:"volume",value:0.25}).muted, false);
  assert.equal(send({type:"toggle"}).playing, false);
  assert.equal(send({type:"seek",value:700}).time, 100);
  assert.equal(send({type:"ended"}).playing, false);
  assert.equal(send({type:"toggle"}).time, 0);
  assert.equal(state.playing, true);
  assert.equal(state.volume, 0.25);
  assert.equal(mediaTime(3661.9), "1:01:01");
});

test("preparation observes atomic publication, cancellation and host cleanup", {timeout:1000}, async () => {
  const directory = await mkdtemp(join(tmpdir(), "preview-preparation-test-"));
  const request = join(directory,"request.previewreq"), cancelled = join(directory,"cancelled");
  const temp = join(directory,"request.tmp");
  try {
    await writeFile(join(directory,"preparing"), "");
    await writeFile(request, "");
    const published = waitForRequest(request, () => true);
    await writeFile(temp, '{"notice":{"kind":"failed"}}');
    await rename(temp, request);
    assert.ok((await published).size > 0);

    await writeFile(request, "");
    const stopped = waitForRequest(request, () => true);
    await sleep(25);
    await writeFile(cancelled, "");
    assert.equal(await stopped, null);

    await unlink(cancelled);
    const removed = waitForRequest(request, () => true);
    await sleep(25);
    await unlink(request);
    assert.equal(await removed, null);
  } finally {
    await rm(directory, {recursive:true,force:true});
  }
});

test("linked-file read-only reasons are distinct from blocking notices and localized", () => {
  assert.equal(isReadOnlyReason("directory-link"), true);
  for (const value of ["constructor", "cloud-only", true, {kind:"directory-link"}])
    assert.equal(isReadOnlyReason(value), false);
  assert.equal(readOnlyLabel("directory-link", false), "Opened through a directory link or junction; read-only preview.");
  assert.equal(readOnlyLabel("directory-link", true), "此文件通过目录联接或符号链接打开，当前仅支持只读预览。");
});

test("notices accept only known kinds and localize unknown codes by kind", () => {
  for (const kind of ["unsupported", "limit", "failed"]) assert.equal(isNotice({kind}), true);
  assert.equal(isNotice({kind:"open"}), false);
  assert.equal(isNotice({kind:"failed", code:{}}), false);
  assert.equal(noticeReason({kind:"failed", code:"invalid-image"}, true), "无法解码此图片。");
  assert.equal(noticeReason({kind:"limit", code:"cloud-only"}, false), "Download this cloud file before previewing it.");
  assert.equal(noticeReason({kind:"limit", code:"constructor"}, false), noticeReason({kind:"limit"}, false));
  assert.deepEqual(previewWindowSize({notice:true}), {width:420,height:200});
  assert.deepEqual(previewWindowSize({notice:true}, {width:360,height:240}), {width:270,height:180});
});

test("the atlas is sanitized in full and cannot mix paged source with its visual", async () => {
  const hooks = registerHooks({resolve(specifier, context, next) {
    return next(specifier.startsWith("./") && !/\.[a-z]+$/.test(specifier) ? specifier + ".ts" : specifier, context);
  }});
  const dir = await mkdtemp(join(tmpdir(), "atlas-"));
  try {
    const {previewPayload} = await import("./preview-payload.ts");
    const {inertSvg} = await import("./visual-source.ts");
    assert.ok(inertSvg("<svg>" + "<g/>".repeat(32767) + "</svg>"));
    assert.equal(inertSvg("<svg>" + "<g/>".repeat(32768) + "</svg>"),undefined);
    assert.equal(inertSvg("<svg>" + "<g>".repeat(48) + "</g>".repeat(48) + "</svg>"),undefined);
    // The regression needs a large valid SVG, not the full Windows fixture dataset.
    const pathMarkup = '<path d="M10 20 q28 -23 47 12 t29 30 l-35 13 z" fill="#eee" stroke="#444" stroke-width="1.25"/>';
    const atlas = '<svg xmlns="http://www.w3.org/2000/svg" width="960" height="600">' +
      ('<g opacity="0.8">' + pathMarkup.repeat(101) + '</g>').repeat(20) + '</svg>';
    assert.ok(Buffer.byteLength(atlas) > 160 * 1024);
    await writeFile(join(dir,"source.txt"),atlas);
    const data = {name:"atlas.svg",size:Buffer.byteLength(atlas),body:"",visualSource:{kind:"svg",staged:true}};
    const request = join(dir,"request.previewreq");
    const item = await previewPayload({...data},request);
    assert.equal(item.body,atlas);
    assert.ok(item.svgPreview.src.startsWith("data:image/svg+xml,"));
    assert.equal(item.editable,false);
    await assert.rejects(previewPayload({...data,textPaging:{}},request));
    await writeFile(join(dir,"source.txt"),atlas.replace("</svg>", "<script/></svg>"));
    assert.equal((await previewPayload({...data},request)).svgPreview,undefined);
  } finally { hooks.deregister(); await rm(dir,{recursive:true,force:true}); }
});
