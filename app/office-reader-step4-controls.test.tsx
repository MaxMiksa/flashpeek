import { open, test } from "nsh/test";

for (const colorScheme of ["light","dark"] as const) {
  test("Office slide outline, failure and snapshot return (" + colorScheme + ")", async () => {
    const app = await open("./test-fixtures/OfficeStep4Reader.tsx",{platform:"windows",width:720,height:440,colorScheme});
    await app.waitFor("1 / 2");
    await app.press("2 · Beta");
    await app.waitFor("2 / 2");
    await app.waitFor("This part could not be loaded.");
    await app.press("Retry");
    await app.press("Previous slide");
    await app.waitFor("1 / 2");
    await app.press("Next slide");
    await app.waitFor("2 / 2");
    await app.press("1 · Alpha");
    await app.waitFor("1 / 2");
  });
}

test("worksheet controls turn row windows independently of the sheet list", async () => {
  const app = await open("./test-fixtures/OfficeStep4Reader.tsx",{platform:"windows",width:720,height:440,host:{params:{kind:"xlsx"}}});
  await app.waitFor("Row group 1");
  await app.press("Next rows");
  await app.waitFor("Row group 2");
  await app.press("Previous rows");
  await app.waitFor("Row group 1");
  await app.press("2 · Beta");
  await app.waitFor("Retry");
  await app.press("1 · Alpha");
  await app.waitFor("Next rows");
});

test("document continuation keeps a return path to the first chunk", async () => {
  const app = await open("./test-fixtures/OfficeStep4Reader.tsx",{platform:"windows",width:720,height:440,host:{params:{kind:"docx"}}});
  await app.press("Next section");
  await app.waitFor("2 / 2");
  await app.press("Previous section");
  await app.waitFor("1 / 2");
});
