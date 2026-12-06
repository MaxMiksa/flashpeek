import { expect, open, test } from "nsh/test";
import { chrome, space } from "./ui/preview-theme";

const hasVisibleFill = (color:string | null | undefined) => !!color && !color.endsWith("00");

test("the first Markdown body uses the final rail width even with late headings", async () => {
  const app = await open("./test-fixtures/MarkdownOutlinePreview.tsx",{
    platform:"windows",width:950,height:380,host:{params:{fixedOpening:true}},
  });
  await app.waitFor("First paint: 294, pending");
  expect(app.layout("id:markdown-opening")!.x).toBe(294);
  expect(app.layout("id:markdown-opening")!.width).toBe(656);
  expect(app.shows("id:markdown-outline-row-0")).toBe(false);
  await app.press("Read more");
  await app.waitFor("next.md");
  await app.press("Finish opening");
  await app.waitFor("id:markdown-outline-row-0");
  expect(app.layout("id:markdown-reading")!.x).toBe(294);
  expect(app.layout("id:markdown-reading")!.width).toBe(656);
  expect(app.shows("label:Not a heading")).toBe(false);
});

test("a chrome-owned outline toggle leaves only compact insets above the rail and document", async () => {
  const app = await open("./test-fixtures/MarkdownOutlinePreview.tsx",{
    platform:"windows",width:650,height:380,reducedMotion:true,host:{params:{scrollSpy:true,chromeOutline:true}},
  });
  const section = "id:markdown-section-0", row = "id:markdown-outline-row-0";
  await app.waitFor(row);
  const chrome = app.layout("id:preview-chrome")!;
  const top = chrome.y + chrome.height;
  expect(app.layout(row)!.y - top).toBe(space.xs);
  expect(app.layout(section)!.y - top).toBe(space.sm);
  await app.press("label:Outline");
  await app.waitUntil(() => !app.shows(row));
  expect(app.layout(section)!.y - top).toBe(space.sm);
});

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

test("the outline jumps from a large fenced block to the next Unicode heading", async () => {
  const app = await open("./test-fixtures/MarkdownOutlinePreview.tsx", {
    platform:"windows",width:650,height:380,reducedMotion:true,host:{params:{lateCode:true}},
  });
  await app.waitFor("label:中文标题");
  expect(app.shows("label:Not an outline entry")).toBe(false);
  await app.press("label:Section 2");
  await app.waitUntil(() => (app.layout("id:markdown-section-2")?.height ?? 0) > 200);
  await app.waitFor("// Generated ASCII header");
  await app.press("label:中文标题");
  await app.waitUntil(() => {
    const heading = app.layout("id:markdown-section-3");
    const viewport = app.layout("id:markdown-reading");
    return !!heading && !!viewport && !heading.clipped && Math.abs(heading.y - viewport.y) <= chrome.height + space.md &&
      app.accessibility("label:中文标题")?.selected === true;
  });
});

test("the reading position selects and reveals outline rows, including a folded ancestor", async () => {
  const app = await open("./test-fixtures/MarkdownOutlinePreview.tsx",{
    platform:"windows",width:650,height:380,reducedMotion:true,host:{params:{scrollSpy:true}},
  });
  const root = "Beginning: a chapter with a deliberately very long heading";
  const rail = "label:Markdown outline";
  const selected = (label:string) => app.accessibility(`label:${label}`)?.selected === true;
  await app.waitUntil(() => selected(root));
  // The current section has a neutral, persistent row background as well as bold text.
  expect(hasVisibleFill(app.viewStyle("id:markdown-outline-row-0")?.backgroundColor)).toBe(true);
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

test("scrolling selects the next visible heading before the previous section leaves the screen", async () => {
  const app = await open("./test-fixtures/MarkdownOutlinePreview.tsx",{
    platform:"windows",width:650,height:380,reducedMotion:true,host:{params:{scrollSpy:true,shortSpy:true}},
  });
  const selected = (label:string) => app.accessibility(`label:${label}`)?.selected === true;
  await app.waitFor("label:Section 8");
  await app.press("label:Section 8");
  await app.wait(250);
  expect(selected("Section 8")).toBe(true);
  for (let n = 0; n < 80 && !selected("Section 9"); n++) {
    await app.scroll("id:markdown-reading",10);
    await app.wait(30);
  }
  expect(selected("Section 9")).toBe(true);
  expect(hasVisibleFill(app.viewStyle("id:markdown-outline-row-9")?.backgroundColor)).toBe(true);
  expect(hasVisibleFill(app.viewStyle("id:markdown-outline-row-8")?.backgroundColor)).toBe(false);

  const old = app.layout("id:markdown-section-9")!;
  const next = app.layout("id:markdown-section-10")!;
  const viewport = app.layout("id:markdown-reading")!;
  // Both sections overlap the screen when selection changes, unlike waiting
  // for the previous one to scroll completely out of view.
  expect(old.y + old.height).toBeGreaterThan(viewport.y + 70);
  expect(next.y).toBeGreaterThan(viewport.y + 70);
  await app.scroll("id:markdown-reading",-40);
  await app.waitUntil(() => selected("Section 8"));
  expect(hasVisibleFill(app.viewStyle("id:markdown-outline-row-8")?.backgroundColor)).toBe(true);
  expect(hasVisibleFill(app.viewStyle("id:markdown-outline-row-9")?.backgroundColor)).toBe(false);
});

test("the final short section follows the scroll clamp and releases when scrolling back", async () => {
  const app = await open("./test-fixtures/MarkdownOutlinePreview.tsx",{
    platform:"windows",width:650,height:380,reducedMotion:true,host:{params:{scrollSpy:true,shortSpy:true}},
  });
  const selected = (label:string) => app.accessibility(`label:${label}`)?.selected === true;
  await app.waitFor("label:Section 8");
  for (let n = 0; n < 30 && !selected("Section 19"); n++) {
    await app.scroll("id:markdown-reading",80);
    await app.wait(30);
  }
  expect(selected("Section 19")).toBe(true);
  const final = app.layout("id:markdown-section-19")!;
  const viewport = app.layout("id:markdown-reading")!;
  const end = app.layout("id:markdown-reading-end")!;
  expect(final.y).toBeGreaterThan(viewport.y + 140);
  expect(final.y + final.height).toBeLessThanOrEqual(viewport.y + viewport.height);
  expect(Math.abs(end.y + end.height - viewport.y - viewport.height)).toBeLessThanOrEqual(1);
  await app.scroll("id:markdown-reading",-60);
  await app.waitUntil(() => ["Section 15","Section 16","Section 17","Section 18"].some(selected));
  expect(selected("Section 19")).toBe(false);
});

test("an outline in a document that fits never mistakes its initial position for the end", async () => {
  const app = await open("./test-fixtures/MarkdownOutlinePreview.tsx",{
    platform:"windows",width:650,height:850,reducedMotion:true,host:{params:{scrollSpy:true,shortSpy:true,compactSpy:true}},
  });
  await app.waitFor("label:Section 5");
  await app.wait(100);
  expect(app.accessibility("label:Section 5")?.selected).not.toBe(true);
});
