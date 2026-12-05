import assert from "node:assert/strict";
import {mkdtemp, readFile, rename, rm, writeFile} from "node:fs/promises";
import {tmpdir} from "node:os";
import {join} from "node:path";
import {setTimeout as sleep} from "node:timers/promises";
import {test} from "node:test";
import {validConfig} from "./config-syntax.mjs";
import {readOnlyFrom, readOnlyLabel} from "./preview-notice.ts";
import {isOverview, isVisualSource, parseArchiveReply, parseFolderPage, validFolderPages} from "./preview-content.ts";
import {canReloadDraft, catalogMatches, configExtension, createNavigationIntent, cycleMatch, explorerSelectionFrom, findMatches, hasUnsavedDraft,
  isNavigable, isNewVersion, launchMonitor, matchesExplorerReplacement, navigationKeys, parseDelimited, replacementReply} from "./preview-interaction.ts";
import {requestOperation} from "./request-files.ts";
import {inertSvg} from "./visual-source.ts";
import {entryImageSize, entryText} from "./staged-entry.ts";

test("structured edits use the real config suffix or normalized hint, irrespective of request namespace", () => {
  for (const [file, hint, broken, valid] of [
    ["settings.JSON", "txt", '{ "x": }', '{"x":1}'],
    ["settings.jsonc", "text", "{ /* */", "{ /* */ }"],
    ["settings.yaml", "txt", "x: [", "x: [1]"],
    ["settings.toml", "txt", "x = [", "x = [1]"],
    ["unknown", ".INI", "[broken", "[test]\nx=1"],
  ]) {
    assert.equal(validConfig(configExtension(file, hint), broken), false);
    assert.equal(validConfig(configExtension(file, hint), valid), true);
  }
});

test("read-only flags fail closed, including newer unknown reasons", () => {
  assert.equal(readOnlyFrom({readOnly:{readOnlyReason:"hard-link"}}), "hard-link");
  assert.equal(readOnlyFrom({readOnlyReason:"directory-link"}), "directory-link");
  assert.equal(readOnlyFrom({readOnly:{readOnlyReason:"future"}}), "unknown");
  assert.equal(readOnlyFrom({encoding:"gb18030"}), "non-utf8");
  assert.match(readOnlyLabel("non-utf8", true, "gb18030"), /GB18030/);
  assert.equal(readOnlyFrom({encoding:"utf-8",truncated:true}), "truncated");
  assert.equal(readOnlyFrom({encoding:"utf-8"}), undefined);
});

test("cold monitor hints resolve physical pixels on a negative-origin HiDPI screen", () => {
  const make = (x, w, h, scaleFactor) => ({bounds:{origin:{x,y:0},size:{width:w,height:h}},
    visibleBounds:{origin:{x,y:0},size:{width:w,height:h - 32}},scaleFactor});
  const primary = make(0, 1920, 1080, 1), secondary = make(-1280, 1280, 720, 1.5);
  const hint = JSON.stringify({bounds:[-1920,0,0,1080],workArea:[-1920,0,0,1032]});
  assert.deepEqual(launchMonitor(hint, [primary, secondary]), {display:secondary,work:secondary.visibleBounds});
  assert.equal(launchMonitor("{}", [primary]), undefined);
});

test("delimited preview handles multiline cells, escaped quotes, separators and ragged rows", () => {
  assert.deepEqual(parseDelimited('A,B\r\n"a,b","one\n""two"""\r\n3,\r\n', ","), {
    headers:["A","B"], rows:[["a,b",'one\n"two"'],["3",""]],
  });
  assert.deepEqual(parseDelimited("a\tb\n1\t2\t3", "\t"), {headers:["a","b",""],rows:[["1","2","3"]]});
  assert.equal(parseDelimited('a,b\n"broken', ","), null);
});

test("literal matching preserves UTF-16 offsets and navigation wraps", () => {
  assert.deepEqual(findMatches("🙂İ.a .A", ".a"), [{start:3,end:5},{start:6,end:8}]);
  assert.equal(cycleMatch(0, 2, -1), 1);
  const catalog = catalogMatches(["one.one", "...", "ONE"], x => x, "one");
  assert.equal(catalog.count, 3);
  assert.deepEqual([0,1,2,3].map(i => catalog.row(i)), [0,0,2,-1]);
});

