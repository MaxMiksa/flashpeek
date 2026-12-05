export const videoHandoffProgressMs = 40;
export const videoHandoffTimeoutMs = 3000;
const motion = 0.005; // Ignore clock jitter; this isn't a frame-rate assumption.
const clockSlack = 0.25; // Progress is async; reject the old timeline after a backward seek.

type Result = {time:number} | {stalled:true};
type Clock = {
  now:() => number; after:(callback:() => void, ms:number) => number; clear:(id:number) => void;
  paint:(callback:() => void) => number; cancelPaint:(id:number) => void;
};
type Attempt = {target:number; started:number; last?:number; first?:number; timer:number; paint?:number};

export function videoPlaybackHandoff(clock:Clock, finish:(result:Result) => void) {
  let attempt:Attempt | undefined, buffering = false;

  function cancel() {
    const previous = attempt;
    attempt = undefined;
    if (!previous) return;
    clock.clear(previous.timer);
    if (previous.paint !== undefined) clock.cancelPaint(previous.paint);
  }

  return {
    start(target:number) {
      cancel();
      const next:Attempt = {target,started:clock.now(),timer:clock.after(() => {
        if (attempt !== next) return;
        cancel();
        // Never expose an old texture on an elapsed timer alone. Leave the
        // last still on screen and let the transport offer Play again.
        finish({stalled:true});
      },videoHandoffTimeoutMs)};
      attempt = next;
    },
    cancel,
    buffering(value:boolean) {
      buffering = value;
      if (!value || !attempt) return;
      if (attempt.paint !== undefined) clock.cancelPaint(attempt.paint);
      attempt.paint = attempt.first = attempt.last = undefined;
    },
    progress(time:number) {
      const next = attempt;
      if (!next || buffering || !Number.isFinite(time) || time < next.target ||
          time > next.target + (clock.now() - next.started) / 1000 + clockSlack ||
          (next.last !== undefined && time < next.last)) return;
      next.last = time;
      next.first ??= time;
      if (next.paint !== undefined || time - next.first < motion || time - next.target < motion) return;
      // Windows reports the media clock, not a transferred bitmap. Give its
      // render loop two opportunities to paint after plausible forward motion.
      next.paint = clock.paint(() => {
        if (attempt !== next || buffering) return;
        next.paint = clock.paint(() => {
          if (attempt !== next || buffering || next.last === undefined) return;
          cancel();
          finish({time:next.last});
        });
      });
    },
    acceptsEnd(duration:number) {
      if (!attempt) return true;
      // A true end is possible before two progress samples on a short clip
      // or a seek near EOF. Don't let an older timeline end a fresh seek.
      return (attempt.last ?? attempt.target) >= duration - clockSlack ||
        attempt.target + (clock.now() - attempt.started) / 1000 >= duration;
    },
  };
}
