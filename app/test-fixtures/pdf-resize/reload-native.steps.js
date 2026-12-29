// Get-Content -Raw ./reload-native.steps.js | nsh test --target windows ./Reload.tsx
// Headless NSH does not decode images. Use the native decoder for the two-frame page switch.
try {
  await app.setViewport(640,480);
  await app.waitFor("label:PDF page 4");
  await app.press("Zoom in");
  await app.press("Read position");
  const before = app.texts().find(s => s.startsWith("4 / 2.5 /"));
  if (!before || Number(before.split(" / ")[3]) >= 0) throw Error("Expected a zoomed, panned PDF");
  await app.press("Reload to 2");
  await app.waitFor("label:PDF page 1");
  await app.press("Render");
  await app.waitUntil(() => app.value("Go to page") === "2");
  await app.press("Read position");
  await app.waitFor("2 / 2.5 / 0 / " + before.split(" / ")[3]);
  await app.press("Previous page");
  await app.press("Render");
  await app.waitUntil(() => app.value("Go to page") === "1");
  await app.press("Read position");
  await app.waitFor("1 / 2.5 / 0 / 0");
} finally {
  await app.press("Close");
  await app.waitFor("Closed");
}
