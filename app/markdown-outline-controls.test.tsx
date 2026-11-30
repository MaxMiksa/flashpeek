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

test("the reading position selects and reveals outline rows, including a folded ancestor", async () => {
  const app = await open("./test-fixtures/MarkdownOutlinePreview.tsx",{
    platform:"windows",width:650,height:380,reducedMotion:true,host:{params:{scrollSpy:true}},
  });
  const root = "Beginning: a chapter with a deliberately very long heading";
  const rail = "label:Markdown outline";
  const selected = (label:string) => app.accessibility(`label:${label}`)?.selected === true;
  await app.waitUntil(() => selected(root));
  expect(app.layout(rail)!.width).toBeGreaterThan(196);
  expect(app.layout(rail)!.width).toBeLessThanOrEqual(650 * 0.4);
  await app.press("label:Section 8");
  await app.wait(200);
  expect(selected("Section 8")).toBe(true);
  await app.scroll("id:markdown-reading",1050);
  const later = Array.from({length:9},(_,i) => `Section ${11 + i}`);
  await app.waitUntil(() => later.some(label => {
    const layout = app.layout(`label:${label}`);
    return layout && !layout.clipped && selected(label);
  }));
  await app.scroll(rail,-320);
  await app.press(`Collapse ${root}`);
  await app.waitUntil(() => selected(root));
});
