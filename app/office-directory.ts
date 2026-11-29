import { isOfficeMarkdown, whole } from "./preview-content.ts";

export type OfficeKind = "pptx" | "xlsx" | "docx";
export type OfficeDirectory = {kind:OfficeKind; names:string[]; count:number; more?:boolean};

// Called only after ordinary snapshot validation. The advertised capability
// cannot turn another preview (in particular an editable body) into a reader.
export function officeDirectory(file:{name:string; body?:string; bodyFormat?:string; editable?:boolean; saveMode?:string;
    visualSource?:unknown; ext?:unknown; officeParts?:unknown}):OfficeDirectory | undefined {
  const entry = file.officeParts as Partial<OfficeDirectory> | null;
  if (!entry || !isOfficeMarkdown(file) || typeof file.body !== "string" || file.editable !== undefined ||
      file.saveMode !== undefined || file.visualSource !== undefined) return;
  const kind = entry.kind;
  if ((kind !== "pptx" && kind !== "xlsx" && kind !== "docx") ||
      kind !== /\.(pptx|xlsx|docx)$/i.exec(file.name)?.[1].toLowerCase() || file.ext !== undefined &&
      (typeof file.ext !== "string" || file.ext.toLowerCase() !== kind)) return;
  if (!whole(entry.count,1,kind === "pptx" ? 256 : kind === "xlsx" ? 64 : 1024) ||
      !Array.isArray(entry.names) || (entry.names.length !== entry.count &&
        !(kind === "docx" && entry.names.length === 0)) ||
      !entry.names.every(s => typeof s === "string" && s.length <= 240) ||
      entry.more !== undefined && typeof entry.more !== "boolean") return;
  return {kind,count:entry.count,names:entry.names,more:entry.more};
}
