import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {test} from "node:test";

test("idle visual warming covers common renderers independently without loading notebooks", async () => {
  const source = await readFile(new URL("./preview-features.ts", import.meta.url), "utf8");
  const warm = source.slice(source.indexOf("export async function preloadCommonVisuals"), source.indexOf("export async function prepareVisuals"));
  assert.match(warm, /Promise\.allSettled/);
  for (const name of ["ImagePreview", "MarkdownPreview", "OverviewPreview", "PdfPreview", "PreviewGrid", "MediaPreview"]) {
    assert.match(warm, new RegExp(`import\\("[^" ]*${name}"\\)`), name);
    assert.match(warm, new RegExp(`${name} \\?\\?=`), name);
  }
  assert.match(warm, /prepareMarkdownOpening \?\?=/);
  assert.doesNotMatch(warm, /NotebookPreview/);
});
