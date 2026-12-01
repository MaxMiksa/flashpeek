type Size = {width:number; height:number};
type Pan = {x:number; y:number};
export type PdfViewPosition = {page:number; zoom:number; pan:Pan};

export const pdfZoom = (value:number) => Math.max(1,Math.min(5,value));

export function pdfPan(view:Size, page:Size, totalZoom:number, pan:Pan):Pan {
  const fit = Math.min(view.width / page.width,view.height / page.height);
  const x = Math.max(0,(page.width * fit * totalZoom - view.width) / 2);
  const y = Math.max(0,(page.height * fit * totalZoom - view.height) / 2);
  return {x:Math.min(x,Math.max(-x,pan.x)),y:Math.min(y,Math.max(-y,pan.y))};
}

// A second reload may capture the bookmark before its page has finished
// decoding. Keep it until both the right frame and its viewport are available.
export function pdfReloadPosition(initial:PdfViewPosition | undefined, count:number) {
  let pending = initial && {...initial,page:Math.max(1,Math.min(count,initial.page)),zoom:pdfZoom(initial.zoom)};
  return {
    get pending() { return pending; },
    cancel() { pending = undefined; },
    take(frame:Size & {page:number}, view:Size, compensation:number) {
      if (!pending || pending.page !== frame.page || !(view.width > 0 && view.height > 0)) return;
      const {zoom,pan} = pending;
      pending = undefined;
      return {zoom,pan:pdfPan(view,frame,zoom * compensation,pan)};
    },
  };
}
