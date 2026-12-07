// A layout and content receipt are distinct from an actual presented frame.
// Hidden surfaces may not deliver a frame (or even a receipt), so both waits
// have bounded fallbacks. Only the launcher handoff is allowed to show.
export function deferPreviewReveal(reveal: () => Promise<void>) {
  let cancelled = false, offered = false, layout = false, content = false, graceElapsed = false;
  let frame: number | undefined;
  let resolve!:() => void, reject!:(error:unknown) => void;
  const pending = new Promise<void>((ok,fail) => { resolve = ok; reject = fail; });
  void pending.catch(() => {});
  const grace = setTimeout(() => { graceElapsed = true; if (layout && content) offer(); },160);
  const deadline = setTimeout(offer,220);

  function clear() {
    clearTimeout(grace); clearTimeout(deadline);
    if (frame !== undefined) cancelAnimationFrame(frame);
    frame = undefined;
  }
  function offer() {
    if (cancelled || offered) return;
    offered = true;
    clear();
    void Promise.resolve().then(() => { if (!cancelled) return reveal(); }).then(resolve,reject);
  }
  function check() {
    if (cancelled || offered || !layout || !content) return;
    if (graceElapsed) { offer(); return; }
    if (frame === undefined) frame = requestAnimationFrame(() => { frame = undefined; offer(); });
  }
  function laidOut({width,height}: {width:number;height:number}) {
    if (width > 0 && height > 0) { layout = true; check(); }
  }
  function contentReady() { content = true; check(); }
  function start() { contentReady(); return pending; }
  function cancel() { if (!cancelled) { cancelled = true; clear(); resolve(); } }
  return { start, contentReady, laidOut, cancel };
}
