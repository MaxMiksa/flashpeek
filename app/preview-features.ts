import type { Item } from "./preview-payload";

export let MarkdownPreview: typeof import("./MarkdownPreview").MarkdownPreview;
export let prepareMarkdownOpening: typeof import("./MarkdownPreview").prepareMarkdownOpening;
export let MediaPreview: typeof import("./ui/MediaPreview").MediaPreview;
export let OverviewPreview: typeof import("./ui/OverviewPreview").OverviewPreview;
export let PdfPreview: typeof import("./ui/PdfPreview").PdfPreview;
export let ImagePreview: typeof import("./ui/ImagePreview").ImagePreview;
export let PreviewGrid: typeof import("./ui/PreviewGrid").PreviewGrid;
export let NotebookPreview: typeof import("./ui/NotebookPreview").NotebookPreview;

export async function prepareVisuals(item:Item, markdown = false, grid = false) {
  if (item.notice) return;
  if (item.notebookContent) { NotebookPreview ??= (await import("./ui/NotebookPreview")).NotebookPreview; return; }
  if (item.overview) OverviewPreview ??= (await import("./ui/OverviewPreview")).OverviewPreview;
  else if (item.media) MediaPreview ??= (await import("./ui/MediaPreview")).MediaPreview;
  else if (item.page !== undefined) PdfPreview ??= (await import("./ui/PdfPreview")).PdfPreview;
  else if (item.image || item.svgPreview) await prepareImage();
  else if (grid) PreviewGrid ??= (await import("./ui/PreviewGrid")).PreviewGrid;
  else if (markdown && !MarkdownPreview) ({MarkdownPreview,prepareMarkdownOpening} = await import("./MarkdownPreview"));
}

export async function prepareImage() {
  ImagePreview ??= (await import("./ui/ImagePreview")).ImagePreview;
}
