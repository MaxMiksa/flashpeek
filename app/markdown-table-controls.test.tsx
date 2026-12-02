import { expect, open, test } from "nsh/test";
import type { App, ViewLayout } from "nsh/test";

const contentID = "id:markdown-table-content";
const viewportID = "id:markdown-table-viewport";
const bottom = (layout: ViewLayout) => layout.y + layout.height;
const tolerance = 1;

function openTable(scenario: "natural" | "capped" | "tall" | "links" | "zoom" | "zoom-tall" | "wide" | "wide64" | "breaks" | "typography" | "typography-tall", height: number,width = 1200) {
  return open("./test-fixtures/MarkdownTablePreview.tsx", {
    platform: "windows", reducedMotion: true, width, height, host: { params: { scenario, width, height } },
  });
}

test("compact Markdown tables keep the same typography and tracks when virtualized", async () => {
  async function measure(scenario: "typography" | "typography-tall") {
    const app = await openTable(scenario, 540, 720);
    await app.waitFor(scenario === "typography" ? contentID : "role:columnheader[维度]");
    await app.waitFor("text:WIDE MAX NOW");
    const box = (label: string) => app.layout("text:" + label)!;
    const header = box("维度"), next = box("Windows"), last = box("状态");
    const first = box("内存占用"), longest = box("流畅度和原生感"), phrase = box("WIDE MAX NOW");
    for (const [label, weight] of [["维度", 600], ["Windows", 600], ["流畅度和原生感", 400], ["WIDE MAX NOW", 400]] as const) {
      const style = app.spanStyle("text:" + label);
      expect(style.fontSize).toBe(15);
      expect(style.fontWeight).toBe(weight);
    }
    // Both the longest Chinese label and the wide English phrase must fit one line.
    for (const [label, cell] of [["流畅度和原生感", longest], ["WIDE MAX NOW", phrase]] as const) {
      if (Math.abs(cell.height - first.height) > tolerance)
        throw new Error(`${scenario}: ${label} is ${cell.height}pt high at ${cell.width}pt wide; one line is ${first.height}pt`);
    }
    const labelTrack = next.x - header.x;
    expect(labelTrack).toBeLessThan(150); // No stretching a seven-character label to fill the window.
    if (scenario === "typography-tall") expect(app.layout("role:table")!.width).toBeLessThan(350);
    return {labelTrack, englishTrack:last.x - next.x, cellInsets:labelTrack - first.width,
      headerPitch:first.y - header.y, rowPitch:longest.y - first.y};
  }
  const short = await measure("typography"), tall = await measure("typography-tall");
  for (const key of ["labelTrack", "englishTrack", "cellInsets", "headerPitch", "rowPitch"] as const)
    expect(Math.abs(short[key] - tall[key])).toBeLessThanOrEqual(tolerance);
});

test("only bare break tags in cell text become newlines",async () => {
  const app = await openTable("breaks",850);
  await app.waitFor(contentID);
  for (const text of ["Prose<br>literal","A\nB","Bold\nline","Escaped <br> and <br>","code<br>","<br onclick='x'>"])
    expect(app.texts().includes(text)).toBe(true);
});

for (const scenario of ["wide","wide64"] as const) {
  test(`${scenario}: a short overflowing rich table scrolls to its last column and back`,async () => {
    const app = await openTable(scenario,500,560);
    const {viewport} = await tableLayout(app);
    const first = "text:维度", last = scenario === "wide" ? "text:Column 8" : "text:Column 64";
    const left = app.layout(first)!.x;
    if (scenario === "wide") {
      expect(app.layout("text:Column 2")!.x - left).toBeLessThan(65);
      // The headless font metrics are not the Windows renderer's. Check the
      // sizing policy here; the typography test checks wrapping on Windows.
      expect(app.layout("text:Column 3")!.x - app.layout("text:Column 2")!.x).toBeGreaterThan(215);
    }
    const distance = Math.ceil(app.layout(last)!.x + app.layout(last)!.width - viewport.x - viewport.width + 32);
    expect(app.layout(last)!.x).toBeGreaterThan(viewport.x + viewport.width);
    // The headless driver rejects a no-op at the boundary; some native hosts accept it.
    await app.scroll(first,-250).catch(error => { if (!String(error).includes("at 0 of")) throw error; });
    expect(app.layout(first)!.x).toBe(left);
    const before = await app.screenshot().catch(() => undefined);
    const sameImage = (a:Uint8Array,b:Uint8Array) => a.length === b.length && a.every((v,i) => v === b[i]);
    await app.scroll(first,distance);
    if (before) {
      // The Windows driver's layout is the unscrolled layout even as its
      // native compositor moves the grid. Compare the settled window pixels.
      await app.wait(1100);
      expect(sameImage(before,await app.screenshot())).toBe(false);
    } else {
      await app.waitUntil(() => (app.layout(last)?.x ?? Infinity) < viewport.x + viewport.width);
      expect(app.layout(first)!.x).toBeLessThan(left);
    }
    await app.scroll(last,-distance);
    if (before) {
      await app.wait(1100);
      expect(sameImage(before,await app.screenshot())).toBe(true);
    } else await app.waitUntil(() => Math.abs(app.layout(first)!.x-left) < tolerance);
  });
}

for (const scenario of ["zoom","zoom-tall"] as const) {
  test(`${scenario}: already mounted headers and cells grow and shrink with the reading scale`,async () => {
    const app = await openTable(scenario,1000);
    await app.waitFor(scenario === "zoom" ? contentID : "role:columnheader[Header]");
    const labels = scenario === "zoom" ? ["Header","Row0","Prose","Footnote"] : ["Header","Row0","Rich0"];
    const heights = () => labels.map(label => app.layout("text:" + label)?.height ?? 0);
    const initial = heights();
    expect(initial.every(h => h > 0)).toBe(true);
    if (scenario === "zoom") {
      const split = app.texts().find(s => s.includes("Top") && s.includes("Bottom"));
      expect(split).toBe("Top\nBottom");
      expect(app.layout("text:" + split)!.height).toBeGreaterThan(initial[1] * 1.5);
    }
    await app.press("Larger");
    await app.waitUntil(() => heights().every((h,i) => h > initial[i] + 2));
    await app.press("Smaller");
    await app.waitUntil(() => heights().every((h,i) => h > 0 && h < initial[i] - 1));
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
