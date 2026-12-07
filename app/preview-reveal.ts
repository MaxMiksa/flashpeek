// Do not wait for animation frames while hidden: Windows may not deliver them.
export function deferPreviewReveal(reveal: () => Promise<void>, delay = 120) {
  let cancelled = false, layout = false, content = false;
  let pending: Promise<void> | undefined;
  const timer = setTimeout(() => { void start().catch(() => {}); }, delay);

  function start() {
    clearTimeout(timer);
    return pending ??= Promise.resolve().then(() => {
      if (!cancelled) return reveal();
    });
  }
  function check() { if (layout && content) void start().catch(() => {}); }
  function laidOut({width,height}: {width:number;height:number}) {
    if (width > 0 && height > 0) { layout = true; check(); }
  }
  function contentReady() { content = true; check(); }
  function cancel() { cancelled = true; clearTimeout(timer); }
  return {start, contentReady, laidOut, cancel};
}
