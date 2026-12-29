import { OffscreenCanvas } from "nsh";
import { Buffer } from "buffer";

export async function pdfThumbnail(src:string, page:{width:number;height:number}, current:() => boolean) {
  if (!current()) return;
  const factor = Math.min(176 / page.width, 208 / page.height);
  const width = Math.max(1, Math.round(page.width * factor)), height = Math.max(1, Math.round(page.height * factor));
  const canvas = new OffscreenCanvas(width,height);
  canvas.getContext("2d").drawImage(src,0,0,width,height);
  const blob = await canvas.convertToBlob({scale:1});
  if (!current()) return;
  const bytes = await blob.arrayBuffer();
  if (!current()) return;
  if (bytes.byteLength > 256 * 1024) throw Error("Thumbnail exceeded byte budget");
  return "data:image/png;base64," + Buffer.from(bytes).toString("base64");
}
