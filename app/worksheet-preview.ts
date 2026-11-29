export type ColumnWindow = { start: number; end: number };
export type Grid = { headers: string[]; rowCount: number; readRow: (index: number, columns?: ColumnWindow) => string[] };
export type Worksheet = { name: string; caption: string; grid?: Grid };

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
  let offsets: [number, number][] = [], header = "";
  for (let at = 0; at < body.length;) {
    const end = body.indexOf("\n", at);
    const line = body.slice(at, end < 0 ? body.length : end).trimEnd();
    at = end < 0 ? body.length : end + 1;
    if (line.startsWith("## ")) {
      sheet = { name: unescapeCell(line.slice(3)), caption: "" };
      sheets.push(sheet);
      offsets = [];
      header = "";
    } else if (sheet && (!header || header === line) && /^\| (?:Row|行) \| A \|/.test(line)) {
      const delimiterEnd = body.indexOf("\n", at);
      if (delimiterEnd < 0 || !/^\| (?:--- \| )*--- \|\r?$/.test(body.slice(at, delimiterEnd))) continue;
      at = delimiterEnd + 1;
      while (body.startsWith("| ", at)) {
        const next = body.indexOf("\n", at);
        const stop = next < 0 ? body.length : next;
        offsets.push([at, stop]);
        at = stop + 1;
      }
      if (sheet.grid) sheet.grid.rowCount = offsets.length;
      else {
        const rows = offsets;
        header = line;
        sheet.grid = {
          headers:cells(line), rowCount:rows.length,
          readRow: (index, columns) => {
            const offset = rows[index];
            return offset ? cells(body.slice(...offset), columns) : [];
          },
        };
      }
    } else if (sheet && line) {
      sheet.caption += (sheet.caption ? "\n" : "") + unescapeCell(line);
    }
  }
  return sheets;
}
