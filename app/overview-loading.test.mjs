import assert from "node:assert/strict";
import { test } from "node:test";
import {folderWindowRows, slideFolderWindow} from "./folder-page-window.ts";
import {parseArchiveReply} from "./preview-content.ts";
import {archiveProbeLimit, archiveProbePlan, entryImageSize, entryText} from "./staged-entry.ts";

const page = n => ({number:n,items:[{name:"page-" + n}]});
test("large folder paging evicts and restores with absolute stable row IDs", () => {
  let pages = [page(1)];
  for (let n = 2; n <= 21; ++n) {
    pages = slideFolderWindow(pages, page(n), 10001);
    assert.deepEqual(folderWindowRows(pages).map(v => v.key), [String((n-2)*500), String((n-1)*500)]);
  }
  for (let n = 19; n >= 1; --n) {
    pages = slideFolderWindow(pages, page(n), 10001);
    assert.deepEqual(pages.map(p=>p.number), [n,n+1]);
  }
  assert.throws(() => slideFolderWindow(pages,page(4),10001));
});

test("ordinary folder retains all 5000 rows for global search and sort", () => {
  let pages = [page(1)];
  for (let n = 2; n <= 10; ++n) pages = slideFolderWindow(pages,page(n),5000);
  assert.equal(pages.length,10);
  assert.equal(folderWindowRows(pages).at(-1).index,4500);
});

test("archive probes enforce per-format byte limits and retain UTF-8 boundary behavior", () => {
  for (const [ext,size] of [["gif",10],["png",24],["webp",30],["jpeg",131072],["txt",163840],["exe",0]])
    assert.equal(archiveProbeLimit("item." + ext,ext,1024*1024),size);
  assert.equal(archiveProbeLimit("large.png","png",8*1024*1024+1),0);
  const png = Uint8Array.from([137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,12,0,0,0,15]);
  assert.deepEqual(entryImageSize(png,"png"),{width:12,height:15});
  assert.equal(entryText("README", Uint8Array.of(65,0xe2,0x82), true),"A");
  assert.equal(entryText("README", Uint8Array.of(65,0xe2,0x82), false),undefined);
});

test("prefix metadata cannot grant a path, an unbounded read, or a nested result", () => {
  const reply = {revision:1,status:"ok",size:250000,asset:"archive-item-" + "1".repeat(32) + ".txt",name:"item.txt"};
  assert.equal(parseArchiveReply({...reply,prefixBytes:163840},1).prefixBytes,163840);
  for (const prefixBytes of [0, "1", "../asset", 163841, 250001])
    assert.equal(parseArchiveReply({...reply,prefixBytes},1),"failed");
  assert.equal(parseArchiveReply({...reply,prefixBytes:24,previewRequest:"00000000-0000-0000-0000-000000000000"},1),"failed");
});

test("probe plans read only the matching bounded sidecar; small legacy assets are still usable", () => {
  assert.deepEqual(archiveProbePlan("a.png","png",8*1024*1024,24),{suffix:".head",bytes:24,sample:24});
  assert.deepEqual(archiveProbePlan("a.png","png",1024),{suffix:"",bytes:1024,sample:24});
  assert.deepEqual(archiveProbePlan("a.txt","txt",600*1024,163840),{suffix:".head",bytes:163840,sample:163840});
  assert.equal(archiveProbePlan("a.png","png",8*1024*1024),undefined);
  assert.equal(archiveProbePlan("a.exe","exe",12),undefined);
  assert.throws(() => archiveProbePlan("a.png","png",1024,163840));
});
