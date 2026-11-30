import { expect, open, test } from "nsh/test";

test("Markdown outline folds nested branches independently of document jumps", async () => {
  const app = await open("./test-fixtures/MarkdownOutlinePreview.tsx",{platform:"windows",width:650,height:380});
  await app.waitFor("Writing PR descriptions");
  await app.press("Collapse Technical communication");
  await app.waitFor("Expand Technical communication");
  expect(app.shows("Writing PR descriptions")).toBe(false);
  await app.press("Collapse Personality");
  await app.waitFor("Expand Personality");
  expect(app.shows("Writing style")).toBe(false);
  expect(app.shows("How to use skills")).toBe(true);
  await app.waitFor("Document: 0");
  await app.press("Toggle outline");
  await app.press("Toggle outline");
  await app.press("Expand Personality");
  await app.press("Expand Technical communication");
  await app.press("Writing PR descriptions");
  await app.waitFor("Document: 8");
});
