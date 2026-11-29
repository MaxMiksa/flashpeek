export const validImage = /^image-[0-9a-f]{64}\.(?:jpg|png)$/;
export const mediaByteLimit = 128 * 1024 * 1024;
const maxDurationMs = 604_800_000;
const audioAsset = /^media\.(?:mp3|wav|m4a|flac|ogg|aac|wma)$/;
const videoAsset = /^media\.(?:mp4|m4v|mov|webm|mkv)$/;

export type OverviewRow = {name: string; directory: boolean; encrypted: boolean; size: number; packed: number; modified: number;
  cloud?: boolean; link?: boolean; partial?: boolean; extractable?: boolean; sizeKnown?: boolean | null};
export type FolderPages = {count: number; total: number};
export type VisualSource = {kind: "svg"} | {kind: "gif" | "webp"; asset: string; width: number; height: number};
export type Overview = {
  kind: "folder" | "zip" | "rar" | "7z"; files: number; folders: number; total: number; bytes: number; packedBytes: number;
  compression: number | null; truncated: boolean; timedOut: boolean; listLimited: boolean; skipped: number;
  entries: OverviewRow[];
};
export type Playback = {kind: "audio" | "video"; asset: string; durationMs: number; width: number; height: number};
export type Raster = {image: string; width: number; height: number; imageWidth?: number; imageHeight?: number};
export type PdfCommand = {revision: number; page: number};
export type PdfFrame = Raster & {page: number};
export const pdfTextLimit = 16_000;
export const pdfTextReplyLimit = 96 * 1024;
type PdfTextFailure = "empty" | "failed" | "invalid" | "timeout";
type PdfTextReply = {status: "ok" | "truncated"; text: string} | {status: PdfTextFailure};

function record(value: unknown): Record<string, unknown> | null {
  return value !== null && typeof value === "object" && !Array.isArray(value) ? value as Record<string, unknown> : null;
}

export function whole(value: unknown, min = 0, max = Number.MAX_SAFE_INTEGER): value is number {
  return typeof value === "number" && Number.isSafeInteger(value) && value >= min && value <= max;
}

export function validPixels(width: unknown, height: unknown, staged = false) {
  const side = staged ? 2048 : 12000;
  return whole(width, 1, side) && whole(height, 1, side) && width * height <= (staged ? 3_000_000 : 50_000_000);
}

export function isRaster(value: unknown): value is Raster {
  const v = record(value);
  if (!v || typeof v.image !== "string" || !validImage.test(v.image) || !validPixels(v.width, v.height)) return false;
  const w = v.width as number, h = v.height as number;
  return v.imageWidth === undefined && v.imageHeight === undefined ? validPixels(w, h, true) :
    whole(v.imageWidth, 1, w) && whole(v.imageHeight, 1, h) && validPixels(v.imageWidth, v.imageHeight, true);
}

export function isOverview(value: unknown): value is Overview {
  const v = record(value);
  if (!v || (v.kind !== "folder" && v.kind !== "zip" && v.kind !== "rar" && v.kind !== "7z") ||
      !Array.isArray(v.entries)) return false;
  const max = v.kind === "folder" ? 5_000 : 50_000;
  if (!whole(v.total, 0, max) || !whole(v.files, 0, v.total) || !whole(v.folders, 0, v.total) ||
      v.files + v.folders !== v.total || !whole(v.bytes) || !whole(v.packedBytes) ||
      !whole(v.skipped, 0, max) || v.entries.length > Math.min(v.kind === "folder" ? max : v.total, 500) ||
      typeof v.truncated !== "boolean" || typeof v.timedOut !== "boolean" || typeof v.listLimited !== "boolean" ||
      v.timedOut && !v.truncated) return false;
  const packed = v.kind === "zip" || v.kind === "rar";
  if (!packed && v.packedBytes !== 0) return false;
  const ratio = packed && v.bytes > 0 && (v.kind === "zip" || !v.truncated) ? 1 - v.packedBytes / v.bytes : null;
  if (ratio === null ? v.compression !== null : typeof v.compression !== "number" || !Number.isFinite(v.compression) ||
      Math.abs(v.compression - ratio) > 1e-9 * Math.max(1, Math.abs(ratio))) return false;
  return validOverviewRows(v.entries, v.kind === "folder", packed, v.bytes, v.packedBytes);
}

function validOverviewRows(rows: unknown[], folder: boolean, packed: boolean, bytes: number, packedBytes: number) {
  return rows.every(row => {
    const e = record(row);
    return e && typeof e.name === "string" && e.name.length > 0 && e.name.length <= 256 &&
      (!folder || !/[\\/]/.test(e.name)) && typeof e.directory === "boolean" && typeof e.encrypted === "boolean" &&
      (packed || !e.encrypted) && whole(e.size, 0, folder ? Number.MAX_SAFE_INTEGER : bytes) &&
      whole(e.packed, 0, packedBytes) && whole(e.modified, -62_135_596_800_000, 253_402_300_799_999) &&
      ["cloud", "link", "partial", "extractable"].every(key => e[key] === undefined || typeof e[key] === "boolean") &&
      (e.sizeKnown == null || typeof e.sizeKnown === "boolean") &&
      (!e.extractable || !folder && !e.directory && !e.encrypted);
  });
}

export function validFolderPages(value: unknown, overview: Overview | undefined): value is FolderPages {
  const v = record(value);
  return overview?.kind === "folder" && overview.entries.length === 500 && !!v &&
    whole(v.total, 501) && v.count === Math.ceil(v.total / 500);
}

