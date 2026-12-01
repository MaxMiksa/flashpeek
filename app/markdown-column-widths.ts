import type { TextViewInline, TextViewTable } from "nsh/base";

type Row = TextViewTable["head"];
const sampleRows = 24, maxColumns = 32, maxUnits = 52;
const spanOf = (cell: Row[number]) => Math.min(maxColumns, Math.max(1, Math.floor(cell.colspan || 1)));

// Count display units, not Markdown syntax or link destinations. Both text and
// tree traversal have budgets, including for deeply nested, empty markup.
function lineUnits(content: TextViewInline[]) {
  let nodes = 96, chars = 192, line = 0, longest = 0;
  function visit(group: TextViewInline[]) {
    for (const node of group) {
      if (nodes-- <= 0 || chars <= 0 || longest >= maxUnits) break;
      if (node.type === "break") { line = 0; continue; }
      if ("content" in node && node.content) { visit(node.content); continue; }
      const text = "text" in node ? node.text ?? "" : node.type === "code" ? node.code :
        node.type === "image" ? node.alt ?? "" : node.type === "math" ? node.tex :
        node.type === "footnoteReference" ? node.label : "";
      for (const ch of text) {
        if (chars-- <= 0) break;
        if (ch === "\n") line = 0;
        else line += ch === "\t" ? 4 : ch.codePointAt(0)! >= 0x2e80 ? 2 : 1;
        longest = Math.max(longest, line);
        if (longest >= maxUnits) break;
      }
    }
  }
  visit(content);
  return Math.min(maxUnits, longest);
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

export function sampleMarkdownColumns(table: TextViewTable) {
  let count = 0;
  for (const cell of table.head) {
    count = Math.min(maxColumns, count + spanOf(cell));
    if (count === maxColumns) break;
  }
  count = Math.min(maxColumns, Math.max(count, table.align?.length ?? 0));
  const ideal = Array<number>(count).fill(48);
  function sample(row: Row) {
    for (const { start, end, cell } of markdownRowSlots(row, count)) {
      if (!cell) continue;
      const width = (20 + lineUnits(cell.content) * 8) / (end - start);
      for (let i = start; i < end; i++) ideal[i] = Math.max(ideal[i], width);
    }
  }
  sample(table.head);
  const rows = table.rows ?? [], n = Math.min(rows.length, sampleRows);
  for (let i = 0; i < n; i++) sample(rows[Math.floor(i * (rows.length - 1) / Math.max(1, n - 1))]);
  return ideal;
}

// Work in unscaled points. Keep labels compact, share surplus among prose
// columns, and stop shrinking at readable widths (the outer Scroll takes over).
export function fitMarkdownColumns(ideal: number[], viewport: number, scale: number) {
  const sum = (xs: number[]) => xs.reduce((a, b) => a + b, 0);
  const min = ideal.map(w => Math.min(w, 136));
  const natural = sum(ideal), floor = sum(min), room = viewport / scale;
  const shrink = Math.max(0, Math.min(1, (room - floor) / (natural - floor || 1)));
  const weights = ideal.map(w => Math.max(0, w - 136)), totalWeight = sum(weights);
  const extra = Math.max(0, room - natural);
  return ideal.map((w, i) => scale * (min[i] + (w - min[i]) * shrink +
    extra * (totalWeight ? weights[i] / totalWeight : 1 / ideal.length)));
}
