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
  assert.deepEqual(seen.slice(0, 8), [0, 1, 2, 3, 4, 5, 6, 7]);
  assert.equal(new Set(seen).size, seen.length);
  assert.equal(seen.at(-1), 999_999);
  assert.ok(widths[1] > widths[0] * 3);
});

test("estimate uses visible glyph advances and the longest hard line, not URLs", () => {
  const widths = sampleMarkdownColumns({head:[
    cell("abcdefgh"), cell("中文字符中文字符"), cell("abcd\r\nefgh"),
    {content:[{type:"link",url:"x".repeat(500),content:[cell("abcdefgh").content[0]]}]},
    {content:[cell("abcd").content[0],{type:"break"},cell("efgh").content[0]]},
    cell("i".repeat(12)), cell("W".repeat(12)),
    cell("e".repeat(8)), cell("e\u0301".repeat(8)),
  ]});
  assert.equal(widths[0], widths[3]);
  assert.equal(widths[2], widths[4]);
  assert.equal(widths[7], widths[8]);
  assert.ok(widths[1] > widths[0] && widths[0] > widths[2]);
  assert.ok(widths[6] > widths[5] * 2);
});

test("headers and bold spans account for weight; code uses its own advance", () => {
  const text = "iiiiiiiiiiii";
  const widths = sampleMarkdownColumns({
    head:[cell(text), cell(""), cell(""), cell("")],
    rows:[[cell(""), cell(text), {content:[{type:"strong",content:cell(text).content}]},
      {content:[{type:"code",code:text}]}]],
  });
  assert.equal(widths[0], widths[2]);
  assert.ok(widths[1] < widths[2] && widths[2] < widths[3]);
});

test("an enormous inline tree is not traversed to estimate one cell", () => {
  const content = Array.from({length:200}, () => ({type:"strong",content:[]}));
  Object.defineProperty(content, 110, {get() { throw Error("read beyond budget"); }});
  assert.deepEqual(sampleMarkdownColumns({head:[{content}]}), [40]);
});

test("Chinese category labels stay compact in a wide viewport with only short columns", () => {
  const rows = ["内存占用", "中文输入体验", "流畅度和原生感"].map(label => [cell(label), cell("已通过")]);
  const ideal = sampleMarkdownColumns({head:[cell("维度"),cell("状态")],rows});
  // Seven full-em glyphs, plus the actual cell insets and a small allowance.
  assert.ok(ideal[0] >= 122 && ideal[0] <= 127);
  assert.deepEqual(fitMarkdownColumns(ideal, 1200, 1), ideal);
  assert.deepEqual(fitMarkdownColumns(ideal, 1200, 1.25), ideal.map(w => w * 1.25));
});

test("a several-word value on an opening row of a tall table gets room for wide glyphs", () => {
  const description = cell("The detail column should get the remaining width. ".repeat(8));
  const rows = Array.from({length:64}, (_, i) => [
    cell(`${i + 1}`), cell(i === 3 ? "WIDE MAX NOW" : "OK"), description,
  ]);
  const ideal = sampleMarkdownColumns({head:[cell("ID"),cell("Result"),cell("Details")],rows});
  const fitted = fitMarkdownColumns(ideal, 800, 1);
  assert.ok(ideal[1] >= 135 && ideal[1] <= 147);
  assert.deepEqual(fitted.slice(0,2), ideal.slice(0,2));
  assert.equal(fitted[2], ideal[2]);
});

test("a wide grid caps long lines and overflows once columns reach their wrapping floor", () => {
  const phrase = "Long explanation that is intended to wrap. ".repeat(30);
  const head = Array.from({length:32}, (_, i) => cell(`Column ${i + 1}`));
  const ideal = sampleMarkdownColumns({head, rows:[head.map(() => cell(phrase))]});
  assert.ok(ideal.every(w => w <= 440));
  const narrow = fitMarkdownColumns(ideal, 1000, 1);
  assert.ok(narrow.every((w, i) => w < ideal[i]));
  assert.ok(narrow.reduce((a, b) => a + b, 0) > 1000);
  assert.deepEqual(fitMarkdownColumns(ideal, 1500, 1.5), narrow.map(w => w * 1.5));
});

test("a wide grid keeps short phrases whole rather than squeezing them beside compact labels", () => {
  const values = [cell("内存"), ...Array.from({length:7}, () => cell("Long cell with several words"))];
  const headers = [cell("维度"), ...Array.from({length:7}, () => cell("Column"))];
  const ideal = sampleMarkdownColumns({head:headers, rows:[values]});
  assert.ok(ideal[0] <= 54 && ideal[1] >= 200);
  assert.deepEqual(fitMarkdownColumns(ideal, 560, 1), ideal);
});

test("prose stays at its natural width, shrinks to fit, then overflows rather than crushing columns", () => {
  const ideal = [48, 124, 340];
  assert.deepEqual(fitMarkdownColumns(ideal, 700, 1), ideal);
  assert.deepEqual(fitMarkdownColumns(ideal, 450, 1), [48,124,278]);
  assert.deepEqual(fitMarkdownColumns(ideal, 180, 1), [48,124,240]);
  assert.deepEqual(fitMarkdownColumns(ideal, 900, 2), [96,248,556]);
});

test("spanning and ragged recycled rows line up without modifying cell content", () => {
  const merged = {...cell("wide"),colspan:2};
  assert.equal(sampleMarkdownColumns({head:[merged,cell("ID")]}).length, 3);
  const slots = markdownRowSlots([merged], 3);
  assert.deepEqual(slots.map(({start,end}) => [start,end]), [[0,2],[2,3]]);
  assert.equal(slots[0].cell, merged);
  assert.equal(slots[1].cell, undefined);
});
