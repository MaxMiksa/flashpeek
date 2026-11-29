import { lstat, mkdir, readFile, rename, rmdir, unlink, writeFile } from "fs/promises";
import { dirname } from "path";

export type OverviewSort = {key:"name" | "size" | "modified"; asc:boolean};
export type PreviewPreferences = {pinHeader:boolean; overviewSort:OverviewSort | null};
const limit = 16 * 1024; // The tray reads the same document.
const pause = (ms:number) => new Promise<void>(resolve => setTimeout(resolve, ms));
let encoder: TextEncoder | undefined;
const utf8 = (value:string) => (encoder ??= new TextEncoder()).encode(value);
const code = (error:unknown) => (error as {code?:string})?.code ?? "";

async function readDocument(path:string) {
  const info = await lstat(path).catch(error => {
    if (error?.code === "ENOENT") return null;
    throw error;
  });
  if (info && (!info.isFile() || info.size < 1 || info.size > limit)) throw Error("Invalid preferences file");
  const raw = info ? await readFile(path, "utf8") : "{}";
  if (info && utf8(raw).length > limit) throw Error("Preferences file too large");
  const json = raw.replace(/^\uFEFF/, "");
  const value = JSON.parse(json);
  if (!value || typeof value !== "object" || Array.isArray(value)) throw Error("Expected preferences object");
  return {raw, value};
}

export async function readPreferences(path:string, legacyPin = false): Promise<PreviewPreferences> {
  const {value} = path ? await readDocument(path) : {value:{}};
  const mode = value.overviewSort;
  return {
    pinHeader:typeof value.pinHeader === "boolean" ? value.pinHeader : legacyPin,
    overviewSort:mode && (mode.key === "name" || mode.key === "size" || mode.key === "modified") &&
      typeof mode.asc === "boolean" ? {key:mode.key, asc:mode.asc} : null,
  };
}

// Patch only our top-level members. In particular, a number outside JS's exact
// range (or any future tray-owned value) survives byte-for-byte.
function patchDocument(raw:string, patch:Partial<PreviewPreferences>) {
  const tokens = /"(?:[^"\\]|\\.)*"|[{}[\]:,]|[^\s{}[\]:,"]+/g;
  const edits: {start:number; end:number; value:string}[] = [];
  const remaining = new Map(Object.entries(patch));
  const members = new Map<string,{start:number;end:number}>();
  let depth = 0, key: string | undefined, start = 0, end = 0, close = 0;
  for (const match of raw.matchAll(tokens)) {
    const token = match[0], at = match.index;
    if (token === "}" || token === "]") depth--;
    if (depth === 1 && key === undefined && token.startsWith('"')) key = JSON.parse(token);
    else if (depth === 1 && key !== undefined && token !== ":" && token !== ",") {
      if (!start) start = at;
      end = at + token.length;
    }
    if (token === "{" || token === "[") depth++;
    if (depth === 1 && token === "," || depth === 0 && token === "}") {
      if (key !== undefined) members.set(key, {start,end});
      key = undefined;
      start = end = 0;
      if (depth === 0) close = at;
    }
  }
  for (const [name,value] of remaining) {
    const span = members.get(name);
    if (span) { edits.push({...span,value:JSON.stringify(value)}); remaining.delete(name); }
  }
  if (remaining.size) edits.push({start:close,end:close,value:(members.size ? "," : "") +
    [...remaining].map(([name,value]) => JSON.stringify(name) + ":" + JSON.stringify(value)).join(",")});
  for (const {start,end,value} of edits.sort((a,b) => b.start - a.start))
    raw = raw.slice(0,start) + value + raw.slice(end);
  return raw;
}

async function lockPreferences(lock:string) {
  for (let attempt = 0; ; attempt++) {
    try { await mkdir(lock); return; }
    catch (error) {
      if (attempt >= 12 || !["EEXIST","EACCES","EPERM","EBUSY"].includes(code(error))) throw error;
      // NSH has no exclusive-open. The native tray exclusively opens this same
      // name as a regular file, which cannot be done while our directory exists.
      const info = await lstat(lock).catch(() => null);
      if (info?.isDirectory() && Date.now() - info.birthtimeMs > 60_000 && info.birthtimeMs > 0)
        await rmdir(lock).catch(() => {});
      await pause(25);
    }
  }
}

export async function writePreferences(path:string, patch:Partial<PreviewPreferences>) {
  if (!path) throw Error("Preferences directory unavailable");
  const lock = path + ".lock", temp = path + ".ui.tmp";
  await mkdir(dirname(path), {recursive:true});
  await lockPreferences(lock);
  try {
    const {raw} = await readDocument(path);
    const bytes = utf8(patchDocument(raw, patch));
    if (bytes.length > limit) throw Error("Preferences file too large");
    await writeFile(temp, bytes);
    for (let attempt = 0; ; attempt++) {
      try { await rename(temp, path); break; }
      catch (error) {
        if (attempt >= 5 || !["EACCES","EPERM","EBUSY"].includes(code(error))) throw error;
        await pause(20);
      }
    }
  } finally {
    await unlink(temp).catch(() => {});
    await rmdir(lock);
  }
}
