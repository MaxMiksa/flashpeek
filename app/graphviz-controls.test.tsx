import { expect, open, test } from "nsh/test";

const fixture = "./test-fixtures/GraphvizReader.tsx";
for (const colorScheme of ["light","dark"] as const) {
  test(`DOT summary and inert source share the code preview (${colorScheme})`, async () => {
    const app = await open(fixture,{platform:"windows",colorScheme,width:540,height:300});
    await app.waitFor("Directed graph · Nodes: 2 · Edges: 1");
    await app.waitFor("Start → 完成");
    await app.waitFor("DOT source · Read-only");
    expect(app.value("label:DOT")?.includes("https://example.invalid")).toBe(true);
    expect(app.shows("role:link")).toBe(false);
  });
}
test("DOT fallback never reports counts for broken syntax or a truncated graph",async () => {
  for (const [params,message] of [
    [{invalid:true},"Invalid or unsupported DOT syntax. Showing read-only source."],
    [{partial:true},"Summary limit reached. Showing a read-only source excerpt."],
  ] as const) {
    const app = await open(fixture,{platform:"windows",host:{params}});
    await app.waitFor(message);
    expect(app.shows("Start → 完成")).toBe(false);
  }
});
