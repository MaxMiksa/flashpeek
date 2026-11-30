import { expect, open, test } from "nsh/test";

const fixture = "./test-fixtures/PreviewTheme.tsx";
const colors = {
  light: {canvas:"#fafafaff",text:"#1b1b1bff",selected:"#dcdcdcff",floating:"#ffffffec",link:"#0f4c96ff"},
  dark: {canvas:"#171717ff",text:"#f4f4f4ff",selected:"#424242ff",floating:"#181818ec",link:"#8fbbffff"},
};

for (const scheme of ["light","dark"] as const) {
  test(`preview starts in the Windows app's ${scheme} appearance`, async () => {
    const app = await open(fixture,{platform:"windows",colorScheme:scheme,width:580,height:380});
    const color = colors[scheme];
    await app.waitFor("Preview theme");
    expect(app.viewStyle("id:preview-canvas")?.backgroundColor).toBe(color.canvas);
    expect(app.spanStyle("Preview theme")?.color).toBe(color.text);
    expect(app.spanStyle("A Markdown link")?.color).toBe(color.link);
    expect(app.viewStyle("label:Selected control")?.backgroundColor).toBe(color.selected);
    expect(app.viewStyle("label:Floating control")?.backgroundColor).toBe(color.floating);
    expect(app.accessibility("label:Selected control")?.selected).toBe(true);
  });
}

test("Windows appearance changes recolor an open preview without replacing its edited draft", async () => {
  const app = await open(fixture,{platform:"windows",colorScheme:"light",width:580,height:380});
  const editor = "label:Preview editor";
  await app.type(editor,"Revised: ");
  const draft = app.value(editor)!;
  expect(draft.includes("Draft")).toBe(true);
  expect(draft.includes("Revised: ")).toBe(true);
  for (const scheme of ["dark","light"] as const) {
    await app.setColorScheme(scheme);
    const color = colors[scheme];
    expect(app.viewStyle("id:preview-canvas")?.backgroundColor).toBe(color.canvas);
    expect(app.spanStyle("A Markdown link")?.color).toBe(color.link);
    expect(app.viewStyle("label:Selected control")?.backgroundColor).toBe(color.selected);
    expect(app.viewStyle("label:Floating control")?.backgroundColor).toBe(color.floating);
    expect(app.value(editor)).toBe(draft);
    expect(app.spanStyle("Draft")?.color).toBe(color.text);
  }
});
