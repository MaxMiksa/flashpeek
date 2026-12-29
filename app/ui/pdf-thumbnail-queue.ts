/** Admit the first viewport immediately. Only moving viewports debounce. */
export class PdfThumbnailQueue {
  private epoch = 0;
  private idle = false;
  private running = false;
  private lastViewport = -Infinity;
  private timer?: ReturnType<typeof setTimeout>;
  private readonly next: () => number | undefined;
  private readonly render: (page:number, current:() => boolean) => Promise<void>;

  private readonly interrupt?: () => void;

  constructor(next:() => number | undefined, render:(page:number, current:() => boolean) => Promise<void>, interrupt?:() => void) {
    this.next = next;
    this.render = render;
    this.interrupt = interrupt;
  }

  cancel() {
    this.epoch++;
    if (this.running) this.interrupt?.();
    this.idle = false;
    clearTimeout(this.timer);
  }

  immediate() {
    clearTimeout(this.timer);
    this.idle = true;
    this.pump();
  }

  viewport(first:boolean, now = Date.now()) {
    const rapid = !first && now - this.lastViewport < 120;
    this.lastViewport = now;
    if (rapid) this.settle();
    else { this.cancel(); this.immediate(); }
  }

  settle() {
    this.cancel();
    this.timer = setTimeout(() => { this.idle = true; this.pump(); }, 140);
  }

  private pump() {
    if (!this.idle || this.running) return;
    const page = this.next();
    if (page === undefined) return;
    this.running = true;
    const epoch = this.epoch;
    void this.render(page, () => epoch === this.epoch).finally(() => {
      this.running = false;
      this.pump();
    });
  }
}

export function nextThumbnail(visible:readonly number[], needed:(p:number) => boolean, rendered:(p:number) => boolean) {
  return visible.find(p => needed(p) && rendered(p)) ?? visible.find(needed);
}

/** Do not overlap commands in pdf-page.json. If the user chose the very
 * page already being rendered, promote that result instead of requesting it twice. */
export async function foregroundPage<T>(page:number, inFlight:{page:number;reply:Promise<T>} | undefined,
    current:() => boolean, fetch:(p:number) => Promise<T>) {
  if (inFlight) {
    try {
      const reply = await inFlight.reply;
      if (current() && inFlight.page === page) return reply;
    } catch { /* The foreground command can retry after the broker drains. */ }
  }
  return current() ? fetch(page) : undefined;
}
