/** Flat, text-only DOT summary. Attributes are parsed but never interpreted.
 * Subgraphs, endpoint groups, HTML-like IDs and string concatenation are not supported.
 */
import type { EditorDecoration, EditorToken } from "nsh/base";
import { skipHighlighting } from "./load-budget.ts";

export type GraphvizResult =
  | { ok: true; directed: boolean; strict: boolean; nodeCount: number; edgeCount: number; relations: string[] }
  | { ok: false; reason: "limit" | "syntax" };

const maxUnits = 64 * 1024, maxLines = 1500, maxNodes = 256, maxEdges = 512;
const syntax = Symbol("syntax"), limit = Symbol("limit");
const keywords = new Set(["strict", "graph", "digraph", "node", "edge", "subgraph"]);

type Highlight = (start:number, end:number, token:EditorToken) => void;

function lexer(source: string, mark?:Highlight) {
  let pos = 0;
  const trivia = /(?:\s+|(?:\/\/|#)[^\r\n\u2028\u2029]*|\/\*[\s\S]*?\*\/)/y;
  const token = /->|--|[{}\[\];,=:]|[\p{L}_][\p{L}\p{M}\p{N}_]*|-?(?:\.[0-9]+|[0-9]+(?:\.[0-9]*)?)/uy;
  return () => {
    trivia.lastIndex = pos;
    while (trivia.test(source)) {
      if (source[pos] === "/" || source[pos] === "#") mark?.(pos,trivia.lastIndex,"comment");
      pos = trivia.lastIndex;
    }
    if (pos === source.length) return { kind: "end", value: "" };
    const start = pos;
    if (source[pos] === '"') {
      // Scan long quoted labels iteratively, without regexp stack growth.
      for (pos++; pos < source.length; pos++) {
        if (source[pos] === "\\") { pos++; continue; }
        if (source[pos] !== '"') continue;
        const value = source.slice(start + 1,pos++).replace(/\\(\r\n|[\r\n]|["\\]|[\s\S])/g,
          (whole, escaped: string) => escaped === '"' ? '"' : /^[\r\n]/.test(escaped) ? "" : whole);
        mark?.(start,pos,"string");
        return {kind:"id",value};
      }
      throw syntax;
    }
    token.lastIndex = pos;
    const raw = token.exec(source)?.[0];
    if (raw === undefined) throw syntax;
    pos = token.lastIndex;
    if (raw === "->" || raw === "--") mark?.(start,pos,"keyword");
    if ("{}[];,=:".includes(raw) || raw === "->" || raw === "--") return { kind: raw, value: raw };
    const lower = raw.toLowerCase();
    if (keywords.has(lower)) mark?.(start,pos,"keyword");
    else if (/^[.\d-]/.test(raw)) mark?.(start,pos,"number");
    return { kind: keywords.has(lower) ? lower : "id", value: raw };
  };
}

function shortName(id: string) {
  const plain = id.replace(/[\s\u0000-\u001f\u007f-\u009f\u061c\u200b-\u200f\u202a-\u202e\u2060-\u206f]+/g, " ").trim();
  if (!plain) return '""';
  if (plain.length <= 32) return plain;
  return plain.slice(0, 31).replace(/[\ud800-\udbff]$/, "") + "…";
}

export function parseGraphviz(source: string, mark?:Highlight): GraphvizResult {
  if (source.length > maxUnits) return { ok: false, reason: "limit" };
  let lines = 1;
  for (let i = 0; i < source.length; i++) {
    const ch = source[i];
    if (ch !== "\n" && ch !== "\r" && ch !== "\u2028" && ch !== "\u2029") continue;
    if (++lines > maxLines) return { ok: false, reason: "limit" };
    if (ch === "\r" && source[i + 1] === "\n") i++;
  }

  try {
    const next = lexer(source,mark);
    let look = next();
    const take = (kind: string) => {
      if (look.kind !== kind) return false;
      look = next();
      return true;
    };
    const need = (kind: string) => { if (!take(kind)) throw syntax; };
    const id = () => { const value = look.value; need("id"); return value; };
    const attributes = () => {
      while (take("[")) {
        while (!take("]")) {
          need("id"); need("="); need("id");
          if (!take(",")) take(";");
        }
      }
    };

    const strict = take("strict"), directed = take("digraph");
    if (!directed) need("graph");
    take("id"); need("{");
    const nodes = new Map<string, number>();
    const seen = strict ? new Set<number>() : undefined;
    const relations: string[] = [];
    let edgeCount = 0, edgeMentions = 0;
    const endpoint = (name: string) => {
      if (take(":")) { need("id"); if (take(":")) need("id"); }
      const existing = nodes.get(name);
      if (existing !== undefined) return existing;
      const index = nodes.size;
      if (index >= maxNodes) throw limit;
      nodes.set(name, index);
      return index;
    };
    while (!take("}")) {
      if (take("graph") || take("node") || take("edge")) {
        if (look.kind !== "[") throw syntax;
        attributes();
      } else {
        let name = id();
        if (take("=")) {
          need("id");
        } else {
          let from = endpoint(name);
          while (take(directed ? "->" : "--")) {
            // Bound work even if a strict graph repeatedly updates the same edge.
            if (++edgeMentions > maxEdges) throw limit;
            const target = id(), to = endpoint(target);
            const key = directed || from <= to ? from * maxNodes + to : to * maxNodes + from;
            if (!seen?.has(key)) {
              seen?.add(key);
              edgeCount++;
              if (relations.length < 8)
                relations.push(shortName(name) + (directed ? " → " : " — ") + shortName(target));
            }
            name = target;
            from = to;
          }
          attributes();
        }
      }
      take(";");
    }
    if (look.kind !== "end") throw syntax;
    return { ok: true, directed, strict, nodeCount: nodes.size, edgeCount, relations };
  } catch (error) {
    if (error === limit || error === syntax) return { ok: false, reason: error === limit ? "limit" : "syntax" };
    throw error;
  }
}

/** Prepare one immutable snapshot. Never report graph counts for an excerpt. */
export function graphvizSource(raw:string, bytes:number, partial:boolean) {
  const incomplete = partial || bytes > maxUnits || raw.length > maxUnits ||
    (/[^\x00-\x7f]/.test(raw) && new TextEncoder().encode(raw).length > maxUnits);
  let body = (incomplete ? raw.slice(0,4096) : raw).replace(/\r\n?/g,"\n");
  const decorations:EditorDecoration[] = [];
  let offset = 0, line = 0, lineStart = 0;
  const position = (end:number) => {
    for (;offset < end; offset++) if (body[offset] === "\n") { line++; lineStart = offset + 1; }
    return {line,column:end - lineStart};
  };
  const mark:Highlight = (start,end,token) => {
    if (decorations.length < 1024) decorations.push({range:{start:position(start),end:position(end)},token});
  };
  const summary:GraphvizResult = incomplete ? {ok:false,reason:"limit"} :
    parseGraphviz(body,skipHighlighting(body) ? undefined : mark);
  if (!summary.ok && summary.reason === "limit") {
    body = body.slice(0,4096).replace(/[\ud800-\udbff]$/,"").split(/\n|\u2028|\u2029/,60).join("\n");
    decorations.length = 0;
  }
  return {body,graphviz:{summary,decorations}};
}
