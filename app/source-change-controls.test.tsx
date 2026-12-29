import { expect, open, test } from "nsh/test";

test("a clean preview reloads without asking and keeps its last snapshot while unavailable", async () => {
  const app = await open("./test-fixtures/SourceChangePreview.tsx",{platform:"windows",colorScheme:"light",width:520,height:330});
  await app.press("Modify externally");
  await app.waitFor("Updated disk preview");
  expect(app.accessibility("role:button[Reload (discard draft)]")).toBeNull();
  await app.press("Remove original");
  await app.waitFor("File removed or unreadable. Showing the last preview.");
  await app.press("Retry reload");
  await app.waitFor("Updated disk preview");
  await app.press("Restore original");
  await app.waitFor("Restored disk preview");
  expect(app.accessibility("role:button[Retry reload]")).toBeNull();
});

test("the conflict notice keeps the draft until a readable reload is explicitly chosen", async () => {
  const app = await open("./test-fixtures/SourceChangePreview.tsx",{platform:"windows",colorScheme:"dark",width:380,height:350});
  await app.press("Type draft");
  await app.press("Modify externally");
  await app.waitFor("File changed on disk. Saving is paused.");
  await app.waitFor("My unsaved draft");
  await app.press("Keep current draft");
  await app.waitFor("Draft kept. Saving is paused.");
  await app.press("Remove original");
  await app.waitFor("File removed or unreadable. Draft kept.");
  await app.press("role:button[Reload (discard draft)]");
  await app.waitFor("My unsaved draft");
  await app.press("Restore original");
  await app.waitFor("My unsaved draft");
  await app.press("role:button[Reload (discard draft)]");
  await app.waitFor("Restored disk preview");
  expect(app.accessibility("role:button[Copy draft]")).toBeNull();
});
