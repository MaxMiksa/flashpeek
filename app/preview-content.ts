export const validImage = /^image-[0-9a-f]{64}\.(?:jpg|png)$/;
export const mediaByteLimit = 128 * 1024 * 1024;
const maxDurationMs = 604_800_000;
const audioAsset = /^media\.(?:mp3|wav|m4a|flac|ogg|aac|wma)$/;
const videoAsset = /^media\.(?:mp4|m4v|mov|webm|mkv)$/;

export type OverviewRow = {name: string; directory: boolean; encrypted: boolean; size: number; packed: number; modified: number;
  cloud?: boolean; link?: boolean; partial?: boolean; extractable?: boolean; sizeKnown?: boolean | null};
export type FolderPages = {count: number; total: number};
export type VisualSource = {kind: "svg"; staged?:true} | {kind: "gif" | "webp"; asset: string; width: number; height: number; deferred?:true};
export type Overview = {
  kind: "folder" | "zip" | "rar" | "7z"; files: number; folders: number; total: number; bytes: number; packedBytes: number;
  compression: number | null; truncated: boolean; timedOut: boolean; listLimited: boolean; skipped: number;
  entries: OverviewRow[];
};
export type Playback = {kind: "audio" | "video"; asset: string; durationMs: number; width: number; height: number; cover?:true};
export type Raster = {image: string; width: number; height: number; imageWidth?: number; imageHeight?: number};
export type PdfCommand = {revision: number; page: number};
export type PdfFrame = Raster & {page: number};
export type TextAction = "head" | "prev" | "next" | "tail";
export type TextPaging = {totalBytes:number; chunkStart:number; chunkEnd:number;
  hasPrevious:boolean; hasNext:boolean; mode:"head" | "chunk" | "tail"};
export type OfficeImage = {asset:string; width:number; height:number; imageWidth:number; imageHeight:number};
export type OfficeCell = {row:number; column:number; type:"text" | "number" | "date" | "boolean" | "error";
  align:"left" | "center" | "right"; header:boolean; bold:boolean};
export type OfficeMerge = {row:number; column:number; endRow:number; endColumn:number};
export type OfficeSheet = {name:string; columns:{index:number; label:string; widthChars:number}[]; cells:OfficeCell[];
  merges?:OfficeMerge[]};
export type OfficeSlide = {index:number; title:string; snippet:string; frame?:{asset:string; width:number; height:number}};
export type FontSpecimen = {name:string; family:string; weight:number; style:string; hasCjk:boolean};
export const stagedTextLimit = 160 * 1024;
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

