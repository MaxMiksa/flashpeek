const delimiter = /^\|?[ \t]*:?-+:?[ \t]*(?:\|[ \t]*:?-+:?[ \t]*)*\|?$/;
const container = /^(?:>[ \t]*|(?:-(?![ \t]+\|)|[+*]|\d{1,9}[.)]|\[\^[^\]]+\]:)[ \t]+)+/;

function tableLine(line: string) {
  let start = 0, end = line.length;
  while (start < end && (line[start] === " " || line[start] === "\t")) start++;
  while (end > start && (line[end - 1] === " " || line[end - 1] === "\t" || line[end - 1] === "\r")) end--;
  return line.slice(start, end).replace(container, "");
}

function rawColumns(line: string) {
  return line.split("|").length - Number(line.startsWith("|")) - Number(line.endsWith("|"));
}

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
