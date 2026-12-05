import { lstat, rename, unlink, writeFile } from "fs/promises";
import { dirname, join } from "path";
import { adjacentFrame, parseVideoFrame, type VideoFrame } from "../preview-content.ts";
import { boundedJson, notifyRequestChange, optionalStat, requestChanges } from "../request-files.ts";

type FrameCommand = {revision:number; positionMs:number; copyToClipboard?:true};
type Command = FrameCommand | {revision:number; cancel:true};
type Job = {command:Command; resolve?:(frame:VideoFrame) => void; reject?:(error:unknown) => void};

// Only the latest job is retained. Serialize mailbox publication, not the
// worker's decode: the host can cancel a running revision once it sees the next.
export function videoFrameLane(request:string, durationMs:number) {
  const dir = dirname(request), file = join(dir,"video-frame.json"), tmp = join(dir,"video-frame.tmp");
  const result = join(dir,"video-frame-result.json");
  let revision = 0, latest:Job | undefined, pumping = false, mayBeWorking = false;
  const unavailable = () => Error("Video frame unavailable");

  function replace(job?:Job) {
    latest?.reject?.(unavailable());
    latest = job;
    if (pumping) notifyRequestChange();
    else if (job) void pump();
  }

  async function pump() {
    pumping = true;
    const changes = requestChanges();
    try {
      while (latest) {
        const job = latest, {command} = job, current = () => latest === job;
        const deadline = Date.now() + 7000;
        try {
          // Current hosts claim the command with an atomic move. Keep one
          // mailbox write at a time for older hosts that read then delete it.
          while (current() && (await optionalStat(file) || await optionalStat(tmp))) {
            if (Date.now() >= deadline) throw unavailable();
            await changes.wait(Math.min(deadline,Date.now() + 25));
          }
          if (!current()) continue;
          try {
            await writeFile(tmp,JSON.stringify(command));
            if (!current()) continue;
            if ("positionMs" in command) mayBeWorking = true;
            await rename(tmp,file);
          } finally { await unlink(tmp).catch(() => {}); }
          if ("cancel" in command) { mayBeWorking = false; continue; }

          while (current() && Date.now() < deadline) {
            const value = await boundedJson(result,4096,current).catch(error => {
              if (error?.code === "ENOENT") return null;
              throw error;
            });
            if (!current()) break;
            const frame = parseVideoFrame(value,command.revision,command.positionMs,durationMs,!!command.copyToClipboard);
            if (frame !== null) {
              mayBeWorking = false;
              if (frame === "failed") throw unavailable();
              const info = await lstat(join(dir,frame.asset));
              if (!current()) break;
              if (!info.isFile() || !info.size || info.size > 12 * 1024 * 1024) throw unavailable();
              job.resolve?.(frame);
              break;
            }
            await changes.wait(deadline);
          }
          if (current() && Date.now() >= deadline) throw unavailable();
        } catch (error) {
          if (current()) job.reject?.(error);
        } finally { if (current()) latest = undefined; }
      }
    } finally {
      changes.close();
      pumping = false;
    }
  }

  return {
    read(positionMs:number, copy = false) {
      const command:FrameCommand = {revision:++revision,positionMs,...(copy ? {copyToClipboard:true as const} : {})};
      return new Promise<VideoFrame>((resolve,reject) => replace({command,resolve,reject}));
    },
    cancel(tellHost = false) {
      replace(tellHost && mayBeWorking ? {command:{revision:++revision,cancel:true}} : undefined);
    },
  };
}

type Direction = -1 | 1;
type Cursor = {positionMs:number; reference?:VideoFrame; debt:number; paintSeek:boolean; running:boolean};
const maxStepDebt = 4;

export function pausedVideoFrames(durationMs:number, lane:ReturnType<typeof videoFrameLane>, callbacks:{
  show:(frame:VideoFrame, kind:"seek" | "step" | "copy") => void;
  busy:(value:boolean) => void;
  boundary:(direction:Direction) => void;
  error:(kind:"step" | "copy") => void;
}) {
  let cursor:Cursor | undefined;
  const make = (positionMs:number, paintSeek = false):Cursor => ({positionMs,paintSeek,debt:0,running:false});

  async function run(work:Cursor, copy = false) {
    if (work.running) return;
    work.running = true;
    callbacks.busy(true);
    try {
      if (copy) {
        const frame = await lane.read(work.reference?.positionMs ?? work.positionMs,true);
        if (cursor !== work) return;
        // Preserve the exact sample's timing/position for the next step.
        callbacks.show(frame,"copy");
      } else if (!work.reference && (work.paintSeek || work.debt)) {
        const frame = await lane.read(work.positionMs);
        if (cursor !== work) return;
        work.reference = frame;
        if (work.paintSeek) callbacks.show(frame,"seek");
      }
      while (cursor === work && work.reference && work.debt !== 0) {
        const direction:Direction = work.debt > 0 ? 1 : -1;
        work.debt -= direction;
        const previous = work.reference;
        const target = adjacentFrame(work.positionMs,durationMs,direction,previous);
        if (target !== null) {
          const next = await lane.read(Math.min(durationMs,target));
          if (cursor !== work) return;
          // A leading edit gap can make a request before the first PTS return
          // the first sample again. Never present it as a successful step.
          if ((next.frameTime100ns - previous.frameTime100ns) * direction > 0) {
            work.reference = next;
            callbacks.show(next,"step");
            continue;
          }
          // Reversals may have arrived while this request was in flight.
          if (work.debt * direction < 0) continue;
        }
        work.debt = 0;
        callbacks.boundary(direction);
      }
    } catch {
      if (cursor === work) {
        if (copy) callbacks.error("copy");
        else {
          if (work.debt || !work.paintSeek || work.reference) callbacks.error("step");
          work.debt = 0;
        }
      }
    } finally {
      work.paintSeek = false;
      work.running = false;
      if (cursor === work) {
        // Copy can be in flight when the first repeat arrives.
        if (work.debt) void run(work);
        else callbacks.busy(false);
      }
    }
  }

  return {
    seek(positionMs:number) { void run(cursor = make(positionMs,true)); },
    step(positionMs:number, direction:Direction) {
      const work = cursor ??= make(positionMs);
      // Coalesce repeats/reversals while one frame decodes. Bound the tail so
      // releasing a held key doesn't leave seconds of work behind.
      work.debt = Math.max(-maxStepDebt,Math.min(maxStepDebt,work.debt + direction));
      void run(work);
    },
    copy(positionMs:number) { void run(cursor ??= make(positionMs),true); },
    reset(tellHost = false) {
      cursor = undefined;
      lane.cancel(tellHost);
      callbacks.busy(false);
    },
  };
}
