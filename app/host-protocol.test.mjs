import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { mkdir, mkdtemp, readFile, rename, rm, writeFile } from "node:fs/promises";
import { registerHooks } from "node:module";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { setTimeout as delay } from "node:timers/promises";
import { parseArchivePage } from "./preview-content.ts";
import { activateSessionParts, requestSessionPart } from "./session-parts.ts";
import { isSqliteTable } from "./sqlite-preview.ts";

// Resolve the viewer's NSH-style relative imports under Node.
const hook = registerHooks({resolve(id, context, next) {
  return next(id.startsWith("./") && !/\.[a-z]+$/.test(id) ? id + ".ts" : id, context);
}});
const { previewPayload } = await import("./preview-payload.ts");
hook.deregister();

const table = {columns:[{name:"label",type:"TEXT"}], rows:[["first"]], columnsLimited:false, rowsLimited:false};
const sqlite = {tables:["Alpha","Beta"], tablesLimited:false, first:table};
const row = n => ({name:n + ".txt",directory:false,encrypted:false,size:0,packed:0,modified:0});
const overview = {kind:"zip", files:501, folders:0, total:501, bytes:0, packedBytes:0, compression:null,
  truncated:false, timedOut:false, listLimited:true, skipped:0, entries:Array.from({length:500}, (_, n) => row(n))};

// The peer knows only the documented wire format; it has no viewer state or original path.
async function servePart(dir, session, operation, index, value) {
  const stem = join(dir, "part-" + operation), deadline = Date.now() + 3000;
  let command;
  for (;;) {
    try { command = JSON.parse(await readFile(stem + ".json", "utf8")); break; }
    catch (error) { if (error.code !== "ENOENT" || Date.now() >= deadline) throw error; }
    await delay(10);
  }
  assert.deepEqual(command, {session, generation:1, operation, revision:1, index});
  await writeFile(stem + "-result.tmp", JSON.stringify({...command, status:"ok", value}));
  await rename(stem + "-result.tmp", stem + "-result.json");
}

for (const [entry, namespace] of [["Explorer","windows/v2/sessions"], ["CLI","cli/v2/sessions"], ["external host",""]]) {
  test(entry + ": Graphviz always uses inert DOT source and a locally computed summary", async () => {
    const request = join("requests",namespace,randomUUID(),"request.previewreq");
    const body = 'strict digraph { "A" -> B [URL="https://invalid.example"] }';
    for (const name of ["plan.DOT","plan.gv"]) {
      const payload = {name,body,size:body.length,ext:"md"};
      const item = await previewPayload(payload,request);
      assert.equal(item.editable,false);
      assert.equal(item.saveMode,undefined);
      assert.equal(item.ext,"dot");
      assert.deepEqual(item.graphviz.summary.relations,["A → B"]);
      for (const extra of [{editable:true},{saveMode:"manual"},{graphviz:{}},{visualSource:{kind:"svg"}}])
        await assert.rejects(previewPayload({...payload,...extra},request), /Invalid request/);
      for (const extra of [{truncated:true},{size:65537},{body:"x".repeat(70000)}]) {
        const limited = await previewPayload({...payload,...extra},request);
        assert.deepEqual(limited.graphviz.summary,{ok:false,reason:"limit"});
        assert.ok(limited.body.length <= 4096 && !limited.editable);
      }
      const invalid = await previewPayload({...payload,body:"not DOT"},request);
      assert.deepEqual(invalid.graphviz.summary,{ok:false,reason:"syntax"});
      assert.equal(invalid.body,"not DOT");
      assert.equal((await previewPayload({...payload,body:"\u0000"},request)).notice.code,"invalid-text");
    }
  });
  test(entry + ": selection scope, reload and save authority are independent", async () => {
    const request = join("requests", namespace, randomUUID(), "request.previewreq");
    const selection = {position:2,count:2};
    const text = {name:"draft.txt", size:5, body:"draft", explorerSelection:selection};
    const item = await previewPayload(text, request);
    assert.deepEqual(item.explorerSelection, entry === "Explorer" ? selection : undefined);
    assert.deepEqual(item.navigable, entry === "Explorer" ? {previous:true,next:true} : undefined);
    assert.equal(item.sourceChanges, undefined);
    await assert.rejects(previewPayload({...text,sourceChanges:true}, request), /Invalid request/);
    const live = {...text,sourceChanges:true,reloadable:true};
    assert.equal((await previewPayload(live, request)).editable, false);
    assert.equal((await previewPayload({...live,editable:true}, request)).editable, true);
    const linked = await previewPayload({...live,saveMode:"manual",readOnlyReason:"directory-link"}, request);
    assert.equal(linked.sourceChanges, true);
    assert.equal(linked.editable, false);
    assert.equal(linked.saveMode, undefined);
  });

  test(entry + ": SQLite and archive pages use bounded, read-only session mailboxes", async t => {
    const root = await mkdtemp(join(tmpdir(), "flashpeek-protocol-"));
    t.after(async () => { activateSessionParts(); await rm(root, {recursive:true,force:true}); });
    for (const [kind, payload, operation, index, value] of [
      ["sqlite", {name:"data.db",sqlite}, "sqlite-table", 1, {...table,rows:[["second"]]}],
      ["archive", {name:"data.zip",overview}, "archive-page", 2, {entries:[row(500)],more:false}],
    ]) {
      const session = randomUUID(), dir = join(root, "requests", namespace, session);
      const request = join(dir, "request.previewreq"), offer = {version:1,session,generation:1,kind};
      await mkdir(dir, {recursive:true});
      const snapshot = {...payload,size:4096,reloadable:true,sourceChanges:true};
      await writeFile(request, JSON.stringify({...snapshot,sessionParts:offer}));
      const item = await previewPayload(JSON.parse(await readFile(request, "utf8")), request);
      assert.equal(item.editable, false);
      assert.equal(item.sourceChanges, true);
      assert.deepEqual(item.sessionParts, offer);
      activateSessionParts(request, item.sessionParts);
      const [part] = await Promise.all([requestSessionPart(request, operation, index),
        servePart(dir, session, operation, index, value)]);
      assert.deepEqual(part, value);
      if (kind === "sqlite") {
        assert.ok(isSqliteTable(part));
        for (const overrides of [{editable:true}, {saveMode:"manual"}])
          await assert.rejects(previewPayload({...snapshot,sessionParts:offer,...overrides}, request), /Invalid request/);
        for (const sessionParts of [undefined, {...offer,session:randomUUID()}])
          await assert.rejects(previewPayload({...snapshot,sessionParts}, request), /Missing SQLite table session/);
        const limited = {...sqlite,tables:["Alpha"],tablesLimited:true};
        assert.deepEqual((await previewPayload({...snapshot,sqlite:limited}, request)).sqlite, limited);
      } else {
        assert.deepEqual(parseArchivePage(part, overview, index, false), value);
        assert.equal(parseArchivePage({...part,entries:[{...row(500),extractable:true}]}, overview, index, false), null);
        for (const sessionParts of [undefined, {...offer,session:randomUUID()}]) {
          const legacy = await previewPayload({...snapshot,sessionParts}, request);
          assert.equal(legacy.sessionParts, undefined);
          assert.equal(legacy.overview.entries.length, 500);
        }
      }
    }
  });
}
