import { expect, open, test } from "nsh/test";

for (const colorScheme of ["light", "dark"] as const) {
  test(`Explorer selection toolbar exposes directions and position (${colorScheme})`, async () => {
    const app = await open("./test-fixtures/ExplorerSelectionChrome.tsx",
      {platform:"windows",colorScheme,width:colorScheme === "light" ? 520 : 280,height:200});
    await app.waitFor("2/3");
    await app.press("role:button[Previous selected file]");
    await app.waitFor("previous");
    await app.press("role:button[Next selected file]");
    await app.waitFor("next");
    await app.press("Single file");
    expect(app.accessibility("role:button[Previous selected file]")).toBeNull();
    expect(app.accessibility("role:button[Next selected file]")).toBeNull();
  });
}
