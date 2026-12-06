// Layout can authorize the launcher to show the window, but it does not
// acknowledge presentation. Keep a fallback for surfaces that deliver neither
// layout nor a frame while hidden.
export function deferPreviewReveal(reveal: () => Promise<void>, delay = 120) {
  let cancelled = false;
  let pending: Promise<void> | undefined;
  const timer = setTimeout(() => { void start(); }, delay);

  function start() {
    clearTimeout(timer);
    return pending ??= Promise.resolve().then(() => {
      if (!cancelled) return reveal();
    });
  }

  function cancel() {
    cancelled = true;
    clearTimeout(timer);
  }

  function laidOut({width,height}: {width:number;height:number}) {
    if (width > 0 && height > 0) void start();
  }

  return { start, laidOut, cancel };
}
