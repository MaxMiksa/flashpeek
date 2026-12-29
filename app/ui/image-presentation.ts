import { lstat } from "fs/promises";

/** Switch surfaces only after the replacement has decoded. "poster" and
 * "animationOnly" are one-way fallbacks (no retry loop on bad assets). */
export type ImagePhase = "still" | "warming" | "playing" | "poster" | "animationOnly" | "failed";

export function imagePhase(phase:ImagePhase, event:"enhance" | "stillError" | "animationLoad" | "animationError",
    hasAnimation:boolean): ImagePhase {
  if (event === "enhance" && phase === "still" && hasAnimation) return "warming";
  if (event === "animationLoad" && phase === "warming") return "playing";
  if (event === "animationError") {
    if (phase === "warming" || phase === "playing") return "poster";
    if (phase === "animationOnly") return "failed";
  }
  if (event === "stillError") {
    if (phase === "still" || phase === "warming") return hasAnimation ? "animationOnly" : "failed";
    if (phase === "poster") return "failed";
  }
  return phase;
}

// Only a regular, bounded, atomically published session asset can be mounted.
// Legacy hosts already have it; built-in hosts stage it after the still is ready.
export async function animationAvailable(path:string, current:() => boolean, wait:boolean) {
  const deadline = Date.now() + 5000;
  for (let delay = 32; current(); delay = Math.min(320,delay * 2)) {
    try {
      const info = await lstat(path);
      return current() && info.isFile() && info.size > 0 && info.size <= 32 * 1024 * 1024;
    } catch (error) {
      if ((error as {code?:string}).code !== "ENOENT" || !wait || Date.now() >= deadline || !current()) return false;
    }
    await new Promise<void>(resolve => setTimeout(resolve,delay));
  }
  return false;
}
