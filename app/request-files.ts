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
  // A cross-volume media probe plus bounded copy can run for up to 6.5 s.
  const deadline = Date.now() + 7000;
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

const operations = {
  "archive-entry":[12000, 4096], navigate:[9000, 4096], reload:[9000, 4096],
  "text-chunk":[4500, 1024 * 1024], "video-frame":[7000, 4096], "pdf-page":[3800, 1024],
} as const;

export async function publishReady(request:string) {
  const dir = dirname(request), tmp = join(dir, "ready.tmp");
  try {
    await writeFile(tmp, "dismiss-v1");
    await rename(tmp, join(dir, "ready"));
  } catch (error) {
    await unlink(tmp).catch(() => {});
    throw error;
  }
}

export async function writePinned(request:string, pid:string | null, current:() => boolean = () => true) {
  const dir = dirname(request), target = join(dir,"pinned"), tmp = join(dir,"pinned.tmp");
  if (pid === null) {
    await unlink(target).catch(error => { if (error?.code !== "ENOENT") throw error; });
    return;
  }
  if (!/^[1-9][0-9]{0,9}$/.test(pid) || Number(pid) > 0xFFFFFFFF) throw Error("Invalid runner PID");
  if (!current()) return;
  try {
    await writeFile(tmp,pid);
    if (current()) await rename(tmp,target);
    else await unlink(tmp);
  } catch (error) {
    await unlink(tmp).catch(() => {});
    throw error;
  }
}

export async function requestOperation<T>(request: string, operation: keyof typeof operations, command: object,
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
  const [timeout, limit] = operations[operation], deadline = Date.now() + timeout;
  while (current() && Date.now() < deadline) {
    if (await optionalStat(result)) {
      const reply = parse(await boundedJson(result, limit));
      if (reply !== null) return reply;
    }
    await new Promise<void>(resolve => setTimeout(resolve, 60));
  }
  throw Error("Request timed out");
}
