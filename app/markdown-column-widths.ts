import type { TextViewInline, TextViewTable } from "nsh/base";
import { markdownTable, type } from "./ui/preview-theme.ts";

type Row = TextViewTable["head"];
const sampleRows = 24, openingRows = 8, maxColumns = 32;
// Keep ordinary short phrases intact even when the grid already needs
// horizontal scrolling; only compress cells longer than a short phrase.
const minColumnWidth = 40, proseFloor = 240, maxLineWidth = 416;
// A small fixed allowance covers rounding and differences in glyph shaping.
const cellChrome = 2 * markdownTable.paddingX + markdownTable.divider + 3;
const spanOf = (cell: Row[number]) => Math.min(maxColumns, Math.max(1, Math.floor(cell.colspan || 1)));

// Segoe UI regular and semibold advances, rounded to hundredths of an em.
// No font measurement, layout or per-cell cache on the preview path.
const asciiAdvance = [
  27,28,39,59,54,82,80,23,30,30,42,68,22,40,22,39, // space to /
  54,54,54,54,54,54,54,54,54,54,22,22,68,68,68,45, // 0 to ?
  96,65,57,62,70,51,49,69,71,27,36,58,47,90,75,75, // @ to O
  56,75,60,53,52,69,62,93,59,55,57,30,38,30,68,42, // P to _
  27,51,59,46,59,52,31,59,57,24,24,50,24,86,57,59, // ` to o
  59,59,35,42,34,57,48,72,46,48,45,30,24,30,68,    // p to ~
];
const semiboldAdvance = [
  27,30,44,59,56,84,72,26,33,33,43,69,24,40,24,41,
  56,40,56,56,58,56,56,54,56,56,24,24,69,69,69,44,
  95,67,60,62,72,52,50,70,74,29,40,61,49,92,77,76,
  58,76,62,54,55,70,64,97,62,58,59,33,40,33,69,42,
  29,52,60,47,60,53,34,60,58,26,26,52,26,89,58,60,
  60,60,37,43,36,58,51,76,50,51,46,33,28,33,69,
];
const zeroAdvance = /[\p{Mn}\p{Me}\u200B-\u200F\uFEFF]/u;

function glyphAdvance(ch: string, monospace: boolean, bold: boolean) {
  const cp = ch.codePointAt(0)!;
  if (cp === 9) return 4 * (monospace ? 0.56 : 0.27);
  if (cp < 0x7f) {
    const advance = (bold ? semiboldAdvance : asciiAdvance)[cp - 0x20];
    // Some Windows fallback faces are a little wider than Segoe UI.
    return advance === undefined ? 0 : monospace ? 0.56 : advance / 100 * 1.11;
  }
  if (zeroAdvance.test(ch)) return 0;
  if (cp === 0xa0) return monospace ? 0.56 : 0.27;
  if (cp >= 0x1f000 && cp <= 0x1faff) return 1.2;
  // Han, kana, Hangul and full-width forms generally occupy a whole em,
  // including their bold variants. Don't apply the Latin weight adjustment.
  if (cp >= 0x1100 && cp <= 0x115f || cp >= 0x2e80 && cp <= 0xa4cf ||
      cp >= 0xac00 && cp <= 0xd7ff || cp >= 0xf900 && cp <= 0xfaff ||
      cp >= 0xfe10 && cp <= 0xfe6f || cp >= 0xff01 && cp <= 0xff60 ||
      cp >= 0xffe0 && cp <= 0xffe6 || cp >= 0x20000 && cp <= 0x3fffd) return 1;
  return monospace ? 0.56 : bold ? 0.63 : 0.6;
}

// Measure only visible content and only the longest hard line. Both text and
// tree traversal have budgets, including for deeply nested, empty markup.
function longestLine(content: TextViewInline[], header: boolean) {
  let nodes = 96, chars = 192, line = 0, longest = 0;
  function visit(group: TextViewInline[], size: number, bold: boolean) {
    for (const node of group) {
      if (nodes-- <= 0 || chars <= 0 || longest >= maxLineWidth) break;
      if (node.type === "break") { line = 0; continue; }
      if ("content" in node && node.content) {
        const small = node.type === "small" || node.type === "superscript" || node.type === "subscript";
        visit(node.content, small ? type.chrome : size, bold || node.type === "strong");
        continue;
      }
      const text = "text" in node ? node.text ?? "" : node.type === "code" ? node.code :
        node.type === "image" ? node.alt ?? "" : node.type === "math" ? node.tex :
        node.type === "footnoteReference" ? node.label : "";
      const monospace = node.type === "code" || node.type === "keyboard";
      const fontSize = monospace || node.type === "math" ? type.chrome :
        node.type === "footnoteReference" ? type.small : size;
      for (const ch of text) {
        if (chars-- <= 0) break;
        if (ch === "\n" || ch === "\r") line = 0;
        else line += fontSize * glyphAdvance(ch, monospace, bold);
        longest = Math.max(longest, line);
        if (longest >= maxLineWidth) break;
      }
    }
  }
  visit(content, markdownTable.fontSize, header);
  return Math.min(maxLineWidth, longest);
}

// Column starts are also stable keys when a List slot is recycled. Only
// visible rows need padding; never normalize/copy the whole table for List.
export function markdownRowSlots(row: Row, count: number) {
  const slots: { start: number; end: number; cell?: Row[number] }[] = [];
  let start = 0;
  for (const cell of row) {
    if (start >= count) break;
    const end = Math.min(count, start + spanOf(cell));
    slots.push({ start, end, cell });
    start = end;
  }
  while (start < count) slots.push({ start, end: ++start });
  return slots;
}

export function sampleMarkdownColumns(table: TextViewTable, rowBudget = sampleRows) {
  let count = 0;
  for (const cell of table.head) {
    count = Math.min(maxColumns, count + spanOf(cell));
    if (count === maxColumns) break;
  }
  count = Math.min(maxColumns, Math.max(count, table.align?.length ?? 0));
  const ideal = Array<number>(count).fill(minColumnWidth);
  function sample(row: Row, header = false) {
    for (const { start, end, cell } of markdownRowSlots(row, count)) {
      if (!cell) continue;
      const width = Math.ceil((cellChrome + longestLine(cell.content, header)) / (end - start));
      for (let i = start; i < end; i++) ideal[i] = Math.max(ideal[i], width);
    }
  }
  sample(table.head, true);
  const rows = table.rows ?? [], opening = Math.min(rows.length, openingRows);
  for (let i = 0; i < opening; i++) sample(rows[i]);
  // Include the rows seen on open, then sample the rest evenly through the end.
  const rest = rows.length - opening, spread = Math.min(rest, rowBudget - opening);
  for (let i = 0; i < spread; i++) sample(rows[opening + Math.floor(i * (rest - 1) / Math.max(1, spread - 1))]);
  return ideal;
}

// Work in unscaled points. Stop shrinking at readable widths (the Scroll takes
// over). Columns never grow past their content estimate just to fill a window.
export function fitMarkdownColumns(ideal: number[], viewport: number, scale: number) {
  const sum = (xs: number[]) => xs.reduce((a, b) => a + b, 0);
  const min = ideal.map(w => Math.min(w, proseFloor));
  const natural = sum(ideal), floor = sum(min), room = viewport / scale;
  const shrink = Math.max(0, Math.min(1, (room - floor) / (natural - floor || 1)));
  return ideal.map((w, i) => scale * (min[i] + (w - min[i]) * shrink));
}