test("folder and archive replies allow only bounded rows and staged archive basenames", () => {
  const row = {name:"Cloud folder",directory:true,encrypted:false,size:120,packed:0,modified:1,cloud:true,partial:true};
  const overview = {kind:"folder",total:500,files:0,folders:500,bytes:0,packedBytes:0,skipped:0,
    truncated:true,timedOut:false,listLimited:true,compression:null,entries:Array(500).fill(row)};
  assert.equal(isOverview(overview), true);
  assert.equal(validFolderPages({count:2,total:501}, overview), true);
  assert.deepEqual(parseFolderPage([row], {count:2,total:501}, 2), [row]);
  assert.equal(parseFolderPage([{...row, name:"../x"}], {count:2,total:501}, 2), null);
  assert.equal(parseArchiveReply({revision:2,status:"ok",name:"example.txt",asset:"../example.txt",size:2},2), "failed");
  const reply = {status:"ok",revision:2,name:"notes.txt",asset:"archive-item-" + "f".repeat(32) + ".txt",size:2};
  assert.deepEqual(parseArchiveReply(reply,2), {name:reply.name,asset:reply.asset,size:2});
  assert.equal(parseArchiveReply({revision:3,status:"failed"},2), null);
});

test("archive subpreviews keep executable bytes inert and reject excessive image dimensions", () => {
  assert.equal(entryText("test.cmd", Buffer.from("@echo off\r\n")), "@echo off\n");
  assert.equal(entryText("test.exe", Buffer.from("@echo off\r\n")), undefined);
  assert.equal(entryText("test.txt", Uint8Array.of(0xff, 0)), undefined);
  const gif = Buffer.concat([Buffer.from("GIF89a"), Buffer.from([16,0,16,0])]);
  assert.deepEqual(entryImageSize(gif, "gif"), {width:16,height:16});
  gif.writeUInt16LE(8192, 6);
  assert.equal(entryImageSize(gif, "gif"), undefined);
});

test("native visual sources must stay inside staging, and SVG accepts only inert markup", () => {
  assert.equal(isVisualSource({kind:"gif",asset:"visual.gif",width:20,height:20},false,true), true);
  assert.equal(isVisualSource({kind:"gif",asset:"../visual.gif",width:20,height:20},false,true), false);
  assert.match(inertSvg('<svg viewBox="0 0 2000 1000"><rect width="10" height="10" fill="#555"/></svg>').src, /^data:image\/svg\+xml,/);
  for (const fragment of ['<script/>','<image href="file:///c:/secret"/>','<foreignObject/>',
    '<path fill="url(https://example.com)"/>','<rect onclick="alert(1)"/>','<g style="fill:red"/>','<!DOCTYPE svg>'])
    assert.equal(inertSvg('<svg>' + fragment + '</svg>'), undefined, fragment);
});

test("update availability follows semantic version precedence", () => {
  assert.equal(isNewVersion("1.0.0", "1.0.0-rc.9"), true);
  assert.equal(isNewVersion("1.0.0-rc.10", "1.0.0-rc.9"), true);
  assert.equal(isNewVersion("1.0.0+different", "1.0.0"), false);
  assert.equal(isNewVersion("0.9.9", "1.0.0"), false);
});

test("adjacent-file bindings yield to editing, search, PDF paging and zoomed images", () => {
  const idle = {editing:false,input:false,pdf:false,zoomed:false};
  const both = {previous:true,next:true};
  assert.equal(isNavigable({previous:true,next:"true"}), false);
  assert.deepEqual(navigationKeys(undefined, idle), {});
  assert.deepEqual(navigationKeys({previous:false,next:true}, idle), {"alt+right":"next",right:"next"});
  for (const mode of ["editing", "input"]) assert.deepEqual(navigationKeys(both, {...idle,[mode]:true}), {});
  for (const mode of ["pdf", "slides", "zoomed"]) assert.deepEqual(navigationKeys(both, {...idle,[mode]:true}),
    {"alt+left":"previous","alt+right":"next"});
});

