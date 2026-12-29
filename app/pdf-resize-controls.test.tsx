import { expect, open, test } from "nsh/test";

const fixture = "./test-fixtures/pdf-resize/App.tsx";
const first = "label:PDF page 1", second = "label:PDF page 2";

test("PDF retains its visible page surface through 12 resizes and fits it once at settle", async () => {
  const app = await open(fixture,{platform:"windows",width:580,height:430,clock:{}});
  await app.waitFor(first);
  const initial = app.layout(first)!;
  for (let i = 1; i <= 12; i++) {
    const direction = i % 2 ? -1 : 1;
    await app.setViewport(580+direction*i*5,430+direction*i*3);
    if (i < 12) await app.wait(25);
    expect(app.count(first)).toBe(1);
    expect(app.layout(first)?.hidden).toBe(false);
    expect(app.layout(first)?.width).toBe(initial.width);
    expect(app.layout(first)?.height).toBe(initial.height);
  }
  await app.wait(140);
  expect(app.layout(first)?.width).toBe(initial.width);
  await app.wait(40);
  expect(app.layout(first)?.width).toBe(640);
  expect(app.count(first)).toBe(1);
  await app.press("Close PDF");
  await app.waitFor("Ready 0");
});

test("closing or replacing a PDF during the resize wait leaves no stale page", async () => {
  const app = await open(fixture,{platform:"windows",width:580,height:430,clock:{}});
  await app.waitFor(first);
  await app.setViewport(660,470);
  expect(app.layout(first)?.width).toBe(580);
  await app.press("Switch PDF");
  await app.waitFor(second);
  expect(app.layout(second)?.width).toBe(660);
  expect(app.shows(first)).toBe(false);
  await app.wait(200);
  expect(app.layout(second)?.width).toBe(660);

  await app.setViewport(700,500);
  expect(app.layout(second)?.width).toBe(660);
  await app.press("Close PDF");
  await app.waitFor("Ready 0");
  await app.wait(200);
  expect(app.shows(second)).toBe(false);
});
