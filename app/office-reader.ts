import { stagedTextLimit, validOfficeFields, whole } from "./preview-content.ts";
import type { OfficeDirectory } from "./office-directory.ts";
import { checkOfficeAssets, type OfficeAssets } from "./office-assets.ts";
import { releaseSessionPart, requestSessionPart } from "./session-parts.ts";

export type OfficeFragment = OfficeAssets & {body:string; more:boolean};
export type OfficePage = {index:number; content?:OfficeFragment; failed?:true};
const lanes = {pptx:"office-slide",xlsx:"office-sheet",docx:"office-doc"} as const;
const manifestKey = {pptx:"officeSlides",xlsx:"officeSheets",docx:"officeImages"} as const;
export const sheetStride = 1024;
export function sheetIndex(sheet:number, window:number) { return sheet * sheetStride + window + 1; }

export function validOfficeIndex(dir:OfficeDirectory, index:number) {
  return whole(index,1,dir.count * (dir.kind === "xlsx" ? sheetStride : 1));
}

export function officePosition(dir:OfficeDirectory, page:OfficePage) {
  const sheets = dir.kind === "xlsx", offset = sheets ? (page.index - 1) % sheetStride : page.index - 1;
  return {group:sheets ? Math.floor((page.index - 1) / sheetStride) : offset, offset,
    previous:offset > 0, next:sheets ? !!page.content?.more && offset < sheetStride - 1 :
      page.index < dir.count && (dir.kind === "pptx" || !!page.content?.more)};
}

// Never take paths from the body: only assets in this part's independently
// checked manifest are ever resolved by the read-only Markdown renderer.
export async function readOfficeFragment(dir:OfficeDirectory, index:number, value:unknown,
    request:string, current:() => boolean):Promise<OfficeFragment> {
  const v = value as {body?:unknown; more?:unknown; assets?:OfficeAssets} | null;
  if (!current() || !validOfficeIndex(dir,index) || !v || typeof v !== "object" || Array.isArray(v) ||
      Object.keys(v).some(key => !["body","assets","more"].includes(key)) ||
      typeof v.body !== "string" || v.body.length > stagedTextLimit || typeof v.more !== "boolean" ||
      !v.assets || typeof v.assets !== "object" || Array.isArray(v.assets) ||
      Object.keys(v.assets).some(key => key !== manifestKey[dir.kind])) throw Error("Invalid Office fragment");
  const assets = {...v.assets};
  if ((assets.officeSlides?.length ?? 0) > 1 || (assets.officeSheets?.length ?? 0) > 1 ||
      !validOfficeFields({name:"part." + dir.kind,body:v.body,truncated:false,bodyFormat:"office-markdown",...assets},index))
    throw Error("Invalid Office assets");
  await checkOfficeAssets(assets,request,current,true);
  if (!current()) throw Error("Office reader closed");
  return {body:v.body,more:v.more,...assets};
}

// The snapshot owns page one; only ONE additional fragment has a lease.
// A new positive command replaces the lane's previous revision/lease. Going
// back to the snapshot (or disposing the reader) needs an explicit release.
export function officeReader(dir:OfficeDirectory, request:string, first:OfficeFragment,
    publish:(page:OfficePage) => void, fetch = requestSessionPart, release = releaseSessionPart) {
  const op = lanes[dir.kind];
  let serial = 0, live = true, selected = 1, leased = false, failed = false;
  function drop() {
    if (leased) { leased = false; release(request,op); }
  }
  return {
    async select(index:number) {
      if (!live || !validOfficeIndex(dir,index) || index === selected && !failed) return;
      const mine = ++serial, current = () => live && mine === serial;
      selected = index;
      failed = false;
      if (index === 1) { publish({index,content:first}); drop(); return; }
      publish({index}); // Unmount offscreen native surfaces before requesting their replacement.
      leased = true;
      try {
        const value = await fetch(request,op,index);
        const content = await readOfficeFragment(dir,index,value,request,current);
        if (current()) publish({index,content});
      } catch {
        if (current()) { failed = true; drop(); publish({index,failed:true}); }
      }
    },
    close() { live = false; ++serial; drop(); },
  };
}
