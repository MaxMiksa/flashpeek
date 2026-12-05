import { rename, unlink, writeFile } from "fs/promises";
import { basename, dirname, join } from "path";
import { boundedJson, notifyRequestChange, optionalStat, requestChanges } from "./request-files.ts";

export type PartOffer = {version:1; session:string; generation:number; kind:"folder" | "archive" | "pdf" | "office" | "media" | "sqlite"};
export type OfficeOperation = "office-slide" | "office-sheet" | "office-doc";
export type PartOperation = "folder-index" | "folder-stats" | "folder-page" | "archive-page" | "pdf-page" | "pdf-thumbnail" | "pdf-text" | OfficeOperation | "media-playback" | "sqlite-table";
const limits = {
  "folder-index": 768*1024, "folder-stats": 768*1024, "folder-page": 768*1024,
  "archive-page": 1024*1024,
  "pdf-page": 4096, "pdf-thumbnail": 4096, "pdf-text": 100*1024,
  "office-slide": 256*1024, "office-sheet": 768*1024, "office-doc": 768*1024, "media-playback": 4096,
  "sqlite-table": 768*1024,
} as const;

// Capability data is not authority. Accept it only within a validated read-only
// snapshot, with the same UUID as its already-authorized staging directory.
export function partOffer(value:unknown, request:string, kind?:string):PartOffer | undefined {
  const v = value as Partial<PartOffer> | null;
  if (v?.version !== 1 || (kind !== "folder" && kind !== "archive" && kind !== "pdf" && kind !== "office" && kind !== "media" && kind !== "sqlite") || kind !== v.kind ||
      !Number.isSafeInteger(v.generation) || v.generation! < 1 || typeof v.session !== "string" ||
      !/^[a-f0-9]{8}-(?:[a-f0-9]{4}-){3}[a-f0-9]{12}$/.test(v.session) ||
      v.session !== basename(dirname(request))) return;
  return {version:1, session:v.session, generation:v.generation!, kind};
}

type Lane = {revision:number; writing:Promise<void>; waiting:boolean};
type Lease = {request:string; offer:PartOffer; lanes:Map<PartOperation,Lane>; thumbnails:Set<number>; mediaReleased?:true};
let active:Lease | undefined;
export function activateSessionParts(request?:string, offer?:PartOffer) {
  if (!active && (!request || !offer)) return;
  const old = active, archive = old?.lanes.get("archive-page");
  if (old?.offer.kind === "media" && offer?.kind === "media" && old.request === request &&
      old.offer.session === offer.session && old.offer.generation === offer.generation) return;
  // Send the cancellation even when the renderer has already switched leases.
  // The terminal marker independently stops brokers that close before it lands.
  if (old && old.request !== request && archive?.waiting)
    cancelArchivePart(old, archive);
  if (old?.offer.kind === "media") releaseMediaPlayback(old);
  const next: Lease | undefined = request && offer ? {request, offer, lanes:new Map(), thumbnails:new Set()} : undefined;
  if (next?.offer.kind === "media" && old?.offer.kind === "media" && next.request === old.request) {
    // A new generation using the same mailbox cannot race the old release's
    // temporary file or have its command overwritten by that release.
    laneFor(next,"media-playback").writing = laneFor(old,"media-playback").writing;
  }
  active = next;
  notifyRequestChange();
}
export function hasSessionParts(request:string) { return active?.request === request; }
export function mediaPlaybackCurrent(request:string) {
  const lease = active;
  return () => !!lease && lease === active && lease.request === request && lease.offer.kind === "media" && !lease.mediaReleased;
}
function laneFor(lease:Lease, op:PartOperation) {
  let lane = lease.lanes.get(op);
  if (!lane) { lane = {revision:0,writing:Promise.resolve(),waiting:false}; lease.lanes.set(op,lane); }
  return lane;
}

// Each lane has a fixed, allowlisted mailbox. Serialize only its atomic writes,
// never its work/reply: a new revision can overtake an in-flight render.
function post(lease:Lease, op:PartOperation, index:number, lane:Lane, revision:number, retiring = false) {
  const current = () => lane.revision === revision && (active === lease || retiring && (active?.request !== lease.request ||
    op === "media-playback" && active.offer.generation !== lease.offer.generation));
  const write = lane.writing.then(async () => {
    if (!current()) return;
    const dir = dirname(lease.request), base = "part-" + op, tmp = join(dir,base + ".tmp");
    if (await optionalStat(tmp)) throw Error("Busy staging mailbox");
    try {
      const {session,generation} = lease.offer;
      const retain = op === "pdf-thumbnail" ? [...lease.thumbnails] : undefined;
      await writeFile(tmp,JSON.stringify({session,generation,operation:op,revision,index,retain}));
      if (current()) await rename(tmp,join(dir,base + ".json"));
    } finally { await unlink(tmp).catch(() => {}); }
  });
  lane.writing = write.catch(() => {});
  return write;
}

