import { expect, open, test } from "nsh/test";
import type { App, ViewLayout } from "nsh/test";

const contentID = "id:markdown-table-content";
const viewportID = "id:markdown-table-viewport";
const bottom = (layout: ViewLayout) => layout.y + layout.height;
const tolerance = 1;

function openTable(scenario: "natural" | "capped" | "tall" | "links", height: number) {
  const width = 1200;
  return open("./test-fixtures/MarkdownTablePreview.tsx", {
    platform: "windows", reducedMotion: true, width, height, host: { params: { scenario, width, height } },
  });
}

test("file links in prose and rich table cells reach the same file-opening callback", async () => {
  const app = await openTable("links",850);
  await app.waitFor(contentID);
  await app.press("正文附件");
  await app.waitFor("text:docs/report.md");
  await app.press("表内附件");
  await app.waitFor("text:docs/note.md");
});

async function tableLayout(app: App) {
  await app.waitFor(viewportID);
  await app.waitUntil(() => (app.layout(contentID)?.height ?? 0) > 0 && (app.layout(viewportID)?.height ?? 0) > 0);
  return { content: app.layout(contentID)!, viewport: app.layout(viewportID)! };
}

function textLayout(app: App, text: string) {
  const layout = app.layout(`text:${text}`);
  if (!layout) throw new Error(`Missing table text: ${text}`);
  expect(layout.hidden).toBe(false);
  expect(layout.clipped).toBe(false);
  return layout;
}

test("an eight-column Markdown table shows all twelve rows and wraps the final description", async () => {
  const app = await openTable("natural", 1500);
  const { content, viewport } = await tableLayout(app);
  expect(viewport.clipped).toBe(false);
  expect(content.y).toBeGreaterThanOrEqual(viewport.y - tolerance);
  expect(bottom(content)).toBeLessThanOrEqual(bottom(viewport) + tolerance);
  expect(viewport.height - content.height).toBeLessThanOrEqual(tolerance);

  textLayout(app, "状态");
  for (let i = 1; i <= 12; i++) {
    const row = textLayout(app, `任务${String(i).padStart(2, "0")}`);
    expect(row.height).toBeGreaterThan(0);
    expect(bottom(row)).toBeLessThanOrEqual(bottom(viewport) + tolerance);
  }
  const longText = app.texts().find(text => text.startsWith("在资源管理器中依次打开多份文档"));
  expect(longText?.endsWith("验收说明到此结束。")).toBe(true);
  const short = textLayout(app, "打开正常。");
  const long = textLayout(app, longText!);
  const lastStatus = textLayout(app, "末行已验收");
  expect(long.height).toBeGreaterThan(short.height + tolerance);
  expect(bottom(long)).toBeLessThanOrEqual(bottom(content) + tolerance);
  expect(bottom(lastStatus)).toBeLessThanOrEqual(bottom(content) + tolerance);
});

test("a Markdown table with only three rows still caps its viewport when wrapped text overflows", async () => {
  const windowHeight = 640;
  const app = await openTable("capped", windowHeight);
  const { content, viewport } = await tableLayout(app);
  // The table itself is limited, not merely clipped by the outer reading viewport.
  expect(viewport.clipped).toBe(false);
  expect(bottom(viewport)).toBeLessThan(windowHeight - tolerance);
  expect(content.height).toBeGreaterThan(viewport.height + tolerance);
  expect(bottom(content)).toBeGreaterThan(bottom(viewport) + tolerance);

  await app.scroll(viewportID, 180);
  expect(app.layout(contentID)!.y).toBeLessThan(content.y - tolerance);
  expect(app.layout(viewportID)!.y).toBe(viewport.y);
});

test("a tall Markdown table shows its header without showing all 64 rows at once", async () => {
  const app = await openTable("tall", 440);
  await app.waitFor("role:columnheader[编号]");
  await app.waitFor("text:虚拟记录01");
  textLayout(app, "编号");
  textLayout(app, "虚拟记录01");

  const rows = Array.from({ length: 64 }, (_, i) => app.layout(`text:虚拟记录${String(i + 1).padStart(2, "0")}`));
  // A clipped row still has layout; an unmounted row does not.
  expect(rows.some(row => row === null)).toBe(true);
});
