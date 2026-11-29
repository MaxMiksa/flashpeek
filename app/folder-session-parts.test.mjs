import assert from "node:assert/strict";
import {test} from "node:test";
import {sessionFolderRows,sessionFolderIndex,sessionFolderStats} from "./folder-session-parts.ts";
import {slideFolderWindow,folderWindowRows} from "./folder-page-window.ts";

const row = name => ({name,directory:false,encrypted:false,size:1,packed:0,modified:0});
const first = {kind:"folder",files:1,folders:0,total:1,bytes:1,packedBytes:0,compression:null,
  truncated:true,timedOut:false,listLimited:false,skipped:0,entries:[row("z-provisional")]};
const rows = (start,n) => Array.from({length:n},(_,i) => row("item-" + (start + i)));

test("negotiated listing replaces the prefix and uses exact lengths and absolute IDs for every sorted page", () => {
  const {paging,entries} = sessionFolderIndex(first,{total:5103,count:11,entries:rows(0,500)});
  let pages = [{number:1,items:entries}];
  for (let n = 2; n <= 11; n++) {
    const start = 500*(n-1);
    const items = sessionFolderRows(first,paging,n,rows(start,Math.min(500,5103-start)));
    pages = slideFolderWindow(pages,{number:n,items},5103,false);
    assert.equal(pages.length,2);
    for (const {row,index} of folderWindowRows(pages)) assert.equal(row.name,"item-" + index);
  }
  assert.equal(folderWindowRows(pages).at(-1).index,5102);
  assert.deepEqual(sessionFolderIndex(first,{total:0,count:0,entries:[]}).entries,[]);
  assert.equal(sessionFolderIndex(first,{total:1,count:1,entries:[row("only")]}).entries.length,1);
});

test("an invalid count, page length, name, selectable folder row or stats payload is rejected", () => {
  for (const v of [{total:2,count:2,entries:rows(0,2)},{total:501,count:2,entries:rows(0,32)},
    {total:-1,count:0,entries:[]},{total:1,count:1,entries:[row("../outside")]}])
    assert.throws(() => sessionFolderIndex(first,v));
  for (const v of [[],rows(0,2),[row("part/a")],[{...row("a"),extractable:true}]])
    assert.throws(() => sessionFolderRows(first,{count:2,total:501},2,v));
  assert.throws(() => sessionFolderRows(first,{count:1,total:2},2,[]));
  assert.throws(() => sessionFolderStats(first));
  assert.throws(() => sessionFolderStats({...first,entries:[],total:999}));
  assert.equal(sessionFolderStats({...first,entries:[]}).files,1);
});

test("ordinary sessions evict while paging, but still support whole-list search on demand", () => {
  const page = number => ({number,items:[]});
  let pages = [page(1)];
  for (let n=2;n<=4;n++) pages = slideFolderWindow(pages,page(n),2000,false);
  assert.deepEqual(pages.map(p=>p.number),[3,4]);
  for (let n=2;n>=1;n--) pages = slideFolderWindow(pages,page(n),2000,true);
  assert.deepEqual(pages.map(p=>p.number),[1,2,3,4]);
});
