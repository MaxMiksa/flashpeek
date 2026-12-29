import { Buffer } from "buffer";
import { entryImageSize } from "./staged-entry.ts";

export const notebookBytes = 4 * 1024 * 1024;
const imageChars = 512 * 1024;
export type NotebookOutput = {kind:"text" | "error" | "stdout" | "stderr"; text:string} |
  {kind:"image"; src:string; width:number; height:number};
export type NotebookCell = {kind:"markdown" | "code"; source:string; count:number | null; outputs:NotebookOutput[]};
export type Notebook = {language:string; cells:NotebookCell[]; total:number; limited:boolean; skipped:boolean};
type Result = {content:Notebook} | {code:"invalid-notebook" | "notebook-limit"};

function record(v:unknown):Record<string,unknown> {
  return v !== null && typeof v === "object" && !Array.isArray(v) ? v as Record<string,unknown> : {};
}

// Bound allocations for deeply nested or very wide JSON before calling JSON.parse.
function tooComplex(source:string) {
  let depth = 0, tokens = 0, scanned = 0, quoted = false;
  const syntax = /["\\,{}\[\]]/g;
  for (let m; (m = syntax.exec(source));) {
    if (++scanned > 192_000) return true;
    const c = m[0];
    if (quoted && c === "\\") syntax.lastIndex++;
    else if (c === '"') quoted = !quoted;
    else if (!quoted) {
      if (++tokens > 96_000) return true;
      if (c === "[" || c === "{") { if (++depth > 64) return true; }
      else if (c === "]" || c === "}") depth--;
    }
  }
  return false;
}

// PNG/APNG share a signature. Do not pass animated frames to the image decoder.
function stillPng(bytes:Uint8Array) {
  const v = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (v.getUint32(8) !== 13) return false;
  for (let p = 8; p + 12 <= bytes.length;) {
    const n = v.getUint32(p), tag = v.getUint32(p + 4);
    if (n > bytes.length - p - 12 || tag === 0x6163544c || tag === 0x6663544c || tag === 0x66644154) return false;
    p += n + 12;
    if (tag === 0x49454e44) return !n && p === bytes.length;
  }
  return false;
}

export function parseNotebook(source:string):Result {
  if (source.length > notebookBytes || tooComplex(source)) return {code:"notebook-limit"};
  let doc:Record<string,unknown>;
  try { doc = record(JSON.parse(source.replace(/^\uFEFF/, ""))); } catch { return {code:"invalid-notebook"}; }
  if (doc.nbformat !== 4 || !Array.isArray(doc.cells)) return {code:"invalid-notebook"};
  const metadata = record(doc.metadata);
  const language = record(metadata.language_info).name ?? record(metadata.kernelspec).language;
  const book:Notebook = {language:typeof language === "string" ? language.slice(0,48).replace(/[\u0000-\u001f\u007f-\u009f\u202a-\u202e\u2066-\u2069]/g,"") : "",
    cells:[],total:doc.cells.length,limited:doc.cells.length > 200,skipped:false};
  let remainingText = 128 * 1024, remainingImages = 2 * imageChars, remainingPixels = 6_000_000, remainingOutputs = 192;

  // Both strings and line arrays are legal. Never join an unbounded array first.
  function collect(value:unknown, limit:number, clip:boolean):string | undefined {
    const parts = typeof value === "string" ? [value] : value;
    if (!Array.isArray(parts)) return;
    let s = "";
    for (const part of parts) {
      if (typeof part !== "string") return;
      if (part.length > limit - s.length) {
        book.limited = true;
        return clip ? (s + part.slice(0,limit-s.length)).slice(0,Math.max(0,limit-1)) + (limit ? "…" : "") : undefined;
      }
      s += part;
    }
    return s;
  }
  function text(value:unknown,max = 8192) {
    let s = collect(value,Math.min(max,remainingText),true) ?? "";
    const lines = s.split(/\r\n|\r|\n/,129);
    if (lines.length > 128) { s = lines.slice(0,128).join("\n") + "…"; book.limited = true; }
    remainingText -= s.length;
    return s;
  }
  function output(v:Record<string,unknown>):NotebookOutput | undefined {
    if (v.output_type === "stream") return {kind:v.name === "stderr" ? "stderr" : "stdout",text:text(v.text)};
    if (v.output_type === "error") return {kind:"error",text:[text(v.ename,128),text(v.evalue,1024)].filter(Boolean).join(": ")};
    if (v.output_type !== "display_data" && v.output_type !== "execute_result") return;
    const data = record(v.data);
    for (const ext of ["png","jpeg"] as const) {
      const mime = "image/" + ext;
      if (data[mime] === undefined) continue;
      const encoded = collect(data[mime],Math.min(imageChars,remainingImages),false);
      if (!encoded) continue;
      const b64 = encoded.replace(/[ \r\n\t]/g,"");
      if (!b64 || b64.length % 4 || !/^[a-zA-Z0-9+/]+={0,2}$/.test(b64)) continue;
      const bytes = Buffer.from(b64,"base64"), size = entryImageSize(bytes,ext);
      if (!size) { book.skipped = true; continue; }
      if (ext === "png" && !stillPng(bytes)) continue;
      if (size.width * size.height > remainingPixels) { book.limited = true; continue; }
      remainingImages -= b64.length;
      remainingPixels -= size.width * size.height;
      return {kind:"image",src:"data:" + mime + ";base64," + b64,...size};
    }
    if (data["text/plain"] !== undefined) return {kind:"text",text:text(data["text/plain"])};
  }
  for (const item of doc.cells.slice(0,200)) {
    const c = record(item), kind = c.cell_type;
    if (kind !== "markdown" && kind !== "code") { book.skipped = true; continue; }
    const count = c.execution_count;
    const cell:NotebookCell = {kind,source:text(c.source),outputs:[],
      count:typeof count === "number" && Number.isSafeInteger(count) && count >= 0 ? count : null};
    if (kind === "code" && Array.isArray(c.outputs)) {
      const n = Math.min(c.outputs.length,16,remainingOutputs);
      if (n < c.outputs.length) book.limited = true;
      remainingOutputs -= n;
      for (const raw of c.outputs.slice(0,n)) {
        const safe = output(record(raw));
        if (safe) cell.outputs.push(safe);
        else book.skipped = true;
      }
    }
    book.cells.push(cell);
  }
  return {content:book};
}
