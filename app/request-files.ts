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

// NSH 0.7.2 has no fs.watch. A Windows directory change hint comes in over the
// existing runner channel. It carries no path, data or authority. Coalesce all
// hints during a read into one retry; a dropped hint only costs one slow tick.
const subscribers = new Set<() => void>();
export function notifyRequestChange() { for (const wake of subscribers) wake(); }
export function onRequestChange(wake: () => void) {
  subscribers.add(wake);
  return () => { subscribers.delete(wake); };
}
export function requestChanges() {
  let pending = false, resume:(() => void) | undefined;
  const wake = () => { if (resume) resume(); else pending = true; };
  subscribers.add(wake);
  return {
    wait(deadline:number) {
      if (pending) { pending = false; return Promise.resolve(); }
      return new Promise<void>(resolve => {
        const timer = setTimeout(() => resume?.(), Math.max(0, Math.min(240, deadline - Date.now())));
        resume = () => { clearTimeout(timer); resume = undefined; resolve(); };
      });
    },
    close() { subscribers.delete(wake); resume?.(); },
  };
}

export async function waitForRequest(request: string, current: () => boolean) {
  const changes = requestChanges();
  try {
    const [cancelled, status] = await Promise.all([requestCancelled(request), optionalStat(request)]);
    if (!current() || cancelled) return null;
    if (!status || !status.isFile() || status.size !== 0) return status;
    const marker = await optionalStat(join(dirname(request), "preparing"));
    if (!marker?.isFile() || marker.size !== 0) {
      const [cancelled, present] = await Promise.all([requestCancelled(request), optionalStat(request)]);
      if (cancelled || !present) return null;
      throw Error("Invalid staging marker");
    }
    // A cross-volume media probe plus bounded copy can run for up to 6.5 s.
    const deadline = Date.now() + 7000;
    for (;;) {
      const [cancelled, next] = await Promise.all([requestCancelled(request), optionalStat(request)]);
      if (!current() || cancelled || !next) return null;
      if (!next.isFile() || next.size > 0 || Date.now() >= deadline) return next;
      await changes.wait(deadline);
    }
  } finally { changes.close(); }
}

export async function boundedJson(file: string, maxBytes: number, current = () => true): Promise<unknown> {
  const info = await lstat(file);
  if (!current() || !info.isFile() || !info.size || info.size > maxBytes) throw Error("Invalid staged JSON");
  const value = await readFile(file, "utf8");
  if (!current() || value.length > maxBytes) throw Error("Staged JSON exceeded bounds or request closed");
  return JSON.parse(value.replace(/^\uFEFF/, ""));
}

const operations = {
  "child-open":[22000,256],
  "archive-entry":[12000, 4096], navigate:[9000, 4096], reload:[9000, 4096],
  "text-chunk":[4500, 1024 * 1024], "video-frame":[7000, 4096], "pdf-page":[3800, 1024],
} as const;

export function saveReply(value:unknown, revision:number) {
  const reply = value as {revision?:unknown; status?:unknown} | null;
  if (reply?.revision !== revision) return null;
  const status = reply.status;
  return status === "saved" || status === "conflict" || status === "limit" || status === "invalid" ? status : "error";
}

export async function publishReady(request:string, current:() => boolean = () => true) {
  const dir = dirname(request), tmp = join(dir, "ready.tmp");
  try {
    // Prepare the atomic receipt concurrently, but never expose ready before
    // the launcher has its presented marker. Wait for both before cleanup.
    const outcomes = await Promise.allSettled([writeFile(join(dir, "presented"), ""), writeFile(tmp, "dismiss-v1")]);
    for (const outcome of outcomes) if (outcome.status === "rejected") throw outcome.reason;
    if (current()) await rename(tmp, join(dir, "ready"));
    else await unlink(tmp);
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
  const changes = requestChanges();
  try {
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
        const value = await boundedJson(result, limit, current);
        if (!current()) throw Error("Request closed");
        const reply = parse(value);
        if (reply !== null) return reply;
      }
      await changes.wait(deadline);
    }
    throw Error("Request timed out");
  } finally { changes.close(); }
}