function cancelArchivePart(lease:Lease, lane:Lane) {
  lane.waiting = false;
  void post(lease,"archive-page",-1,lane,++lane.revision,true).catch(() => {});
}

function releaseMediaPlayback(lease:Lease) {
  if (lease.mediaReleased) return;
  lease.mediaReleased = true;
  const lane = laneFor(lease,"media-playback");
  lane.waiting = false;
  // Unlike a page render, the source remains pinned after the receipt is read.
  // This command is terminal for the generation, not a retryable cancellation.
  void post(lease,"media-playback",-1,lane,++lane.revision,true).catch(() => {});
}

export function cancelSessionPart(request:string, operation:string) {
  const lease = active, op = operation as PartOperation;
  if (!lease || lease.request !== request) return;
  if (op === "media-playback") {
    if (lease.offer.kind === "media" && !lease.mediaReleased) {
      releaseMediaPlayback(lease);
      notifyRequestChange();
    }
    return;
  }
  const lane = lease.lanes.get(op);
  if (!lane?.waiting) return;
  if (op === "archive-page") {
    cancelArchivePart(lease,lane);
    notifyRequestChange();
    return;
  }
  lane.waiting = false;
  void post(lease,op,-1,lane,++lane.revision).catch(() => {});
  notifyRequestChange();
}

export function releaseSessionPart(request:string, op:"pdf-thumbnail" | OfficeOperation, page?:number) {
  const lease = active, lane = lease?.lanes.get(op);
  if (!lease || lease.request !== request || !lane) return;
  if (op === "pdf-thumbnail") {
    if (page !== undefined) {
      if (!lease.thumbnails.delete(page)) return;
    } else lease.thumbnails.clear();
  }
  lane.waiting = false;
  void post(lease,op,-2,lane,++lane.revision).catch(() => {});
  notifyRequestChange();
}

export async function requestSessionPart(request:string, op:PartOperation, index:number):Promise<unknown> {
  const lease = active;
  if (!lease || lease.request !== request || !Object.prototype.hasOwnProperty.call(limits,op) ||
      op === "media-playback" && lease.mediaReleased ||
      !op.startsWith(lease.offer.kind + "-") || !Number.isSafeInteger(index) || index < 0 || index > 0x7fffffff)
    throw Error("Unavailable session part");
  if (op === "pdf-page") {
    cancelSessionPart(request,"pdf-thumbnail");
    cancelSessionPart(request,"pdf-text");
  }
  if (op === "pdf-thumbnail") {
    lease.thumbnails.add(index);
    if (lease.thumbnails.size > 16) lease.thumbnails.delete(lease.thumbnails.values().next().value!);
  }
  const lane = laneFor(lease,op), revision = ++lane.revision;
  lane.waiting = true;
  notifyRequestChange();
  const current = () => active === lease && lane.revision === revision;
  const reply = join(dirname(request),"part-" + op + "-result.json");
  const changes = requestChanges();
  try {
    await post(lease,op,index,lane,revision);
    const deadline = Date.now() + (op.startsWith("pdf-") || op === "sqlite-table" ? 4500 : 15000);
    while (current() && Date.now() < deadline) {
      if (await optionalStat(reply)) {
        // ReplaceFile can briefly deny opening the previous result on Windows.
        // Retry only transient open/rename races; malformed data still fails closed.
        const v = await boundedJson(reply,limits[op],current).catch((e:{code?:string}) => {
          if (["ENOENT","EBUSY","EACCES","EPERM"].includes(e?.code ?? "")) return null;
          throw e;
        }) as Record<string,unknown> | null;
        if (current() && v?.session === lease.offer.session && v.generation === lease.offer.generation &&
            v.operation === op && v.index === index && v.revision === revision) {
          if (v.status !== "ok") throw Error("Session part " + String(v.status));
          return v.value;
        }
      }
      if (current()) await changes.wait(deadline);
    }
    if (current()) cancelSessionPart(request,op);
    throw Error("Session closed or part timed out");
  } finally {
    if (current()) lane.waiting = false;
    changes.close();
  }
}
