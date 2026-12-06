import { markdownTableColumns } from "./markdown-table";
import { chrome, space, type } from "./ui/preview-theme";

type Size = { width: number; height: number };
type Document = { body: string; markdown: boolean; lineNumbers: boolean; footer?: number };

export const minWindow: Size = { width: 280, height: 200 };
const minimumDocument: Size = { width: 400, height: 220 };
const fallbackScreen: Size = { width: 1280, height: 800 };
const headingSizes = [32, 24, 19, 16, 15, 14];
const headingRows = [40, 32, 26, 24, 22, 21];
const defaultHeadingSizes = [27, 20, 17, 15, 15, 15];
const defaultHeadingSpace = [1.1, 1.6, 1.4, 1.4, 1.4, 1.4];
const proseRow = 24;
const sourceRow = 20;
const layoutBudget = 320;
const markdownLayoutChars = 32 * 1024;
export function markdownLayoutSample(body:string) {
  if (body.length <= markdownLayoutChars) return body;
  const end = body.lastIndexOf("\n",markdownLayoutChars - 1);
  return body.slice(0,end < 0 ? markdownLayoutChars : end + 1);
}
// TextView's spacing is based on its default 15pt body, not our heading font overrides.
export const markdownBlockGap = 11.25;
export const markdownListItemGap = 3.75;
const listIndent = 21;
export function markdownHeadingGap(level: number, afterHeading: boolean) {
  return Math.max(markdownBlockGap, defaultHeadingSizes[level - 1] *
    (afterHeading ? 0.6 : defaultHeadingSpace[level - 1]));
}
export function windowCap(screen:Size = fallbackScreen, work:Size = screen):Size {
  return {width:Math.max(1,Math.floor(Math.min(screen.width * 0.8,work.width))),
    height:Math.max(1,Math.floor(Math.min(screen.height * 0.8,work.height)))};
}
export function sidebarSize(base: Size, rail: number, work: Size): Size {
  return {width:Math.min(work.width,base.width + rail),height:Math.min(work.height,base.height)};
}
export const fontFooterHeight = 60;
export const gridRowHeight = 30;
export const inlineTableRows = 40;
export const tallTableViewport = (height:number) => Math.max(240,Math.min(640,Math.round(height * 0.8)));
export const inlineTableLimit = (height:number) => Math.max(840,height * 1.6);
export const embeddedGridHeight = (rows:number, viewportHeight:number) =>
  rows > inlineTableRows ? tallTableViewport(viewportHeight) : (rows + 1) * gridRowHeight + 16;

function estimatedWidth(line: string, em: number, mono: boolean, stopAt: number) {
  if (stopAt <= 0) return 0;
  let units = 0;
  for (const char of line) {
    const c = char.codePointAt(0)!;
    if (c === 9) units += mono ? 2.4 - units % 2.4 : 2;
    else if (c < 32 || c === 0x200d || (c >= 0x300 && c <= 0x36f) || (c >= 0xfe00 && c <= 0xfe0f)) continue;
    else if ((c >= 0x2e80 && c <= 0xa4cf) || (c >= 0xac00 && c <= 0xd7a3) ||
      (c >= 0xf900 && c <= 0xfaff) || (c >= 0xff01 && c <= 0xff60) || c >= 0x1f000) units += mono ? 1.2 : 1;
    else if (mono) units += 0.6;
    else if (" ilI.,!'|:;`".includes(char)) units += 0.3;
    else if ("MWmw@%".includes(char)) units += 0.84;
    else units += c >= 65 && c <= 90 ? 0.68 : 0.56;
    if (units * em >= stopAt) return stopAt;
  }
  return units * em;
}

export const markdownOutlineGeometry = {
  indent:space.lg, disclosureWidth:space.lg + space.xs, padding:space.xs, labelRight:space.sm, maxShare:0.4,
};

export function markdownReadingSize(frame: Size, rail: number): Size {
  return {...frame,width:frame.width - Math.min(rail,frame.width * markdownOutlineGeometry.maxShare)};
}