export function parseFolderPage(value: unknown, paging: FolderPages, page: number): OverviewRow[] | null {
  return whole(page, 2, paging.count) && Array.isArray(value) &&
    value.length === Math.min(500, paging.total - (page - 1) * 500) &&
    validOverviewRows(value, true, false, 0, 0) ? value : null;
}

export function isVisualSource(value: unknown, body: boolean, raster: boolean): value is VisualSource {
  const v = record(value);
  return !!v && (v.kind === "svg" ? body && !raster && v.asset === undefined :
    raster && (v.kind === "gif" || v.kind === "webp") && v.asset === "visual." + v.kind &&
    validPixels(v.width, v.height, true));
}

export function parseArchiveReply(value: unknown, revision: number) {
  const v = record(value);
  if (!v || v.revision !== revision) return null;
  if (v.status !== "ok" || typeof v.asset !== "string" ||
      !/^archive-item-[0-9a-f]{32}(?:\.[a-z0-9]{1,11})?$/.test(v.asset) ||
      typeof v.name !== "string" || !v.name || v.name.length > 255 || /[\\/:\x00-\x1f]/.test(v.name) ||
      !whole(v.size, 0, 32 * 1024 * 1024)) return "failed" as const;
  return {asset:v.asset, name:v.name, size:v.size};
}

const officeName = /\.(?:docx?|xlsx?|pptx?)$/i;
const openXmlName = /\.(?:docx|xlsx|pptx)$/i;
export function isOfficeMarkdown(value: unknown) {
  const v = record(value);
  return v?.bodyFormat === "office-markdown";
}

export function validOfficeFields(value: unknown) {
  const v = record(value);
  if (!v || typeof v.name !== "string") return false;
  if (isOfficeMarkdown(v))
    return openXmlName.test(v.name) && typeof v.body === "string" && typeof v.truncated === "boolean" &&
      v.editable === undefined && v.saveMode === undefined;
  if (v.bodyFormat !== undefined) return false;
  return !officeName.test(v.name) || (v.body === undefined && v.editable === undefined && v.saveMode === undefined);
}

export function isPlayback(value: unknown, size: unknown): value is Playback {
  const v = record(value);
  if (!v || typeof v.asset !== "string" || !whole(size, 16, mediaByteLimit) || !whole(v.durationMs, 1, maxDurationMs)) return false;
  return v.kind === "audio" ? audioAsset.test(v.asset) && v.width === 0 && v.height === 0 :
    v.kind === "video" && videoAsset.test(v.asset) && validPixels(v.width, v.height, true);
}

export function pageTarget(page: number, count: number, step: -1 | 1) {
  return whole(page, 1, count) && whole(page + step, 1, count) ? page + step : null;
}

export function parsePageReply(value: unknown, command: PdfCommand, count: number): PdfFrame | "failed" | null {
  const v = record(value);
  if (!v || v.revision !== command.revision) return null;
  if (v.status === "failed" || v.status === "invalid") return "failed";
  const page = v.page;
  if (v.status !== "ok" || page !== command.page || !whole(page, 1, count) || v.pageCount !== count ||
      !isRaster(v) || v.imageWidth === undefined || v.imageHeight === undefined) return "failed";
  return {page, image: v.image, width: v.width, height: v.height, imageWidth: v.imageWidth, imageHeight: v.imageHeight};
}

export function parsePdfTextReply(value: unknown, revision: number): PdfTextReply | null {
  const v = record(value);
  if (!v || !whole(revision, 1) || v.revision !== revision) return null;
  const {status, text} = v;
  const fields = Object.keys(v).length;
  if ((status === "ok" || status === "truncated") && fields === 3 &&
      typeof text === "string" && text.length <= pdfTextLimit && text.trim())
    return {status, text};
  if (fields === 2 && (status === "empty" || status === "failed" || status === "invalid" || status === "timeout"))
    return {status};
  return {status:"failed"};
}

export type Transport = {duration: number; time: number; scrubbing: number | null; playing: boolean; ended: boolean;
  muted: boolean; volume: number};
export type TransportEvent = {type: "duration" | "progress" | "scrub" | "seek" | "volume"; value: number} |
  {type: "toggle" | "mute" | "ended"};

export function transport(duration: number): Transport {
  return {duration, time: 0, scrubbing: null, playing: false, ended: false, muted: false, volume: 0.75};
}

export function control(state: Transport, event: TransportEvent): Transport {
  if ("value" in event && !Number.isFinite(event.value)) return state;
  switch (event.type) {
    case "duration": return event.value > 0 && event.value <= maxDurationMs / 1000
      ? {...state, duration:event.value, time:Math.min(state.time, event.value)} : state;
    case "progress": return state.ended ? state : {...state, time:clamp(event.value, state.duration)};
    case "scrub": return {...state, scrubbing:clamp(event.value, state.duration)};
    case "seek": return {...state, time:clamp(event.value, state.duration), scrubbing:null, ended:false};
    case "toggle": return state.ended ? {...state, time:0, playing:true, ended:false} : {...state, playing:!state.playing};
    case "mute": return {...state, muted:!state.muted};
    case "volume": return {...state, volume:clamp(event.value, 1), muted:false};
    case "ended": return {...state, time:state.duration, playing:false, ended:true};
  }
}

function clamp(value: number, max: number) { return Math.min(max, Math.max(0, value)); }

export function mediaTime(seconds: number) {
  const s = Math.max(0, Math.floor(seconds));
  const min = Math.floor(s / 60), tail = (s % 60).toString().padStart(2, "0");
  return min >= 60 ? `${Math.floor(min / 60)}:${(min % 60).toString().padStart(2, "0")}:${tail}` : `${min}:${tail}`;
}