test("switching never discards a draft and reload only replaces the confirmed conflict draft", () => {
  const edit = {value:"draft",saved:"old",status:"conflict"};
  assert.equal(hasUnsavedDraft(edit), true);
  assert.equal(hasUnsavedDraft({value:"old",saved:"old",pending:Promise.resolve()}), true);
  assert.equal(hasUnsavedDraft({value:"old",saved:"old"}), false);
  assert.equal(canReloadDraft(edit, "draft"), true);
  assert.equal(canReloadDraft({...edit,value:"newer draft"}, "draft"), false);
  assert.equal(canReloadDraft({...edit,pending:true}, "draft"), false);
  assert.equal(canReloadDraft({...edit,status:"saved"}, "draft"), false);
});

test("busy and unpainted previews merge presses across formats, and a draft cancels the pending target", () => {
  const files = ["A.txt", "B.png", "C.pdf", "D.md", "E.log"];
  const pending = createNavigationIntent();
  let position = 0, busy = false, painted = false, edit;
  const take = () => pending.take({previous:position > 0,next:position < files.length - 1},
    busy || !painted, hasUnsavedDraft(edit));
  pending.press("next");
  assert.equal(take(), undefined, "not yet painted");
  painted = true;
  assert.equal(take(), "next", "start preparing B.png");
  busy = true;
  for (const key of ["next", "next", "previous", "next"]) pending.press(key);
  assert.equal(take(), undefined, "never start another operation while preparing");
  position = 1; busy = false; painted = false;
  assert.equal(take(), undefined, "wait for the successor to paint");
  painted = true;
  for (let direction; (direction = take());) position += direction === "next" ? 1 : -1;
  assert.equal(files[position], "D.md", "land at the net target rather than just one adjacent file");

  busy = true;
  pending.press("next");
  pending.press("previous");
  busy = false;
  assert.equal(take(), undefined, "opposite pending presses cancel");
  busy = true;
  pending.press("next");
  edit = {value:"keep this", saved:"original"};
  assert.equal(take(), undefined);
  busy = false;
  assert.equal(take(), undefined, "a dirty successor vetoes navigation");
  assert.equal(files[position], "D.md");
  assert.equal(edit.value, "keep this");
  edit.saved = edit.value;
  assert.equal(take(), undefined, "saving does not replay a vetoed target");
});

test("Explorer position is bounded, private to Windows requests, and cannot change scope on handoff", () => {
  const id = "a1234567-1234-1234-1234-123456789abc/request.previewreq";
  const explorer = "C:/data/requests/windows/v2/sessions/" + id;
  const middle = {position:2,count:3}, first = {...middle,position:1}, last = {...middle,position:3};
  assert.deepEqual(explorerSelectionFrom(middle, explorer.replaceAll("/", "\\"), false), middle);
  assert.equal(explorerSelectionFrom(undefined, explorer, false), undefined);
  assert.equal(explorerSelectionFrom(middle, "C:/data/requests/cli/v2/sessions/" + id, false), undefined);
  assert.equal(explorerSelectionFrom(middle, "C:/data/requests/" + id, false), undefined);
  assert.equal(explorerSelectionFrom(middle, explorer, true), undefined);
  for (const invalid of [null, {...middle,paths:[]}, {...middle,position:0}, {...middle,position:1.5},
      {...middle,position:4}, {position:1,count:1}, {...middle,count:4097}]) {
    assert.throws(() => explorerSelectionFrom(invalid, explorer, false), /Invalid Explorer selection/);
  }
  for (const [from, next, dir] of [[middle,last,"next"],[last,first,"next"],[first,last,"previous"],[middle,middle,undefined]]) {
    assert.equal(matchesExplorerReplacement(from, next, dir), true);
  }
  assert.equal(matchesExplorerReplacement(middle, first, "next"), false);
  assert.equal(matchesExplorerReplacement(middle, {...last,count:4}, "next"), false);
  assert.equal(matchesExplorerReplacement(middle, undefined, "next"), false);
  assert.equal(matchesExplorerReplacement(undefined, middle, "next"), false);
  assert.equal(matchesExplorerReplacement(undefined, undefined, "next"), true);
});

