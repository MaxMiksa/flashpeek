import { expect, open, test } from "nsh/test";

test("a shorter PDF restores live zoom and bounded pan; an ordinary open starts at fit", async () => {
  const app = await open("./test-fixtures/pdf-resize/Reload.tsx",{platform:"windows",width:640,height:480});
  try {
    await app.waitFor("label:PDF page 4");
    await app.press("Zoom in");
    await app.press("Read position");
    await app.waitFor("4 / 2.5 / 12 / -19");
    await app.press("Reload to 1");
    await app.waitFor("label:PDF page 1");
    await app.press("Read position");
    await app.waitFor("1 / 2.5 / 0 / -19");
    await app.press("Open PDF");
    await app.waitFor("label:PDF page 3");
    expect(app.shows("Fit page")).toBe(false);
    await app.press("Read position");
    await app.waitFor("3 / 1 / 0 / 0");
  } finally {
    await app.press("Close");
    await app.waitFor("Closed");
  }
});
