import { dirname, join } from "path";
import { checkAssets } from "./load-generation.ts";
import { optionalStat } from "./request-files.ts";
import type { OfficeImage, OfficeSheet, OfficeSlide } from "./preview-content.ts";

export type OfficeAssets = {officeImages?:OfficeImage[]; officeSheets?:OfficeSheet[]; officeSlides?:OfficeSlide[]};

// Both the initial snapshot and a later fragment take this path, after the
// manifest's names/dimensions have passed validOfficeFields. Never follow links.
export async function checkOfficeAssets(next:OfficeAssets, request:string, current:() => boolean, windowed = false) {
  const root = dirname(dirname(request));
  if (next.officeSlides?.some(page => page.frame)) {
    next.officeSlides = await checkAssets(next.officeSlides,current,async page => {
      if (!page.frame) return page;
      const info = await optionalStat(join(root,page.frame.asset)).catch(() => null);
      return info?.isFile() && info.size > 0 && info.size <= 4 * 1024 * 1024 ? page : {...page,frame:undefined};
    });
  }
  if (next.officeImages) {
    const sizes = await checkAssets(next.officeImages,current,async image => {
      const info = await optionalStat(join(root,image.asset));
      return info?.isFile() && info.size > 0 && info.size <= 12 * 1024 * 1024 ? info.size : 0;
    });
    // Match the producer's decoded-pixel and encoded-byte budget even for
    // externally supplied manifests. Missing/over-budget images keep alt text.
    let bytes = 24 * 1024 * 1024, pixels = 20_000_000;
    next.officeImages = next.officeImages.filter((image,i) => {
      if (!sizes[i] || !windowed) return !!sizes[i];
      const cost = image.imageWidth * image.imageHeight;
      if (sizes[i] > bytes || cost > pixels) return false;
      bytes -= sizes[i]; pixels -= cost;
      return true;
    });
  }
}
