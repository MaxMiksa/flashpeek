import assert from "node:assert/strict";
import { test } from "node:test";
import { isSqlitePreview, isSqliteTable, sqliteCellLabel } from "./sqlite-preview.ts";
import { partOffer } from "./session-parts.ts";

const first = {columns:[{name:"payload", type:"BLOB"}], rows:[[0],[1048576],[null],["9007199254740993"]],
  rowsLimited:false, columnsLimited:false};

test("SQLite table snapshots reject data outside the read-only preview limits", () => {
  assert.ok(isSqlitePreview({tables:["Alpha","Beta"], tablesLimited:false, first}));
  assert.ok(isSqlitePreview({tables:[], tablesLimited:false, first:null}));
  assert.equal(isSqlitePreview({tables:[], tablesLimited:false, first}), false);
  assert.equal(isSqlitePreview({tables:["α".repeat(121)], tablesLimited:false, first}), false);
  for (const rows of [Array.from({length:201}, () => [null]), [[true]], [[-1]], [[0.5]], [[]],
    [["x".repeat(97)]], [[{url:"file:///not-rendered"}]]]) {
    assert.equal(isSqliteTable({...first,rows}), false);
  }
  assert.equal(isSqliteTable({...first,columns:Array(17).fill(first.columns[0])}), false);
  assert.equal(sqliteCellLabel(1048576,false), "BLOB · 1,048,576 bytes");
  assert.equal(sqliteCellLabel(0,true), "BLOB · 0 字节");
  assert.equal(sqliteCellLabel(null,false), "NULL");
  assert.equal(sqliteCellLabel("a\n\u202eb\u0000.gif",false), "a��b�.gif");
  assert.equal(sqliteCellLabel(first.rows[3][0],false), "9007199254740993");
});

test("SQLite table switching is scoped to the agreed request and operation kind", () => {
  const session = "0c04de76-3fd6-4974-bd84-c3a44b49ddc2";
  const request = `requests/${session}/request.previewreq`;
  const offer = {version:1,session,generation:1,kind:"sqlite"};
  assert.deepEqual(partOffer(offer,request,"sqlite"),offer);
  assert.equal(partOffer(offer,request,"office"),undefined);
  assert.equal(partOffer(offer,"requests/another/request.previewreq","sqlite"),undefined);
});
