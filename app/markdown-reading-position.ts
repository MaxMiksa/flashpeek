import type { EditorRef } from "nsh/base";

type SourceRow = { sourceLine?: number };
export type MarkdownPositionReader = () => Promise<number | undefined>;

export async function placeMarkdownEditor(editor: EditorRef, line: number, active: () => boolean, caret = false) {
  const position = {line:Math.floor(line),column:0};
  if (caret) editor.setSelections([{anchor:position,head:position}]);
  if (!line) { editor.setScrollOffset({x:0,y:0}); return; }
  editor.revealPosition(position,false);
  // Align the real wrapped row: a logical line needn't be exactly one visual row.
  const [rows, scroll] = await Promise.all([editor.rangeBounds({start:position,end:position}),editor.scrollOffset()]);
  if (active() && rows[0]) editor.setScrollOffset({x:0,y:Math.max(0,scroll.y + rows[0].bounds.origin.y)});
}

export function markdownLineCount(source: string) {
  return (source.match(/\r\n?|\n/g)?.length ?? 0) + 1;
}

function textKey(text: string) {
  return text.slice(0, 160).replace(/[^\p{L}\p{N}]/gu, "").slice(0, 36).toLowerCase();
}

// TextView's AST has no source ranges. Match the starts of rendered blocks
// in document order. Unknown syntax can use the surrounding known lines.
export function markdownSourceLines(source: string) {
  const lines = source.split(/\r\n?|\n/);
  type Candidate = { line: number; end: number; kind: string; text: string };
  const candidates = new Map<string, Candidate[]>();
  function add(line: number, kind: string, text: string, end = line + 1) {
    const entry = {line, end, kind, text:textKey(text)};
    const key = entry.text.slice(0, 3);
    const group = candidates.get(key);
    if (group) group.push(entry);
    else candidates.set(key,[entry]);
  }
  for (let line = 0; line < lines.length; line++) {
    const raw = lines[line], next = lines[line + 1] ?? "";
    const fence = /^ {0,3}(`{3,}|~{3,}|\$\$\s*$)/.exec(raw)?.[1].trimEnd();
    if (fence) {
      let end = line + 1, first = "";
      for (; end < lines.length; end++) {
        const close = lines[end].trim();
        if (fence[0] === "$" ? close === "$$" :
            close[0] === fence[0] && close.length >= fence.length && [...close].every(c => c === fence[0])) break;
        if (!first) first = close;
      }
      add(line,"verbatim",first,end + 1);
      line = end;
      continue;
    }
    if (/^ {0,3}(?:(?:-\s*){3,}|(?:\*\s*){3,}|(?:_\s*){3,})$/.test(raw)) {
      add(line,"rule","");
      continue;
    }
    if (!raw.trim() || /^ {0,3}\[[^\]]+\]:/.test(raw)) continue;
    const atx = /^ {0,3}#{1,6}(?:[ \t]+|$)/.exec(raw);
    const kind = atx || /^ {0,3}(?:=+|-+)\s*$/.test(next) ? "heading" : "text";
    const text = raw.slice(atx?.[0].length ?? 0)
      .replace(/^(?:\s*(?:>|[-+*](?=\s)|\d{1,9}[.)](?=\s))\s*)+/, "")
      .replace(/^\[[ xX]\]\s*/, "")
      .replace(/!?\[([^\]]*)\](?:\([^)]*\)|\[[^\]]*\])/g, "$1")
      .replace(/&(?:#\d+|#x[\da-f]+|[a-z]+);/gi, "");
    add(line,kind,text,kind === "heading" && !atx ? line + 2 : line + 1);
  }
  let after = 0;
  return {
    advance(line: number) { after = Math.max(after,line); },
    find(kind: string, text: string) {
      const key = textKey(text);
      const group = candidates.get(key.slice(0,3));
      if (!group) return;
      let low = 0, high = group.length;
      while (low < high) {
        const mid = (low + high) >>> 1;
        if (group[mid].line < after) low = mid + 1;
        else high = mid;
      }
      // Avoid searching far ahead past another known block when the starts
      // are dissimilar (e.g. a custom node or a multiline reference).
      for (let i = low; i < Math.min(low + 12,group.length); i++) {
        const hit = group[i];
        if (hit.kind !== kind || !(key.startsWith(hit.text) || hit.text.startsWith(key))) continue;
        after = hit.end;
        return hit.line;
      }
    },
  };
}

// Interpolate only between known starts, never by a whole-document scroll
// percentage when there is a nearer content anchor.
export function markdownRowLines(rows: readonly SourceRow[], lineCount: number) {
  const starts = Array<number>(rows.length + 1);
  let prev = 0, line = rows[0]?.sourceLine ?? 0;
  starts[0] = line;
  for (let i = 1; i <= rows.length; i++) {
    const next = i === rows.length ? lineCount : rows[i].sourceLine;
    if (next === undefined) continue;
    for (let j = prev + 1; j <= i; j++) starts[j] = line + (next - line) * (j - prev) / (i - prev);
    prev = i;
    line = next;
  }
  return starts;
}

export function markdownRowAt(starts: readonly number[], line: number) {
  if (starts.length < 2) return;
  let low = 0, high = starts.length - 1;
  while (low + 1 < high) {
    const mid = (low + high) >>> 1;
    if (starts[mid] <= line) low = mid;
    else high = mid;
  }
  const span = starts[low + 1] - starts[low];
  return { index:low, fraction:span > 0 ? Math.max(0,Math.min(1,(line - starts[low]) / span)) : 0 };
}
