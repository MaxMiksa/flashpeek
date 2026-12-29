const delimiter = /^\|?[ \t]*:?-+:?[ \t]*(?:\|[ \t]*:?-+:?[ \t]*)*\|?$/;
const container = /^(?:>[ \t]*|(?:-(?![ \t]+\|)|[+*]|\d{1,9}[.)]|\[\^[^\]]+\]:)[ \t]+)+/;

function trimTableLine(line: string) {
  let start = 0, end = line.length;
  while (start < end && (line[start] === " " || line[start] === "\t")) start++;
  while (end > start && (line[end - 1] === " " || line[end - 1] === "\t" || line[end - 1] === "\r")) end--;
  return line.slice(start, end);
}

function tableLine(line: string) {
  return trimTableLine(line).replace(container, "");
}

function rawColumns(line: string) {
  let columns = 1 - Number(line.startsWith("|")) - Number(line.endsWith("|"));
  for (let pipe = line.indexOf("|"); pipe >= 0; pipe = line.indexOf("|", pipe + 1)) columns++;
  return columns;
}

// Keep container prefixes when counting body rows: they might be literal cells.
export const markdownTableRowColumns = (line: string) => rawColumns(trimTableLine(line));

// A lexical upper bound: count raw pipes, including escaped ones, rather than
// depending on the parser's inline rules. Bare dashes/equalities are Setext;
// a colon is enough to identify a single-column delimiter without any pipes.
export function markdownTableColumns(header: string, separator: string) {
  if (!separator.includes("-")) return 0;
  const rule = tableLine(separator);
  if (!/[|:]/.test(rule) || !delimiter.test(rule)) return 0;
  const title = tableLine(header);
  return title ? Math.max(rawColumns(title), rawColumns(rule)) : 0;
}
