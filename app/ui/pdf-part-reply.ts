import { parsePageReply, parsePdfTextReply } from "../preview-content.ts";

// The common transport has already matched the envelope. The PDF payload is
// still untrusted: re-use the v1 raster allowlist, dimensions and page checks.
export function pdfPartFrame(value:unknown, page:number, count:number, thumbnail:boolean) {
  if (!value || typeof value !== "object" || "revision" in value) return "failed";
  const frame = parsePageReply({...value,revision:1},{revision:1,page},count);
  if (!frame || frame === "failed" || thumbnail && (frame.imageWidth! > 176 || frame.imageHeight! > 208))
    return "failed";
  return frame;
}

export function pdfPartText(value:unknown) {
  if (!value || typeof value !== "object" || "revision" in value) return {status:"failed"} as const;
  return parsePdfTextReply({...value,revision:1},1) ?? {status:"failed"} as const;
}

// A v1 pdfTextPage host can echo the requested page in its reply. Do not
// accept that extra field for document-wide requests or for a different page.
export function legacyPdfText(value:unknown, revision:number, page?:number) {
  if (page === undefined || !value || typeof value !== "object" || !("page" in value))
    return parsePdfTextReply(value,revision);
  const {page:echo,...rest} = value;
  return echo === page ? parsePdfTextReply(rest,revision) : null;
}
