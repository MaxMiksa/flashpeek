type Size = {width:number; height:number};

const settleMs = 160;
const sameSize = (a:Size | undefined, b:Size) => a?.width === b.width && a.height === b.height;

export function pdfResize(present:(size:Size) => void) {
  let shown:Size | undefined, pending:Size | undefined;
  let timer:ReturnType<typeof setTimeout> | undefined;

  function cancel() {
    clearTimeout(timer);
    timer = undefined;
    pending = undefined;
  }

  function layout(size:Size) {
    if (!(size.width > 0 && size.height > 0) || sameSize(pending,size)) return;
    cancel();
    if (sameSize(shown,size)) return;
    const apply = () => { shown = size; present(size); };
    if (!shown) apply();
    else {
      pending = size;
      timer = setTimeout(() => { cancel(); apply(); }, settleMs);
    }
  }

  return {layout,cancel};
}
