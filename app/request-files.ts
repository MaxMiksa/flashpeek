import { lstat } from "fs/promises";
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
