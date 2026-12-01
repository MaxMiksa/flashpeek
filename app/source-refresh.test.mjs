import assert from "node:assert/strict";
import {mkdtemp, rename, rm, writeFile} from "node:fs/promises";
import {tmpdir} from "node:os";
import {join} from "node:path";
import {test} from "node:test";
import {notifyRequestChange} from "./request-files.ts";
import {allowSourceReload, sourceChangeReply, sourceRefreshAction, watchSourceChange} from "./source-refresh.ts";

const modified = {revision:1,status:"changed"}, missing = {revision:2,status:"unavailable"};
const clean = {value:"old",saved:"old",status:"saved"};
const dirty = {value:"my draft",saved:"old",status:"dirty"};

test("clean and read-only snapshots automatically reload once per external revision", () => {
  for (const draft of [undefined,clean]) {
    assert.equal(sourceRefreshAction(modified,draft,0),"reload");
    assert.equal(allowSourceReload(draft,draft,draft?.value,false),true);
    assert.equal(sourceRefreshAction(modified,draft,1),"wait");
    assert.equal(sourceRefreshAction({revision:3,status:"changed"},draft,1),"reload");
  }
});

test("drafts block automatic reload and require the exact explicitly discarded snapshot", () => {
  assert.equal(sourceRefreshAction(modified,dirty,0),"protect");
  assert.equal(allowSourceReload(dirty,dirty,dirty.value,false),false);
  assert.equal(allowSourceReload(dirty,dirty,dirty.value,true),false);
  const conflict = {...dirty,status:"conflict"};
  assert.equal(allowSourceReload(conflict,conflict,conflict.value,true),true);
  assert.equal(allowSourceReload({...conflict},conflict,conflict.value,true),false);
  assert.equal(allowSourceReload(conflict,conflict,"older draft",true),false);
  assert.equal(allowSourceReload(clean,clean,"older saved text",false),false);
  const pending = {...conflict,pending:true};
  assert.equal(sourceRefreshAction(modified,pending,0),"wait");
  assert.equal(allowSourceReload(pending,pending,pending.value,true),false);
});

test("unavailable files retain the last view or protect the draft, then recover on a new revision", () => {
  assert.equal(sourceRefreshAction(missing,clean,0),"unavailable");
  assert.equal(sourceRefreshAction(missing,dirty,0),"protect");
  assert.equal(sourceRefreshAction({revision:3,status:"changed"},clean,2),"reload");
  for (const bad of [null, {}, {revision:0,status:"changed"}, {revision:"1",status:"changed"}, {revision:4,status:"ready"}])
    assert.equal(sourceChangeReply(bad),undefined);
});

test("staged notices wake the observer; stale notices and closed sessions are ignored", {timeout:3000}, async () => {
  const dir = await mkdtemp(join(tmpdir(),"flashpeek-source-change-"));
  const result = join(dir,"source-change-result.json"), temporary = join(dir,"source-change-result.tmp");
  const deliver = async value => {
    await writeFile(temporary,JSON.stringify(value));
    await rename(temporary,result);
  };
  const seen = [];
  let hint;
  const watch = watchSourceChange(join(dir,"request.previewreq"), change => {
    if (change) { seen.push(change); hint?.(); }
  });
  try {
    const next = new Promise(resolve => { hint = resolve; });
    await deliver(missing);
    notifyRequestChange();
    await next;
    await deliver(modified);
    await watch.check();
    assert.deepEqual(seen,[missing]);
    await deliver({revision:3,status:"changed"});
    await watch.check();
    watch.close();
    await deliver({revision:4,status:"unavailable"});
    await watch.check();
    assert.deepEqual(seen,[missing,{revision:3,status:"changed"}]);
  } finally {
    watch.close();
    await rm(dir,{recursive:true,force:true});
  }
});
