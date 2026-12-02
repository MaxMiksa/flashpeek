type Size = {width:number; height:number};
type Rect = {origin:{x:number; y:number}; size:Size};
export type OpeningPlacement = {frame:Rect; work:Rect; previous?:Rect; cap?:Size};

export function nextZoom(percent:number, direction:-1 | 0 | 1) {
  if (!direction) return 100;
  const step = direction === 1 ? Math.floor(percent / 10) + 1 : Math.ceil(percent / 10) - 1;
  return Math.max(75, Math.min(200, step * 10));
}

export function previewFrame(base:Size, current:Rect | undefined, work:Rect, minimum:Size): Rect {
  // Keep the current center on handoff, or center on the chosen display.
  // Round inward, including on displays left of or above the primary display.
  current ??= work;
  function axis(size:number, center:number, start:number, extent:number, min:number) {
    const left = Math.ceil(start), right = Math.floor(start + extent);
    const length = Math.min(Math.max(1, right - left), Math.max(min, Math.round(size)));
    return [Math.min(right - length, Math.max(left, Math.round(center - length / 2))), length];
  }
  const [x,width] = axis(base.width, current.origin.x + current.size.width / 2, work.origin.x, work.size.width, minimum.width);
  const [y,height] = axis(base.height, current.origin.y + current.size.height / 2, work.origin.y, work.size.height, minimum.height);
  return {origin:{x,y},size:{width,height}};
}

export function previewResizeAnchor(
  opening:OpeningPlacement | undefined,
  state:{bounds:Rect; display:{visibleBounds:Rect} | null} | null,
):OpeningPlacement | undefined {
  const work = state?.display?.visibleBounds, previous = opening?.previous;
  // On Windows the first outline/rail can open before NSH publishes the
  // new bounds. Its animation must not write the old hidden frame back.
  if (opening && (!work || !previous || (
    state.bounds.origin.x === previous.origin.x && state.bounds.origin.y === previous.origin.y &&
    state.bounds.size.width === previous.size.width && state.bounds.size.height === previous.size.height
  ))) return opening;
  return state && work ? {frame:state.bounds,work} : undefined;
}

export function interpolatePreviewFrame(from:Rect, to:Rect, progress:number): Rect {
  const t = 1 - (1 - Math.min(1, Math.max(0, progress))) ** 3;
  const blend = (a:number,b:number) => Math.round(a + (b - a) * t);
  return {
    origin:{x:blend(from.origin.x,to.origin.x),y:blend(from.origin.y,to.origin.y)},
    size:{width:blend(from.size.width,to.size.width),height:blend(from.size.height,to.size.height)},
  };
}

export function physicalZoomKey(code:string, logical?:string): -1 | 0 | 1 | undefined {
  if (code === "NumpadAdd" || code === "NumpadEqual" || logical === "+" || logical === "=") return 1;
  if (code === "NumpadSubtract" || logical === "-") return -1;
  if (code === "Numpad0" || logical === "0") return 0;
}
