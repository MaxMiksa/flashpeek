type Size = {width:number; height:number};
type Rect = {origin:{x:number; y:number}; size:Size};
export type VisualZoom = {factor:number; delta:Size};
export const unscaledVisual:VisualZoom = {factor:1,delta:{width:0,height:0}};

export function nextZoom(percent:number, direction:-1 | 0 | 1) {
  if (!direction) return 100;
  const step = direction === 1 ? Math.floor(percent / 10) + 1 : Math.ceil(percent / 10) - 1;
  return Math.max(75, Math.min(200, step * 10));
}

// Round inward, including on displays left of or above the primary display.
export function zoomBounds(base:Size, current:Rect, work:Rect, minimum:Size, scale:number): Rect {
  function axis(size:number, center:number, start:number, extent:number, min:number) {
    const left = Math.ceil(start), right = Math.floor(start + extent);
    const length = Math.min(Math.max(1, right - left), Math.max(min, Math.round(size * scale)));
    return [Math.min(right - length, Math.max(left, Math.round(center - length / 2))), length];
  }
  const [x,width] = axis(base.width, current.origin.x + current.size.width / 2, work.origin.x, work.size.width, minimum.width);
  const [y,height] = axis(base.height, current.origin.y + current.size.height / 2, work.origin.y, work.size.height, minimum.height);
  return {origin:{x,y},size:{width,height}};
}

export function physicalZoomKey(code:string, logical?:string): -1 | 0 | 1 | undefined {
  if (code === "NumpadAdd" || code === "NumpadEqual" || logical === "+" || logical === "=") return 1;
  if (code === "NumpadSubtract" || logical === "-") return -1;
  if (code === "Numpad0" || logical === "0") return 0;
}

export function visualCompensation(view:Size, content:Size, zoom:VisualZoom) {
  const fit = Math.min(view.width / content.width, view.height / content.height);
  if (!(fit > 0)) return 1;
  const base = Math.min(Math.max(1, view.width - zoom.delta.width) / content.width,
    Math.max(1, view.height - zoom.delta.height) / content.height);
  return base * zoom.factor / fit;
}
