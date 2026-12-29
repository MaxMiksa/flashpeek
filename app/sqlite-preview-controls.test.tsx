import { expect, open, test } from "nsh/test";

for (const colorScheme of ["light","dark"] as const) {
  test(`SQLite table selection, bounded status and retry (${colorScheme})`, async () => {
    const app = await open("./test-fixtures/SqliteReader.tsx",{platform:"windows",width:560,height:350,colorScheme});
    await app.waitFor("SQLite · Read-only · First 1 row · Only 1 column");
    await app.waitFor("BLOB · 4,096 bytes");
    expect(app.accessibility("role:button[Alpha]")?.selected).toBe(true);
    await app.press("role:button[Beta]");
    await app.waitFor("Couldn’t read this table.");
    await app.press("role:button[Retry]");
    await app.waitFor("SQLite · Read-only · 1 row");
    await app.waitFor("Second table");
    expect(app.accessibility("role:button[Beta]")?.selected).toBe(true);
    await app.press("role:button[Alpha]");
    await app.waitFor("SQLite · Read-only · First 1 row · Only 1 column");
  });
}
