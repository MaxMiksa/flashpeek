type Rect = [number, number, number, number];
type Bounds = {origin:{x:number;y:number}; size:{width:number;height:number}};
type Monitor = {bounds: Bounds; visibleBounds: Bounds; scaleFactor: number};

export type Direction = "previous" | "next";
export type Navigable = Record<Direction, boolean>;
export type ExplorerSelection = {position:number; count:number};

export function isExplorerSelection(value: unknown): value is ExplorerSelection {
  if (!value || typeof value !== "object" || Array.isArray(value)) return false;
  const {position, count} = value as ExplorerSelection;
  return Object.keys(value).length === 2 && Number.isInteger(count) && count >= 2 && count <= 4096 &&
    Number.isInteger(position) && position >= 1 && position <= count;
}

export function matchesExplorerReplacement(from: ExplorerSelection | undefined, next: ExplorerSelection | undefined,
    direction?: Direction, steps = 1) {
  if (!from || !next) return from === next && steps === 1;
  if (next.count !== from.count) return false;
  if (!direction) return steps === 1 && next.position === from.position;
  if (!Number.isInteger(steps) || steps < 1 || steps >= from.count) return false;
  const offset = direction === "next" ? steps : -steps;
  return next.position === (from.position - 1 + offset + from.count) % from.count + 1;
}

// The field is private to the bundled Explorer broker, never a host/CLI capability.
export function explorerSelectionFrom(value: unknown, request: string, nested: boolean) {
  if (value === undefined || nested || !/(?:^|\/)requests\/windows\/(?:v2\/(?:sessions\/)?)?[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}\/request\.previewreq$/
    .test(request.replace(/\\/g, "/"))) return undefined;
  if (!isExplorerSelection(value)) throw Error("Invalid Explorer selection");
  return value;
}

export function isNavigable(value: unknown): value is Navigable {
  const flags = value as Partial<Navigable> | null;
  return !!flags && typeof flags.previous === "boolean" && typeof flags.next === "boolean";
}

export function videoSeekTarget(time:number, duration:number, direction:-1 | 1) {
  return Math.max(0, Math.min(duration, time + direction * 5));
}

export function navigationKeys(flags: Navigable | undefined, state: {editing:boolean; input:boolean; pdf:boolean; slides?:boolean; video?:boolean; zoomed:boolean}) {
  const bindings: Record<string, Direction> = {};
  if (!flags || state.editing || state.input) return bindings;
  for (const [key, direction] of [["left", "previous"], ["right", "next"]] as const) {
    if (!flags[direction]) continue;
    bindings["alt+" + key] = direction;
    if (!state.pdf && !state.slides && !state.video && !state.zoomed) bindings[key] = direction;
  }
  return bindings;
}

export function hasUnsavedDraft(draft?: {value:string; saved:string; pending?:unknown}) {
  return !!draft && (!!draft.pending || draft.value !== draft.saved);
}

// One relative target, not a queue of key events. Each step is still the v1
// host operation, so even an external host never receives an unchecked path.
export function createNavigationIntent() {
  let remaining = 0;
  return {
    press(direction: Direction) {
      remaining = Math.max(-4095, Math.min(4095, remaining + (direction === "next" ? 1 : -1)));
    },
    take(flags: Navigable | undefined, busy: boolean, protectedDraft: boolean): Direction | undefined {
      if (protectedDraft) remaining = 0;
      if (busy || !remaining) return;
      const direction = remaining > 0 ? "next" : "previous";
      if (!flags?.[direction]) { remaining = 0; return; }
      remaining += direction === "next" ? -1 : 1;
      return direction;
    },
    failed(direction: Direction) {
      // If the dispatched step did not move, cancel out one opposite press.
      // Do not retry further steps past a failed or unavailable neighbor.
      remaining = direction === "next" ? Math.min(0, remaining + 1) : Math.max(0, remaining - 1);
    },
    clear() { remaining = 0; },
  };
}

export function canReloadDraft(draft: {value:string; status:string; pending?:unknown} | undefined, confirmed: string | undefined) {
  return !!draft && !draft.pending && draft.status === "conflict" && draft.value === confirmed;
}

export function replacementReply(value: unknown, revision: number, explorerNavigationCount?: number):
    {request:string; steps?:number} | "unavailable" | "failed" | null {
  const reply = value as {revision?:unknown; status?:unknown; request?:unknown; steps?:unknown} | null;
  if (reply?.revision !== revision) return null;
  const {status, request, steps} = reply;
  if (status === "unavailable" && steps === undefined) return "unavailable";
  if (status !== "ok" || typeof request !== "string" || !/^[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}$/.test(request))
    return "failed";
  if (steps === undefined) return {request};
  return typeof steps === "number" && Number.isInteger(steps) && steps >= 2 &&
    explorerNavigationCount !== undefined && steps < explorerNavigationCount ? {request, steps} : "failed";
}

// A host's syntax hint cannot override a recognized filename extension.
export function configExtension(name: string, hint?: string) {
  const supported = /^(?:jsonc?|ya?ml|toml|ini)$/;
  const actual = /\.([^.]+)$/.exec(name.toLowerCase())?.[1];
  if (actual && supported.test(actual)) return actual;
  const normalized = typeof hint === "string" ? hint.toLowerCase().replace(/^\./, "") : "";
  return supported.test(normalized) ? normalized : "";
}

function rect(value: unknown): value is Rect {
  return Array.isArray(value) && value.length === 4 &&
    value.every(n => Number.isInteger(n) && Math.abs(n) < 1_000_000) && value[2] > value[0] && value[3] > value[1];
}

