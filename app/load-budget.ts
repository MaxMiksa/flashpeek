const MiB = 1024 * 1024;
const imageBudget = 192 * MiB;
const heavyAsset = 24 * MiB;

// Hosts limit the body independently. This budget limits native highlighting
// even on complete files that are still safe to edit and save.
export function skipHighlighting(body: string) {
  if (body.length > 64 * 1024) return true;
  let start = 0, lines = 1;
  while (start <= body.length) {
    const end = body.indexOf("\n", start);
    if ((end < 0 ? body.length : end) - start > 2048) return true;
    if (end < 0) return false;
    if (++lines > 1500) return true;
    start = end + 1;
  }
  return false;
}

type AssetKind = "image" | "pdf-body" | "pdf-thumbnail" | "office" | "media" | "nested-media";
const bitmapCost = (width:number,height:number) => Math.ceil(width * height * 8) + 64 * 1024;

// Conservative cumulative exposure in this Runner, not a measurement of RSS.
// Native textures may outlive their view (including across a heavy -> light swap).
export class ImageBudget {
  private entries = new Set<string>();
  private bytes = 0;
  private heavyAssets = 0;
  private categories = new Map<AssetKind, {keys:Set<string>; bytes:number}>();

  account(kind:AssetKind, key:string, width:number, height:number, extraBytes = 0) {
    if (!(width > 0 && height > 0 && Number.isFinite(width * height))) return;
    let group = this.categories.get(kind);
    if (!group) this.categories.set(kind, group = {keys:new Set(),bytes:0});
    // Saturating each bucket bounds the ledger itself. At saturation the
    // pressure decision is already irreversible for this runner's lifetime.
    if (group.bytes >= imageBudget || group.keys.has(key)) return;
    group.keys.add(key);
    const cost = bitmapCost(width,height) + extraBytes;
    group.bytes += cost;
    if (cost >= heavyAsset) this.heavyAssets++;
  }
  estimate(kind:AssetKind) {
    const group = this.categories.get(kind);
    return {count:group?.keys.size ?? 0, bytes:group?.bytes ?? 0};
  }
  shouldRecycleOnHide() {
    let bytes = 0;
    for (const group of this.categories.values()) bytes += group.bytes;
    // NSH releases window graphics on hide. Give ordinary closes a warm
    // reopen; IdleReplacement retires the idle Runner if no request arrives.
    // Keep a cumulative backstop and leave the live bitmap allowance intact.
    return bytes >= imageBudget || this.heavyAssets >= 3;
  }

  reserve(key: string, width: number, height: number, kind:AssetKind = "image") {
    if (this.entries.has(key)) return true;
    // One BGRA bitmap and one GPU copy. This is a conservative app-level
    // allowance, not a substitute for the runtime's own lease-aware cache.
    const cost = bitmapCost(width,height);
    if (this.bytes > 0 && this.bytes + cost > imageBudget) return false;
    this.entries.add(key);
    this.bytes += cost;
    this.account(kind,key,width,height);
    return true;
  }
}
export const runnerBudget = new ImageBudget();
