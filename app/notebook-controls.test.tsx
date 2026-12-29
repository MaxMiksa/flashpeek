import { expect, open, test } from "nsh/test";

for (const colorScheme of ["light","dark"] as const) {
  test(`Notebook reader shows saved cells and only inert outputs (${colorScheme})`,async () => {
    const app = await open("./test-fixtures/NotebookReader.tsx",{platform:"windows",width:640,height:580,colorScheme});
    await app.waitFor("Findings");
    await app.waitFor("Code · Python · In [7]");
    await app.waitFor("print(42)");
    await app.waitFor("42");
    await app.waitFor("label:Output image");
    expect(app.shows("untrustedOutput()")).toBe(false);
    expect(app.shows("role:link")).toBe(false);
  });
}
test("Notebook limits and malformed JSON have visible states", async () => {
  const openState = (params:Record<string,boolean>) => open("./test-fixtures/NotebookReader.tsx",
    {platform:"windows",width:720,height:480,host:{params}});
  const partial = await openState({partial:true});
  await partial.waitFor("Notebook · Read-only · 200/201 cells · Preview limits reached · Unsupported content omitted");
  const invalid = await openState({invalid:true});
  await invalid.waitFor("This isn’t a valid Jupyter Notebook (v4).");
});
