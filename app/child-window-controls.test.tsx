import { expect, open, test } from "nsh/test";

test("folder clicks keep the list, use the source index after sort, and do not offer cloud or link rows", async () => {
  const app = await open("./test-fixtures/child-window/App.tsx",{platform:"windows",width:550,height:500});
  await app.waitFor("label:Preview a.txt");
  await app.press("label:Preview a.txt");
  await app.waitFor("text:1:a.txt");
  expect(app.shows("label:Preview z.txt")).toBe(true);
  expect(app.shows("label:Preview offline")).toBe(false);
  expect(app.shows("label:Preview redirect")).toBe(false);
  await app.press("Attachment");
  await app.waitFor("text:opened a.txt");
  await app.press("Here");
  await app.press("Web");
  expect(app.openedUrls()).toEqual(["https://example.org/"]);
  expect(app.shows("text:opened a.txt")).toBe(true);
  await app.press("Finish");
  await app.waitFor("clean");
});
