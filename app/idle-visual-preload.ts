// Idle work is deliberately detached from the request and standby paths.
export function idleVisualPreload(idle:() => boolean, preload:() => Promise<void>, delay = 250) {
  let timer:ReturnType<typeof setTimeout> | undefined;
  let done = false;
  let generation = 0;
  function cancel() { generation++; clearTimeout(timer); timer = undefined; }
  function schedule() {
    cancel();
    if (done || !idle()) return;
    const ticket = generation;
    timer = setTimeout(() => {
      timer = undefined;
      if (!idle() || done) return;
      void Promise.resolve().then(() => {
        if (ticket !== generation || !idle() || done) return;
        done = true;
        return preload();
      }).catch(() => {});
    }, delay);
  }
  return {schedule, cancel};
}
