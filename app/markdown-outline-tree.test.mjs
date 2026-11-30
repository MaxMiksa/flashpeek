import assert from "node:assert/strict";
import test from "node:test";
import { buildMarkdownOutline, continuingGuideDepths, visibleOutlineRows } from "./markdown-outline-tree.ts";

test("the outline connects real parents across skipped levels and folds only their descendants", () => {
  const rows = buildMarkdownOutline([3,5,6,4,6,2,4].map((level,index) => ({level,section:index*3,label:"Repeated"})));
  assert.deepEqual(rows.map(row => row.depth), [0,1,2,1,2,0,1]);
  assert.deepEqual(rows.map(row => row.parent?.section), [undefined,0,3,0,9,undefined,15]);
  assert.deepEqual(rows.map(row => row.hasChildren), [true,true,false,true,false,true,false]);
  assert.deepEqual(rows.map(row => row.lastSibling), [true,false,true,true,true,true,true]);
  assert.deepEqual(continuingGuideDepths(rows[2]), [0]);
  assert.deepEqual(continuingGuideDepths(rows[4]), []);
  const sections = (collapsed) => visibleOutlineRows(rows,new Set(collapsed)).map(row => row.section);
  assert.deepEqual(sections([3]), [0,3,9,12,15,18]);
  assert.deepEqual(sections([0,3]), [0,15,18]);
  assert.deepEqual(sections([]), [0,3,6,9,12,15,18]);
});
