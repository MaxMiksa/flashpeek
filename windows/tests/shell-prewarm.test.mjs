import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {test} from "node:test";

test("idle resident prewarm only creates ShellWindows and is disposed with its host", async () => {
  const shell = await readFile(new URL("../ShellSelection.cs", import.meta.url), "utf8");
  const host = await readFile(new URL("../PreviewRequestHost.cs", import.meta.url), "utf8");
  const warm = shell.slice(shell.indexOf("internal void Prewarm()"), shell.indexOf("internal ShellPreviewSelection Read("));
  assert.match(warm, /if \(windows == null\) windows = \(IShellWindows\)Activator\.CreateInstance/);
  assert.doesNotMatch(warm, /TryRead|FindWindowSW|GetCount|\.Item\(/);
  assert.match(host, /if \(!shellPrewarmed && Volatile\.Read\(ref shared->Resident\) != 0\)[^]*?selection\.Prewarm\(\)/);
  assert.match(host, /finally\s*\{[^]*?selection\.Dispose\(\)/);
});
