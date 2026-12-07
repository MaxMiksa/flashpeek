import { rename, unlink, writeFile } from "fs/promises";
import { join } from "path";

export function standbyMilliseconds(raw?:string) {
  return raw && /^\d+$/.test(raw) ? Math.min(5000, Number(raw)) : 2500;
}

export function warmMarker(root:string, pid:string, resident = false) {
  return namedMarker(root,pid,resident ? "resident-" : "warm-");
}

export function primedMarker(root:string, pid:string) {
  return namedMarker(root,pid,"primed-");
}

function namedMarker(root:string, pid:string, prefix:string) {
  if (!root || !/^[1-9]\d{0,9}$/.test(pid) || Number(pid) > 0xffffffff) return undefined;
  const marker = join(root, prefix + pid), temp = marker + ".tmp";
  return {
    async publish(current:() => boolean) {
      try {
        await writeFile(temp, pid);
        if (current()) await rename(temp, marker);
      } finally {
        await unlink(temp).catch(() => {});
      }
    },
    async remove() {
      await unlink(marker).catch(error => { if (error?.code !== "ENOENT") throw error; });
    },
  };
}

// Serialize marker I/O so an in-flight close cannot recreate a marker after a
// second instance has removed it. Invalidation and timer cancellation are synchronous.
export function createWarmStandby(delay:number, marker:Promise<ReturnType<typeof warmMarker>>, quit:() => void,
    residentMarker = marker) {
  let generation = 0, timer:ReturnType<typeof setTimeout> | undefined;
  let pending = Promise.resolve(), owned:ReturnType<typeof warmMarker>;
  function cancel() {
    generation++;
    clearTimeout(timer);
    timer = undefined;
    return pending = pending.then(async () => {
      await owned?.remove();
      owned = undefined;
    }).catch(() => {});
  }
  function enter(idle:() => boolean, underPressure = false, resident = false) {
    const ticket = generation;
    const current = () => generation === ticket && idle();
    pending = pending.then(async () => {
      if (!current()) return;
      const files = delay > 0 && (resident || !underPressure) ? await (resident ? residentMarker : marker) : undefined;
      if (!current()) return;
      if (!files) { quit(); return; }
      owned = files;
      try { await files.publish(current); }
      catch { if (current()) quit(); return; }
      if (!current()) return;
      if (resident) return;
      timer = setTimeout(() => {
        if (!current()) return;
        const expiring = generation + 1;
        void cancel().then(() => { if (generation === expiring && idle()) quit(); });
      }, delay);
    });
    return pending;
  }
  return {cancel, enter};
}
