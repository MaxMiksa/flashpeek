import { expect, open, test } from "nsh/test";

for (const colorScheme of ["light","dark"] as const) {
  test(`archive scroll appends on demand and stops at the final page (${colorScheme})`, async () => {
    const app = await open("./test-fixtures/archive-paging/App.tsx",{platform:"windows",colorScheme,width:600,height:320});
    await app.waitFor("500 / 1002");
    try {
      expect(app.shows("member-500.txt")).toBe(false);
      await app.scroll("Entries",640);
      expect(app.enabled("Load more")).toBe(true);
      await app.scroll("Entries",9000);
      await app.waitFor("Loading…");
      expect(app.enabled("Loading…")).toBe(false);
      const retry = colorScheme === "dark";
      if (retry) {
        await app.press("Fail page");
        await app.waitFor("Couldn’t load more entries");
        await app.press("Retry");
        await app.waitFor("Loading…");
      }
      await app.press("Reply");
      await app.waitFor("1000 / 1002");
      await app.waitFor("Page 2 · " + (retry ? 2 : 1));
      await app.waitFor(retry ? "member-500.txt" : "member-499.txt");
      await app.press("Load more");
      await app.waitFor("Loading…");
      await app.press("Reply");
      await app.waitFor("1002 / 1002");
      await app.waitFor("Page 3 · " + (retry ? 3 : 2));
      expect(app.shows("Load more")).toBe(false);
    } finally {
      await app.press("Clean fixture");
      await app.waitFor("Fixture cleaned");
    }
  });
}
