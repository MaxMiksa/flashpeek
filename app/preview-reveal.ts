// The layout receipt normally wins. Some native surfaces only emit layout
// after mapping; the watchdog lets those surfaces map without certifying paint.
export function deferPreviewReveal(reveal: () => Promise<boolean>, delay = 64) {
  let cancelled = false;
  let pending: Promise<boolean> | undefined;
  const timer = setTimeout(() => { void start().catch(() => {}); }, delay);

  function start() {
    clearTimeout(timer);
    return pending ??= Promise.resolve().then(() => !cancelled && reveal());
  }
  function cancel() { cancelled = true; clearTimeout(timer); }
  return {start, cancel};
}