export function launchMonitor<T extends Monitor>(raw: string | undefined, displays: T[]) {
  if (!raw || raw.length > 256) return;
  try {
    const {bounds:b, workArea:w} = JSON.parse(raw);
    if (!rect(b) || !rect(w) || w[0] < b[0] || w[1] < b[1] || w[2] > b[2] || w[3] > b[3]) return;
    let best: {display:T; score:number} | undefined;
    for (const display of displays) {
      const {bounds, visibleBounds:v, scaleFactor:s} = display;
      if (!(s > 0)) continue;
      const extent = Math.abs(bounds.size.width * s - (b[2] - b[0])) +
        Math.abs(bounds.size.height * s - (b[3] - b[1]));
      // On mixed-DPI Windows, NSH may express desktop origin and local size
      // in different coordinate spaces. Match native pixel size first.
      if (extent > 5) continue;
      const distance = (x:number,y:number) => Math.abs(x - b[0]) + Math.abs(y - b[1]);
      const origin = Math.min(distance(bounds.origin.x, bounds.origin.y),
        distance(bounds.origin.x * s, bounds.origin.y * s));
      const work = Math.abs(v.size.width * s - (w[2] - w[0])) + Math.abs(v.size.height * s - (w[3] - w[1]));
      const score = origin + extent + work;
      if (!best || score < best.score) best = {display, score};
    }
    if (best) {
      const { bounds, scaleFactor:s } = best.display;
      return {display:best.display, work:{origin:{x:bounds.origin.x + (w[0] - b[0]) / s,
        y:bounds.origin.y + (w[1] - b[1]) / s}, size:{width:(w[2] - w[0]) / s, height:(w[3] - w[1]) / s}}};
    }
  } catch { /* Ignore stale/malformed native hints. */ }
}

export type Match = {start: number; end: number};
function literalPattern(query: string) {
  return query && query.length <= 512 ? new RegExp(query.replace(/[.*+?^$\x7b}()|[\]\\]/g, "\\$&"), "giu") : null;
}

export function findMatches(text: string, query: string): Match[] {
  const pattern = literalPattern(query);
  return pattern ? Array.from(text.matchAll(pattern), hit => ({start:hit.index!, end:hit.index! + hit[0].length})) : [];
}

export function catalogMatches<T>(items: readonly T[], label: (item:T) => string, query:string) {
  const pattern = literalPattern(query);
  const rows: {index:number; end:number}[] = [];
  let count = 0;
  if (pattern) for (let index = 0; index < items.length; index++) {
    const n = label(items[index]).match(pattern)?.length ?? 0;
    if (n) rows.push({index,end:count += n});
  }
  return {count, row(match:number) {
    let start = 0, end = rows.length;
    while (start < end) {
      const middle = (start + end) >>> 1;
      if (match < rows[middle].end) end = middle; else start = middle + 1;
    }
    return rows[start]?.index ?? -1;
  }};
}

export function cycleMatch(index: number, count: number, step: 1 | -1) {
  return count ? (index + step + count) % count : 0;
}

export function parseDelimited(body: string, separator: "," | "\t") {
  const rows: string[][] = [];
  let row: string[] = [], field = "", quoted = false, endedQuote = false;
  body = body.replace(/^\uFEFF/, "");
  function flushField() { row.push(field); field = ""; endedQuote = false; }
  for (let i = 0; i < body.length; i++) {
    const c = body[i];
    if (quoted) {
      if (c !== '"') field += c;
      else if (body[i + 1] === '"') { field += '"'; i++; }
      else { quoted = false; endedQuote = true; }
    } else if (c === separator || c === "\n" || c === "\r") {
      flushField();
      if (c !== separator) {
        if (c === "\r" && body[i + 1] === "\n") i++;
        rows.push(row); row = [];
      }
    } else if (endedQuote) return null;
    else if (!field && c === '"') quoted = true;
    else if (c === '"') return null;
    else field += c;
    if (row.length > 256 || rows.length > 25_000) return null;
  }
  if (quoted) return null;
  if (row.length || field || endedQuote) { flushField(); rows.push(row); }
  if (!rows.length) return null;
  const columns = rows.reduce((max, line) => Math.max(max, line.length), 0);
  if (columns > 256) return null;
  const headers = rows.shift()!;
  return {headers:Array.from({length:columns}, (_, i) => headers[i] ?? ""), rows};
}

// One immutable body revision per open document. Cache invalid parses too, but
// never use the save/ack revision: typing in manual-save mode doesn't change it.
export function delimitedRevision(separator: "," | "\t") {
  let revision: string | undefined, value: ReturnType<typeof parseDelimited>;
  const parse = (body:string) => {
    if (revision !== body) {
      value = parseDelimited(body, separator);
      revision = body;
    }
    return value;
  };
  return Object.assign(parse, {clear() { revision = undefined; value = null; }});
}

export function isNewVersion(candidate: unknown, current: string): candidate is string {
  const parse = (s: unknown) => typeof s === "string" && s.length <= 80 &&
    /^(0|[1-9]\d{0,8})\.(0|[1-9]\d{0,8})\.(0|[1-9]\d{0,8})(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?$/.exec(s);
  const a = parse(candidate), b = parse(current);
  if (!a || !b) return false;
  for (let i = 1; i <= 3; i++) if (a[i] !== b[i]) return Number(a[i]) > Number(b[i]);
  if (!a[4] || !b[4]) return !a[4] && !!b[4];
  const left = a[4].split("."), right = b[4].split(".");
  for (let i = 0; i < Math.min(left.length, right.length); i++) {
    const l = left[i], r = right[i];
    if (l === r) continue;
    const ln = /^\d+$/.test(l), rn = /^\d+$/.test(r);
    if (ln && rn) return l.length === r.length ? l > r : l.length > r.length;
    if (ln !== rn) return !ln;
    return l > r;
  }
  return left.length > right.length;
}