export function markdownOutlineWidth(rows: readonly { label:string; depth:number }[]) {
  const {indent,disclosureWidth,padding,labelRight} = markdownOutlineGeometry;
  const maxWidth = 294;
  let width = 196;
  for (const {label,depth} of rows) {
    const inset = depth * indent + disclosureWidth + padding * 2 + labelRight + space.sm + 1;
    // Reserve space for the scrollbar and measure conservatively for the active semibold label.
    width = Math.max(width,Math.ceil(inset + estimatedWidth(label,type.chrome * 1.04,false,maxWidth - inset)));
    if (width >= maxWidth) return maxWidth;
  }
  return width;
}

type Block = { width: number; extraWidth: number; row: number; spacing: number; repeat: number; noWrap: boolean };

function documentMetrics(doc: Document, cap: Size, viewportHeight = cap.height) {
  const minWidth = Math.min(minimumDocument.width, cap.width);
  const readingWidth = Math.min(760, cap.width);
  const insets = doc.markdown ? 64 : doc.lineNumbers ? 68 : 36;
  const extent = cap.width * (1 + Math.ceil(cap.height / sourceRow));
  // A bounded list of metrics, not a second Markdown parse or a set of rendered views.
  const blocks: Block[] = [];
  let measured = 0;
  // Logs often repeat the same fixed-width records. Measure identical rows
  // once per layout; don't retain a file-sized cache between requests.
  let lastPlain: string | undefined, lastWidth = 0;
  let preferred = minWidth;
  let start = 0, blankRows = 0;
  let paragraph = 0, paragraphLines = 0, possibleTableHeader = "";
  let hardBreak = false, afterHeading = false, listMarker = "";
  let fence = "", firstCodeRow = false, tableRows = 0, tableWidth = 0;
  const body = doc.markdown ? markdownLayoutSample(doc.body) : doc.body;
  function flushTable() {
    if (!tableRows) return;
    add(tableWidth, embeddedGridHeight(tableRows - 1,viewportHeight), markdownBlockGap, 0, false, 0, true);
    tableRows = tableWidth = 0;
  }
  function add(width: number, row: number, spacing = 0, extraWidth = 0, prose = false, padding = 0, noWrap = false) {
    afterHeading = false;
    listMarker = "";
    const gutters = insets + extraWidth;
    preferred = Math.max(preferred, Math.min(prose ? readingWidth : cap.width, Math.ceil(width + gutters)));
    measured++;
    const before = (blocks.length ? spacing : 0) + padding;
    const last = blocks[blocks.length - 1];
    // Aligned log/code records often have identical wrap geometry. Keep run
    // lengths instead of one object per line; the sampling cap is still rows.
    if (last && last.width === width && last.extraWidth === gutters && last.row === row &&
        last.spacing === before && last.noWrap === noWrap) last.repeat++;
    else blocks.push({width,extraWidth:gutters,row,spacing:before,noWrap,repeat:1});
  }
  function addHeading(width:number, level:number) {
    add(width, headingRows[level - 1], markdownHeadingGap(level, afterHeading));
    afterHeading = true;
  }
  function flushParagraph() {
    if (paragraphLines) add(paragraph, proseRow, markdownBlockGap, 0, true);
    resetParagraph();
  }
  function resetParagraph() {
    paragraph = 0;
    paragraphLines = 0;
    possibleTableHeader = "";
    hardBreak = false;
  }
  function tableGutters(line: string) {
    let pipes = 0;
    for (let at = line.indexOf("|"); at >= 0 && pipes < 64; at = line.indexOf("|", at + 1)) pipes++;
    return pipes ? Math.max(1, pipes - Number(line.startsWith("|")) - Number(line.endsWith("|")) + 1) * 20 : 0;
  }
  while (start < body.length && measured < layoutBudget) {
    const newline = body.indexOf("\n", start);
    const end = newline < 0 ? body.length : newline;
    const raw = body.slice(start, end);
    let line = raw.trimEnd();
    start = end + 1;
    if (!doc.markdown) {
      if (!line) blankRows++;
      else {
        if (line !== lastPlain) { lastWidth = estimatedWidth(line, 14, true, extent); lastPlain = line; }
        add(lastWidth, sourceRow, 0, 0, false, blankRows * sourceRow);
        blankRows = 0;
      }
      continue;
    }
    const marker = /^ {0,3}(`{3,}|~{3,})/.exec(line)?.[1];
    if (marker && (!fence || (fence[0] === marker[0] && marker.length >= fence.length &&
        line.trimStart().length === marker.length))) {
      if (fence && firstCodeRow) add(0, sourceRow, markdownBlockGap, 24, false, 20);
      flushParagraph();
      fence = fence ? "" : marker;
      firstCodeRow = Boolean(fence);
      flushTable();
      continue;
    }
    if (fence) {
      add(estimatedWidth(line, 13, true, extent), sourceRow, firstCodeRow ? markdownBlockGap : 0, 24, false, firstCodeRow ? 20 : 0);
      firstCodeRow = false;
      continue;
    }
    if (!line) {
      flushParagraph();
      flushTable();
      continue;
    }
    if (/^ {0,3}\[[^\[\]^]+\]:/.test(line)) {
      flushParagraph();
      flushTable();
      continue;
    }
    const columns = paragraphLines === 1 ? markdownTableColumns(possibleTableHeader, raw) : 0;
    if (columns) {
      tableRows = 1;
      tableWidth = paragraph + Math.min(64, columns) * 20;
      resetParagraph();
      continue;
    }
    // Trailing spaces on the previous line can also belong to a table header.
    if (hardBreak) flushParagraph();
    const heading = /^ {0,3}(#{1,6})\s+/.exec(line);
    const underline = paragraphLines ? /^ {0,3}(=+|-+)$/.exec(line) : null;
    if (underline) {
      const level = underline[1][0] === "=" ? 0 : 1;
      addHeading(paragraph * headingSizes[level] / 15, level + 1);
      resetParagraph();
      continue;
    }
    // Bare URLs are visible; inline destinations and reference IDs are not.
    if (line.includes("[")) line = line.replace(/!?\[([^\[\]]*)\](?:\([^()]*\)|\[[^\[\]]*\])/g, "$1");
    if (tableRows && !heading && !/^ {0,3}(?:>|[-+*][ \t]|\d{1,9}[.)][ \t]|(?:-{3,}|\*{3,}|_{3,})$)/.test(line)) {
      tableRows++;
      // The window can't grow beyond the work area. Once it fits the widest
      // possible table, or the inline sample ends, skip per-character sizing.
      if (tableWidth < cap.width && tableRows <= inlineTableRows + 1)
        tableWidth = Math.max(tableWidth, estimatedWidth(line, 15, false, cap.width) + tableGutters(line));
      continue;
    }
    flushTable();
    const prefix = !heading && /^(\s*)(>|[-+*](?=[ \t])|\d{1,9}[.)](?=[ \t]))[ \t]*/.exec(line);
    if (heading) {
      flushParagraph();
      const level = heading[1].length - 1;
      addHeading(estimatedWidth(line.slice(heading[0].length), headingSizes[level], false, extent), level + 1);
    } else if (prefix) {
      flushParagraph();
      const marker = prefix[2].at(-1)!;
      const key = prefix[1] + marker;
      const indent = listIndent + Math.floor(prefix[1].length / 2) * listIndent;
      add(estimatedWidth(line.slice(prefix[0].length), 15, false, extent), proseRow,
        key === listMarker ? markdownListItemGap : markdownBlockGap, indent, true);
      listMarker = key;
    } else {
      if (paragraph < extent) {
        const join = paragraphLines ? 4 : 0;
        paragraph = Math.min(extent, paragraph + join + estimatedWidth(line, 15, false, extent - paragraph - join));
      }
      paragraphLines++;
      possibleTableHeader = raw;
      hardBreak = raw.endsWith("  ") || raw.endsWith("  \r") || line.endsWith("\\");
    }
  }
  const sampled = start < body.length || body.length < doc.body.length;
  flushTable();
  flushParagraph();

  function heightAt(width: number) {
    let height = (doc.markdown
      ? chrome.height + space.sm + space.reading
      : 68) + (doc.footer ?? 0);
    for (const block of blocks) {
      const usable = Math.max(1, width - block.extraWidth);
      // Tables have a dedicated height estimate; their full source width isn't a prose line.
      const rows = block.noWrap || block.width <= usable
        ? 1 : Math.ceil(block.width / (usable * (doc.markdown ? 0.93 : 1)));
      height += (block.spacing + block.row * rows) * block.repeat;
    }
    return Math.ceil(height);
  }
  return { preferred, sampled, heightAt };
}

function layoutDocument(doc: Document, cap: Size) {
  const { preferred, sampled, heightAt } = documentMetrics(doc, cap);
  let width = preferred;
  let height = heightAt(width);
  const wider = Math.min(cap.width, doc.markdown ? Math.max(preferred, 920) : cap.width);
  if (height >= cap.height * 0.78 && wider > width) {
    const shorter = heightAt(wider);
    if (height - shorter >= Math.max(sourceRow, Math.min(height, cap.height) * 0.05)) {
      // Aim to fit without scrolling. If that isn't possible, use the first
      // width that captures most of the wrap savings, not the full width.
      const goal = height > cap.height && shorter <= cap.height ? cap.height :
        Math.max(shorter, Math.min(height * 0.92, Math.max(cap.height * 0.74, shorter + (height - shorter) * 0.2)));
      let left = width + 1, right = wider;
      while (left < right) {
        const middle = Math.floor((left + right) / 2);
        if (heightAt(middle) <= goal) right = middle;
        else left = middle + 1;
      }
      width = right;
      height = heightAt(width);
    }
  }
  return { width, height: sampled ? cap.height : Math.min(cap.height, Math.max(minimumDocument.height, height)) };
}

export function documentExceedsTwoViewports(doc: Document, viewport: Size) {
  return documentExceedsViewports(doc,viewport,2);
}

export function documentExceedsViewports(doc: Document, viewport: Size, pages:number) {
  // A capped search is sufficient: sampled nonblank blocks alone provide a
  // lower bound, and every wrap estimate saturates above the requested number of viewport heights.
  const allowance = { ...viewport, height:viewport.height * pages };
  return documentMetrics(doc, allowance,viewport.height).heightAt(viewport.width) > allowance.height;
}

export function previewWindowSize(content: Document | (Size & {footer?: number}) | {notice: true} | {panel: Size},
    screen?:Size, work?:Size): Size {
  const cap = windowCap(screen,work);
  if ("notice" in content) return {width:Math.min(420, cap.width),height:Math.min(minWindow.height, cap.height)};
  if ("body" in content) return layoutDocument(content, cap);
  if ("panel" in content) return {width:Math.min(content.panel.width, cap.width),
    height:Math.min(Math.max(content.panel.height, minWindow.height), cap.height)};
  const minWidth = Math.min(minWindow.width, cap.width);
  const minHeight = Math.min(minWindow.height, cap.height);
  const footer = content.footer ?? 0;
  const fit = Math.min(cap.width / content.width, Math.max(1, cap.height - footer) / content.height);
  // Fill the frame at the file's aspect ratio unless the minimum window
  // makes it impossible. The image view still contains the whole picture.
  const minUseful = Math.max(minWidth / content.width, minHeight / content.height);
  const scale = Math.min(fit, Math.max(1, minUseful));
  return {
    width: Math.max(minWidth, Math.min(cap.width, Math.round(content.width * scale))),
    height: Math.max(minHeight, Math.min(cap.height, Math.round(content.height * scale) + footer)),
  };
}