test("Explorer skips land exactly the reported distance in the requested direction", () => {
  const selected = position => ({position,count:5});
  const from = selected(4), next = selected(1);
  assert.equal(matchesExplorerReplacement(from, next, "next", 2), true);
  assert.equal(matchesExplorerReplacement(selected(2), selected(5), "previous", 2), true);
  assert.equal(matchesExplorerReplacement(from, next, "next"), false);
  assert.equal(matchesExplorerReplacement(from, next, "previous", 2), false);
  assert.equal(matchesExplorerReplacement(from, next, "next", 3), false);
  assert.equal(matchesExplorerReplacement(from, {...next,count:6}, "next", 2), false);
  assert.equal(matchesExplorerReplacement(from, from, "next", 5), false);
  assert.equal(matchesExplorerReplacement(from, from, undefined, 2), false);
  assert.equal(matchesExplorerReplacement(from, undefined, "next", 2), false);
  assert.equal(matchesExplorerReplacement(undefined, undefined, "next", 2), false);
});

test("only a successful Explorer navigation reply can carry an explicit skip", () => {
  const request = "a1234567-1234-1234-1234-123456789abc";
  const ok = {revision:1,status:"ok",request};
  assert.deepEqual(replacementReply(ok, 1, 5), {request});
  assert.deepEqual(replacementReply({...ok,steps:2}, 1, 5), {request,steps:2});
  assert.deepEqual(replacementReply({...ok,steps:4095}, 1, 4096), {request,steps:4095});
  assert.equal(replacementReply({...ok,steps:4096}, 1, 4096), "failed");
  assert.equal(replacementReply({...ok,steps:2}, 1, 2), "failed");
  assert.equal(replacementReply({...ok,steps:2}, 1), "failed"); // reload and non-Explorer navigation
  assert.equal(replacementReply({...ok,steps:2}, 2, 5), null); // stale revision
  assert.equal(replacementReply({...ok,steps:2,request:"../" + request}, 1, 5), "failed");
  for (const steps of [null,"2",true,0,1,-2,2.5,5,7]) {
    assert.equal(replacementReply({...ok,steps}, 1, 5), "failed");
  }
  for (const status of ["unavailable","failed"]) {
    assert.equal(replacementReply({...ok,status,steps:2}, 1, 5), "failed");
  }
});

test("navigate and reload publish atomic commands and only accept matching sibling UUIDs", {timeout:3000}, async () => {
  const dir = await mkdtemp(join(tmpdir(), "preview-replacement-"));
  const request = join(dir, "request.previewreq"), id = "a1234567-1234-1234-1234-123456789abc";
  try {
    for (const [operation, command] of [["navigate", {revision:1,direction:"next"}], ["reload", {revision:2}]]) {
      const revision = command.revision;
      const result = join(dir, operation + "-result.json"), temp = result + ".tmp";
      const parse = reply => replacementReply(reply, revision);
      await writeFile(result, JSON.stringify({revision:revision - 1,status:"ok",request:id}));
      assert.equal(parse({revision:revision - 1,status:"ok",request:id}), null);
      assert.equal(parse({revision,status:"ok",request:"../" + id}), "failed");
      assert.equal(parse({revision,status:"unavailable"}), "unavailable");
      const host = async () => {
        let payload;
        for (let i = 0; i < 100 && payload === undefined; i++) {
          payload = await readFile(join(dir, operation + ".json"), "utf8").catch(error => {
            if (error.code !== "ENOENT") throw error;
          });
          if (payload === undefined) await sleep(10);
        }
        assert.notEqual(payload, undefined, "host observed the atomic command");
        assert.deepEqual(JSON.parse(payload), command);
        await writeFile(temp, JSON.stringify({revision,status:"ok",request:id}));
        await rename(temp, result);
      };
      const [reply] = await Promise.all([requestOperation(request, operation, command, parse, () => true), host()]);
      assert.deepEqual(reply, {request:id});
    }
  } finally { await rm(dir, {recursive:true,force:true}); }
});

test("video arrows seek five seconds without selecting a neighbor", async () => {
  const {videoSeekTarget} = await import("./preview-interaction.ts");
  const keys = navigationKeys({previous:true,next:true},{video:true});
  assert.equal(keys.left,undefined);
  assert.equal(keys.right,undefined);
  assert.deepEqual([videoSeekTarget(8,20,-1),videoSeekTarget(8,20,1),
    videoSeekTarget(1,20,-1),videoSeekTarget(18,20,1)],[3,13,0,20]);
});
