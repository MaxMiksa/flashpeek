// A hidden Windows surface may not deliver a frame. Prefer the normal paint
// callback, but give it a bounded head start so visibility cannot depend on it.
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

  return { start, cancel };
}
