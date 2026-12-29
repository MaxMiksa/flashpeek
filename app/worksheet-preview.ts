import type { OfficeMerge } from "./preview-content";

export type ColumnWindow = { start: number; end: number };
export type Grid = { headers: string[]; rowCount: number; readRow: (index: number, columns?: ColumnWindow) => string[] };
export type Worksheet = { name: string; caption: string; grid?: Grid };

export const worksheetRowHeight = 30;
export const columnWidth = 136;
export function columnWidthAt(index:number, widths:Map<number,number>, worksheet?:boolean) {
  return worksheet && index === 0 ? 52 : widths.has(index) ? Math.min(960, Math.max(64, 24 + 8 * widths.get(index)!)) : columnWidth;
}

export function gridPanel(columns:number, rows:number, widths:Map<number,number>, worksheet:boolean) {
  let width = worksheet ? 24 : 16; // outer content padding
  for (let i = 0; i < columns; i++) width += columnWidthAt(i,widths,worksheet);
  const edgeAndScrollbar = 18;
  return {width:width + edgeAndScrollbar,height:(rows + 1) * worksheetRowHeight + 44 +
    (worksheet ? 80 : 4) + edgeAndScrollbar};
}

export function worksheetViewport(grid: Grid, merges: OfficeMerge[], rows: ColumnWindow, columns: ColumnWindow) {
  const cells: (OfficeMerge & {text:string})[] = [];
  const covered = new Set<number>();
  for (const span of merges) {
    const row = span.row - 1, endRow = Math.min(grid.rowCount - 1, span.endRow - 1);
    const {column} = span, endColumn = Math.min(grid.headers.length - 1, span.endColumn);
    if (row >= rows.end || endRow < rows.start || column >= columns.end || endColumn < columns.start) continue;
    // The anchor can be outside the viewport while part of its span is visible.
    cells.push({row, endRow, column, endColumn, text:grid.readRow(row, {start:column, end:column + 1})[column] ?? ""});
    for (let r = Math.max(rows.start, row); r <= Math.min(rows.end - 1, endRow); r++)
      for (let c = Math.max(columns.start, column); c <= Math.min(columns.end - 1, endColumn); c++)
        covered.add(r * 128 + c);
  }
  for (let row = rows.start; row < rows.end; row++) {
    const values = grid.readRow(row, columns);
    for (let column = columns.start; column < columns.end; column++)
      if (!covered.has(row * 128 + column))
        cells.push({row, endRow:row, column, endColumn:column, text:values[column] ?? ""});
  }
  return cells;
}

function unescapeCell(value: string) {
  return value.replace(/\\([!-~])/g, "$1");
}

// The Office host emits escaped literal cells. Only split unescaped pipes; in
// particular, a cell ending in a literal backslash must not swallow a separator.
function cells(line: string, columns?: ColumnWindow) {
  const values: string[] = [];
  for (const match of line.matchAll(/\|((?:\\.|[^|\\])*)(?=\|)/g)) {
    const col = values.length;
    if (columns && col > 0 && col >= columns.end) break;
    values.push(!columns || col === 0 || col >= columns.start ? unescapeCell(match[1].trim()) : "");
  }
  return values;
}

export function worksheetPreview(body: string): Worksheet[] {
  if (!/^\d+ (?:sheets|张工作表)\r?\n/.test(body)) return [];
  const sheets: Worksheet[] = [];
  let sheet: Worksheet | undefined;
  let header = "", spans: {start:number; end:number}[] = [], rowCount = 0;
  function openGrid(header:string, spans:{start:number;end:number}[], rowCount:number):Grid {
    const offsets = new Uint32Array(rowCount);
    let row = 0;
    for (const span of spans) {
      for (let at = span.start; at < span.end; ) {
        offsets[row++] = at;
        const next = body.indexOf("\n", at);
        at = next < 0 ? span.end : next + 1;
      }
    }
    return {headers:cells(header), rowCount, readRow:(index, columns) => {
      if (index < 0 || index >= rowCount) return [];
      const start = offsets[index], end = body.indexOf("\n", start);
      return cells(body.slice(start, end < 0 ? body.length : end), columns);
    }};
  }
  function finish() {
    if (!sheet || !header) return;
    const head = header, blocks = spans, rows = rowCount;
    // Untouched sheets have no offsets; repeated layout/view reads share one index.
    let grid: Grid | undefined;
    Object.defineProperty(sheet, "grid", {get:() => grid ??= openGrid(head,blocks,rows)});
  }
  for (let at = 0; at < body.length;) {
    const end = body.indexOf("\n", at);
    const line = body.slice(at, end < 0 ? body.length : end).trimEnd();
    at = end < 0 ? body.length : end + 1;
    if (line.startsWith("## ")) {
      finish();
      sheet = { name: unescapeCell(line.slice(3)), caption: "" };
      sheets.push(sheet);
      spans = [];
      rowCount = 0;
      header = "";
    } else if (sheet && (!header || header === line) && /^\| (?:Row|行) \| A \|/.test(line)) {
      const delimiterEnd = body.indexOf("\n", at);
      if (delimiterEnd < 0 || !/^\| (?:--- \| )*--- \|\r?$/.test(body.slice(at, delimiterEnd))) continue;
      at = delimiterEnd + 1;
      const start = at;
      while (body.startsWith("| ", at)) {
        const next = body.indexOf("\n", at);
        rowCount++;
        at = next < 0 ? body.length : next + 1;
      }
      if (start !== at) spans.push({start,end:at});
      header = line;
    } else if (sheet && line) {
      sheet.caption += (sheet.caption ? "\n" : "") + unescapeCell(line);
    }
  }
  finish();
  return sheets;
}

// Key by validated payload, not filename: a replacement may have different contents.
const workbookIndexes = new WeakMap<object, Worksheet[]>();
export function workbookIndex(file:{body?:string}) {
  let index = workbookIndexes.get(file);
  if (!index) workbookIndexes.set(file, index = worksheetPreview(file.body ?? ""));
  return index;
}