export function validPixels(width: unknown, height: unknown, staged: boolean | "video" = false) {
  const side = staged === "video" ? 4096 : staged ? 2048 : 12000;
  const pixels = staged === "video" ? 9_000_000 : staged ? 3_000_000 : 50_000_000;
  return whole(width, 1, side) && whole(height, 1, side) && width * height <= pixels;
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

export const archivePageRows = 500;
export const archiveCatalogLimit = 50_000;
export type ArchivePage = {entries:OverviewRow[]; more:boolean};

export function archivePageOffer(overview?:Overview): boolean {
  return !!overview && overview.kind !== "folder" && overview.entries.length === archivePageRows &&
    overview.listLimited && overview.total > archivePageRows && !overview.timedOut;
}

export function parseArchivePage(value:unknown, overview:Overview, page:number, extractable:boolean): ArchivePage | null {
  const v = record(value);
  if (!archivePageOffer(overview) || !whole(page,2,archiveCatalogLimit / archivePageRows) || !v ||
      typeof v.more !== "boolean" || !Array.isArray(v.entries) || !whole(v.entries.length,1,archivePageRows)) return null;
  const start = (page - 1) * archivePageRows;
  const end = start + v.entries.length;
  if (v.more && (v.entries.length !== archivePageRows || end >= archiveCatalogLimit) ||
      !v.more && end < overview.total ||
      !overview.truncated && (end !== Math.min(start + archivePageRows,overview.total) || v.more !== (end < overview.total)))
    return null;
  const packed = overview.kind === "zip" || overview.kind === "rar";
  const max = overview.truncated ? Number.MAX_SAFE_INTEGER : overview.bytes;
  const maxPacked = packed ? overview.truncated ? Number.MAX_SAFE_INTEGER : overview.packedBytes : 0;
  if (!validOverviewRows(v.entries,false,packed,max,maxPacked) || v.entries.some(e => e.extractable &&
      (!extractable || overview.truncated || e.link || e.size > 32 * 1024 * 1024 || e.packed > 32 * 1024 * 1024))) return null;
  return {entries:v.entries,more:v.more};
}

export function archiveScrollNearEnd(offset:number, viewport:number, content:number): boolean {
  return offset > 0 && viewport > 0 && content > viewport && content - offset - viewport <= viewport;
}

export function isVisualSource(value: unknown, body: boolean, raster: boolean): value is VisualSource {
  const v = record(value);
  return !!v && (v.kind === "svg" ? body && !raster && v.asset === undefined && (v.staged === undefined || v.staged === true) :
    raster && (v.deferred === undefined || v.deferred === true) && (v.kind === "gif" || v.kind === "webp") && v.asset === "visual." + v.kind &&
    validPixels(v.width, v.height, true));
}

export function parseArchiveReply(value: unknown, revision: number) {
  const v = record(value);
  if (!v || v.revision !== revision) return null;
  if (v.status !== "ok" || typeof v.asset !== "string" ||
      !/^archive-item-[0-9a-f]{32}(?:\.[a-z0-9]{1,11})?$/.test(v.asset) ||
      typeof v.name !== "string" || !v.name || v.name.length > 255 || /[\\/:\x00-\x1f]/.test(v.name) ||
      !whole(v.size, 0, 32 * 1024 * 1024)) return "failed" as const;
  if (v.prefixBytes !== undefined && (!whole(v.prefixBytes, 1, 160 * 1024) || v.prefixBytes >= v.size ||
      v.previewRequest !== undefined)) return "failed" as const;
  const entry = {asset:v.asset, name:v.name, size:v.size,
    ...(typeof v.prefixBytes === "number" ? {prefixBytes:v.prefixBytes} : {})};
  if (v.previewRequest === undefined) return entry;
  return typeof v.previewRequest === "string" && /^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/.test(v.previewRequest)
    ? {...entry, previewRequest:v.previewRequest} : "failed" as const;
}

const officeName = /\.(?:docx?|xlsx?|pptx?)$/i;
function boundedOfficeBody(body:unknown) {
  // Both the opening snapshot and later fragments share the broker's UTF-8 budget.
  return typeof body === "string" && body.length <= stagedTextLimit &&
    (body.length * 3 <= stagedTextLimit || new TextEncoder().encode(body).length <= stagedTextLimit);
}
export function isOfficeMarkdown(value: unknown) {
  const v = record(value);
  return v?.bodyFormat === "office-markdown";
}

export function validOfficeFields(value: unknown, firstSlide = 1) {
  const v = record(value);
  if (!v || typeof v.name !== "string") return false;
  if (!validHints(v.officeImages, 16, /\.docx$/i, imageHint) ||
      !validHints(v.officeSheets, 64, /\.xlsx?$/i, sheetHint) ||
      !validHints(v.officeSlides, 256, /\.pptx?$/i, (slide, index) =>
        slide.index === index + firstSlide && shortText(slide.title, 160) && shortText(slide.snippet, 240) &&
        (slide.frame === undefined || (/\.pptx$/i.test(v.name as string) && slideFrame(slide.frame))))) return false;
  if (isOfficeMarkdown(v))
    return officeName.test(v.name) && boundedOfficeBody(v.body) && typeof v.truncated === "boolean" &&
      v.editable === undefined && v.saveMode === undefined && v.visualSource === undefined;
  if (v.bodyFormat !== undefined) return false;
  return !officeName.test(v.name) || (v.body === undefined && v.editable === undefined && v.saveMode === undefined);

  function validHints(value:unknown, max:number, ext:RegExp, validate:(hint:Record<string, unknown>, index:number) => boolean) {
    return value === undefined || (isOfficeMarkdown(v) && ext.test(v!.name as string) &&
      records(value, max, validate));
  }
}

function shortText(value:unknown, max:number) { return typeof value === "string" && value.length <= max; }
function records(value:unknown, max:number, validate:(v:Record<string, unknown>, index:number) => boolean) {
  return Array.isArray(value) && value.length <= max && value.every((item, index) => {
    const v = record(item);
    return v !== null && validate(v, index);
  });
}
function slideFrame(value:unknown) {
  const f = record(value);
  return !!f && typeof f.asset === "string" && /^image-[a-f0-9]{64}\.png$/.test(f.asset) &&
    whole(f.width,1,1024) && whole(f.height,1,1024);
}
function imageHint(v:Record<string, unknown>) {
  return v.imageWidth !== undefined && v.imageHeight !== undefined && isRaster({...v,image:v.asset});
}
function sheetHint(v:Record<string, unknown>) {
  return shortText(v.name, 120) && records(v.columns, 64, (col, index) =>
    col.index === index + 1 && typeof col.label === "string" && /^[A-Z]{1,2}$/.test(col.label) &&
    typeof col.widthChars === "number" && col.widthChars >= 1 && col.widthChars <= 255) && records(v.cells, 120 * 64, cell =>
    whole(cell.row, 1, 120) && whole(cell.column, 1, (v.columns as unknown[]).length) &&
    /^(?:text|number|date|boolean|error)$/.test(String(cell.type)) &&
    /^(?:left|center|right)$/.test(String(cell.align)) && typeof cell.header === "boolean" && typeof cell.bold === "boolean") &&
    (v.merges === undefined || validSheetMerges(v.merges, (v.columns as unknown[]).length));
}
function validSheetMerges(value:unknown, width:number) {
  const seen: OfficeMerge[] = [];
  return records(value, 256, merge => {
    const { row, column, endRow, endColumn } = merge;
    if (!whole(row, 1, 120) || !whole(column, 1, width) || !whole(endRow, row, 120) ||
        !whole(endColumn, column, width) || row === endRow && column === endColumn ||
        seen.some(span => span.row <= endRow && span.endRow >= row && span.column <= endColumn && span.endColumn >= column))
      return false;
    seen.push({row, column, endRow, endColumn});
    return true;
  });
}

export function isFontSpecimen(value:unknown): value is FontSpecimen {
  const v = record(value);
  return !!v && shortText(v.name, 513) && shortText(v.family, 256) && whole(v.weight, 1, 1000) &&
    shortText(v.style, 40) && typeof v.hasCjk === "boolean";
}

export function isTextPaging(value:unknown, total:unknown): value is TextPaging {
  const v = record(value);
  return !!v && whole(total, stagedTextLimit + 1) && v.totalBytes === total &&
    whole(v.chunkStart, 0, total - 1) && whole(v.chunkEnd, v.chunkStart + 1, total) &&
    v.chunkEnd - v.chunkStart <= stagedTextLimit + 4 &&
    v.hasPrevious === (v.chunkStart > 0) && v.hasNext === (v.chunkEnd < total) &&
    (v.mode === "head" && v.chunkStart === 0 || v.mode === "tail" && v.chunkEnd === total || v.mode === "chunk");
}

export function parseTextReply(value:unknown, revision:number, total:number, action:TextAction) {
  const v = record(value);
  if (!v || v.revision !== revision) return null;
  if (v.status === "end" || v.status === "changed" || v.status === "busy" || v.status === "invalid" ||
      v.status === "unavailable" || v.status === "invalid-text" || v.status === "timeout") return {status:v.status} as const;
  if (v.status !== "ok" || typeof v.body !== "string" || v.body.length > stagedTextLimit ||
      typeof v.encoding !== "string" || !/^[a-z\d-]{1,24}$/i.test(v.encoding) ||
      !isTextPaging(v.textPaging,total) || v.textPaging.mode !== (action === "head" || action === "tail" ? action : "chunk"))
    return {status:"invalid"} as const;
  return {status:"ok", body:v.body, encoding:v.encoding, paging:v.textPaging} as const;
}

export type VideoFrame = Omit<Raster,"image"> & {asset:string; positionMs:number; frameTime100ns:number;
  nextPositionMs?:number; clipboardStatus?:"ok" | "busy" | "failed"};

export function parseVideoFrame(value:unknown, revision:number, positionMs:number, durationMs:number,
  copying:boolean): VideoFrame | "failed" | null {
  const v = record(value);
  if (!v || v.revision !== revision) return null;
  if (v.status !== "ok" || typeof v.asset !== "string" || !/^video-frame-[0-9a-f]{32}\.jpg$/.test(v.asset) ||
      v.positionMs !== positionMs || !whole(v.frameTime100ns, 0, maxDurationMs * 10_000) ||
      v.nextPositionMs !== undefined && !whole(v.nextPositionMs, positionMs + 1, durationMs) ||
      !validPixels(v.width, v.height) || v.imageWidth === undefined || v.imageHeight === undefined ||
      !imageHint({...v,asset:"image-" + "0".repeat(64) + ".jpg"}) ||
      (copying ? v.clipboardStatus !== "ok" && v.clipboardStatus !== "busy" && v.clipboardStatus !== "failed" :
        v.clipboardStatus !== undefined)) return "failed";
  return v as unknown as VideoFrame;
}

export function adjacentFrame(positionMs:number, durationMs:number, direction:-1 | 1, frame?:VideoFrame) {
  if (direction === -1) {
    const previous = frame ? Math.ceil(frame.frameTime100ns / 10_000) - 1 : positionMs - 1;
    return previous >= 0 ? previous : null;
  }
  return frame ? frame.nextPositionMs ?? null : positionMs < durationMs ? positionMs : null;
}

export function isPlayback(value: unknown, size: unknown): value is Playback {
  const v = record(value);
  if (!v || typeof v.asset !== "string" || !whole(size, 16, mediaByteLimit) || !whole(v.durationMs, 1, maxDurationMs)) return false;
  if (v.cover !== undefined && (v.cover !== true || v.kind !== "video")) return false;
  return v.kind === "audio" ? audioAsset.test(v.asset) && v.width === 0 && v.height === 0 :
    v.kind === "video" && videoAsset.test(v.asset) && validPixels(v.width, v.height, "video");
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

export function byteLabel(bytes: number) {
  const units = ["B", "KiB", "MiB", "GiB", "TiB", "PiB"];
  let i = 0;
  while (bytes >= 1024 && i < units.length - 1) { bytes /= 1024; i++; }
  return `${i === 0 ? bytes : bytes.toFixed(1)} ${units[i]}`;
}
