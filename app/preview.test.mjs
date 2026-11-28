import assert from "node:assert/strict";
import { mkdtemp, rename, rm, unlink, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { test } from "node:test";
import { ImageBudget, validPixels } from "./load-budget.ts";
import { isNotice, noticeReason } from "./preview-notice.ts";
import { previewWindowSize } from "./preview-layout.ts";
import { waitForRequest } from "./request-files.ts";

test("six large staged images fit; repeated content is not charged twice", () => {
  const budget = new ImageBudget();
  for (let i = 0; i < 6; i++) assert.equal(budget.reserve("image-" + i, 2000, 1500), true);
  for (let i = 6; i < 8; i++) assert.equal(budget.reserve("image-" + i, 2000, 1500), true);
  assert.equal(budget.reserve("image-8", 2000, 1500), false);
  assert.equal(budget.reserve("image-0", 2000, 1500), true);
});

test("large display dimensions do not relax the staged raster budget", () => {
  assert.equal(validPixels(6000, 4000), true);
  assert.equal(validPixels(10_000, 5000), true);
  assert.equal(validPixels(12_001, 1000), false);
  assert.equal(validPixels(10_000, 5001), false);
  assert.equal(validPixels(6000, 4000, true), false);
  assert.equal(validPixels(2049, 1000, true), false);
  assert.equal(validPixels(2048, 1500, true), false);
  assert.equal(validPixels(2048, 1365, true), true);
  assert.equal(validPixels(2048, undefined, true), false);
});

test("preparation observes atomic publication, cancellation and host cleanup", {timeout:1000}, async () => {
  const directory = await mkdtemp(join(tmpdir(), "preview-preparation-test-"));
  const request = join(directory,"request.previewreq"), cancelled = join(directory,"cancelled");
  const temp = join(directory,"request.tmp");
  try {
    await writeFile(join(directory,"preparing"), "");
    await writeFile(request, "");
    const published = waitForRequest(request, () => true);
    await writeFile(temp, '{"notice":{"kind":"failed"}}');
    await rename(temp, request);
    assert.ok((await published).size > 0);

    await writeFile(request, "");
    const stopped = waitForRequest(request, () => true);
    await sleep(25);
    await writeFile(cancelled, "");
    assert.equal(await stopped, null);

    await unlink(cancelled);
    const removed = waitForRequest(request, () => true);
    await sleep(25);
    await unlink(request);
    assert.equal(await removed, null);
  } finally {
    await rm(directory, {recursive:true,force:true});
  }
});

test("notices accept only known kinds and localize unknown codes by kind", () => {
  for (const kind of ["unsupported", "limit", "failed"]) assert.equal(isNotice({kind}), true);
  assert.equal(isNotice({kind:"open"}), false);
  assert.equal(isNotice({kind:"failed", code:{}}), false);
  assert.equal(noticeReason({kind:"failed", code:"invalid-image"}, true), "无法解码此图片。");
  assert.equal(noticeReason({kind:"limit", code:"cloud-only"}, false), "Download this cloud file before previewing it.");
  assert.equal(noticeReason({kind:"limit", code:"constructor"}, false), noticeReason({kind:"limit"}, false));
  assert.deepEqual(previewWindowSize({notice:true}), {width:420,height:200});
  assert.deepEqual(previewWindowSize({notice:true}, {width:360,height:240}), {width:240,height:160});
});
