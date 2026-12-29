import assert from "node:assert/strict";
import { test } from "node:test";
import { fitMarkdownColumns, markdownRowSlots, sampleMarkdownColumns } from "./markdown-column-widths.ts";

const cell = text => ({ content:[{type:"text", text}] });

test("sampling a million rows reads at most 24, including the last row", () => {
  const seen = [];
  const rows = new Proxy({length:1_000_000}, {get(target, key) {
    if (key === "length") return target.length;
    seen.push(Number(key));
    return [cell("01"), cell(Number(key) === target.length - 1 ? "文".repeat(60) : "x")];
  }});
  const widths = sampleMarkdownColumns({head:[cell("ID"),cell("说明")],rows});
  assert.equal(seen.length, 24);
  assert.equal(seen[0], 0);
  assert.equal(seen.at(-1), 999_999);
  assert.ok(widths[1] > widths[0] * 3);
});

test("estimate uses visible link text, wide glyphs and longest line, not URLs", () => {
  const widths = sampleMarkdownColumns({head:[
    cell("abcdefgh"), cell("中文字符中文字符"), cell("abcd\nefgh"),
    {content:[{type:"link",url:"x".repeat(500),content:[cell("abcdefgh").content[0]]}]},
  ]});
  assert.equal(widths[0], widths[3]);
  assert.ok(widths[1] > widths[0] && widths[0] > widths[2]);
});

test("an enormous inline tree is not traversed to estimate one cell", () => {
  const content = Array.from({length:200}, () => ({type:"strong",content:[]}));
  Object.defineProperty(content, 110, {get() { throw Error("read beyond budget"); }});
  assert.deepEqual(sampleMarkdownColumns({head:[{content}]}), [48]);
});

test("prose takes spare width, shrinks to fit, then overflows rather than crushing columns", () => {
  const ideal = [48, 124, 340];
  assert.deepEqual(fitMarkdownColumns(ideal, 700, 1), [48,124,528]);
  assert.deepEqual(fitMarkdownColumns(ideal, 400, 1), [48,124,228]);
  assert.deepEqual(fitMarkdownColumns(ideal, 180, 1), [48,124,136]);
  assert.deepEqual(fitMarkdownColumns(ideal, 800, 2), [96,248,456]);
});

test("spanning and ragged recycled rows line up without modifying cell content", () => {
  const merged = {...cell("wide"),colspan:2};
  assert.equal(sampleMarkdownColumns({head:[merged,cell("ID")]}).length, 3);
  const slots = markdownRowSlots([merged], 3);
  assert.deepEqual(slots.map(({start,end}) => [start,end]), [[0,2],[2,3]]);
  assert.equal(slots[0].cell, merged);
  assert.equal(slots[1].cell, undefined);
});
