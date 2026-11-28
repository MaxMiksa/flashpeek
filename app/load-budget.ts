const MiB = 1024 * 1024;
const imageBudget = 192 * MiB;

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

export function validPixels(width: unknown, height: unknown, staged = false) {
  const side = staged ? 2048 : 12000;
  return typeof width === "number" && typeof height === "number" &&
    Number.isSafeInteger(width) && Number.isSafeInteger(height) &&
    width > 0 && height > 0 && width <= side && height <= side &&
    width * height <= (staged ? 3_000_000 : 50_000_000);
}

export class ImageBudget {
  private entries = new Set<string>();
  private bytes = 0;

  reserve(key: string, width: number, height: number) {
    if (this.entries.has(key)) return true;
    // One BGRA bitmap and one GPU copy. This is a conservative app-level
    // allowance, not a substitute for the runtime's own lease-aware cache.
    const cost = width * height * 8 + 64 * 1024;
    if (this.bytes > 0 && this.bytes + cost > imageBudget) return false;
    this.entries.add(key);
    this.bytes += cost;
    return true;
  }
}
