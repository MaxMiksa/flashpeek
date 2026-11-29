import { lstat, readFile, rename, unlink, writeFile } from "fs/promises";
import { dirname, join } from "path";

export function optionalStat(file: string) {
  return lstat(file).catch(error => {
    if (error?.code !== "ENOENT") throw error;
    return null;
  });
}

export async function requestCancelled(request: string) {
  return (await optionalStat(join(dirname(request), "cancelled")))?.isFile() === true;
}

export async function waitForRequest(request: string, current: () => boolean) {
  const status = await optionalStat(request);
  if (!current() || !status || !status.isFile() || status.size !== 0) return status;
  const marker = await optionalStat(join(dirname(request), "preparing"));
  if (!marker?.isFile() || marker.size !== 0) {
    if (await requestCancelled(request) || !await optionalStat(request)) return null;
    throw Error("Invalid staging marker");
  }
  const deadline = Date.now() + 3300;
  for (;;) {
    const [cancelled, next] = await Promise.all([requestCancelled(request), optionalStat(request)]);
    if (!current() || cancelled || !next) return null;
    if (!next.isFile() || next.size > 0 || Date.now() >= deadline) return next;
    await new Promise<void>(resolve => setTimeout(resolve, 16));
  }
}

export async function boundedJson(file: string, maxBytes: number): Promise<unknown> {
  const info = await lstat(file);
  if (!info.isFile() || !info.size || info.size > maxBytes) throw Error("Invalid staged JSON");
  const value = await readFile(file, "utf8");
  if (value.length > maxBytes) throw Error("Staged JSON exceeded bounds");
  return JSON.parse(value.replace(/^\uFEFF/, ""));
}

export async function requestOperation<T>(request: string, operation: "archive-entry" | "navigate" | "reload", command: object,
    parse: (reply: unknown) => T | null, current: () => boolean) {
  const dir = dirname(request);
  const file = join(dir, operation + ".json"), tmp = join(dir, operation + ".tmp");
  const result = join(dir, operation + "-result.json");
  if (await optionalStat(file) || await optionalStat(tmp) || !current()) throw Error("Request is busy");
  try {
    await writeFile(tmp, JSON.stringify(command));
    if (!current()) throw Error("Request closed");
    await rename(tmp, file);
  } catch (error) {
    await unlink(tmp).catch(() => {});
    throw error;
  }
  const deadline = Date.now() + (operation === "archive-entry" ? 5000 : 9000);
  while (current() && Date.now() < deadline) {
    if (await optionalStat(result)) {
      const reply = parse(await boundedJson(result, 4096));
      if (reply !== null) return reply;
    }
    await new Promise<void>(resolve => setTimeout(resolve, 60));
  }
  throw Error("Request timed out");
}
