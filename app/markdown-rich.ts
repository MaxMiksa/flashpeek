import type { TextViewDocument } from "nsh/base";

export const diagramBlock = "preview-mermaid";

export function boundedFormula(tex:string) {
  if (!tex.trim() || tex.length > 768 || /\\(?:[egx]?def|let|newcommand|renewcommand|providecommand|input|include|require|href|url|html\w*|includegraphics)\b/i.test(tex))
    return false;
  let depth = 0, commands = 0, scripts = 0;
  for (let i = 0; i < tex.length; i++) {
    const c = tex[i];
    if (c === "\\") { if (++commands > 96) return false; if (!/[a-z]/i.test(tex[i+1] ?? "")) i++; }
    else if (c === "{" && ++depth > 16 || c === "}" && --depth < 0) return false;
    if ((c === "^" || c === "_") && ++scripts > 48) return false;
  }
  return depth === 0;
}

/** TextView's native RaTeX renderer handles the accepted TeX. All images are
 * replaced or removed before a renderer can see their URL. Mermaid is parsed
 * only when its custom block is mounted, not when the document is scanned. */
export function prepareRichMarkdown(document:TextViewDocument, office:boolean,
  image?: (url:string) => {src:string;width:number;height:number} | undefined): TextViewDocument {
  let formulaBudget = 8192, diagramBudget = 24, formulaCount = 48;
  function walk(value:unknown, block:boolean, depth:number): unknown {
    if (!value || typeof value !== "object") return value;
    if (depth > 48) throw Error("Markdown nesting limit");
    if (Array.isArray(value)) {
      let copy: unknown[] | undefined;
      for (let i = 0; i < value.length; i++) {
        const child = walk(value[i], block, depth + 1);
        if (child !== value[i]) (copy ??= value.slice())[i] = child;
      }
      return copy ?? value;
    }
    const node = value as Record<string,unknown>;
    if (node.type === "image" && typeof node.src === "string") {
      const validated = office ? image?.(node.src) : undefined;
      return validated ? {...node,...validated} : {type:"text",text:node.alt ?? ""};
    }
    if (node.type === "math" && typeof node.tex === "string") {
      const tex = node.tex;
      if (!office && formulaCount > 0 && tex.length <= formulaBudget && boundedFormula(tex)) {
        formulaCount--;
        formulaBudget -= tex.length;
        return node;
      }
      return block ? {type:"codeBlock",code:"$$\n" + tex + "\n$$"} : {type:"text",text:"$" + tex + "$"};
    }
    if (node.type === "codeBlock" && !office && node.language === "mermaid" && typeof node.code === "string" &&
        node.code.length <= 4096 && diagramBudget-- > 0)
      return {type:"custom",name:diagramBlock,data:node.code};
    let copy: Record<string, unknown> | undefined;
    for (const key of Object.keys(node)) {
      const child = walk(node[key], key === "blocks" || key === "children", depth + 1);
      if (child !== node[key]) (copy ??= {...node})[key] = child;
    }
    return copy ?? node;
  }
  return walk(document, true, 0) as TextViewDocument;
}

type DiagramNode = {id:string; label:string; shape:"box" | "round" | "decision" | "endpoint"};
type DiagramEdge = {from:string; to:string; label:string; dashed:boolean; arrow:boolean};
export type Diagram = {nodes:DiagramNode[]; edges:DiagramEdge[]; kind:"graph" | "sequence"; direction:"TD" | "LR" | "BT" | "RL"};

/** Deliberately small Mermaid grammar. No directives, links, styles, HTML,
 * callbacks or evaluation. An unfamiliar statement leaves the whole fence intact. */
export function parseMermaid(source:string): Diagram | undefined {
  if (source.length > 4096) return;
  const lines = source.split(/\r?\n/).map(line => line.trim()).filter(line => line && !/^%%(?!\{)/.test(line));
  const header = lines.shift()?.replace(/;$/, "") ?? "";
  if (!lines.length || lines.length > 48) return;
  const flow = /^(?:graph|flowchart)\s+(TB|TD|LR|RL|BT)$/.exec(header);
  const state = /^stateDiagram(?:-v2)?$/.test(header), sequence = header === "sequenceDiagram";
  if (!flow && !state && !sequence) return;
  const direction = (flow?.[1] === "TB" ? "TD" : flow?.[1] ?? "TD") as Diagram["direction"];
  const nodes = new Map<string,DiagramNode>(), edges:DiagramEdge[] = [];
  const idToken = "[A-Za-z_][\\w-]{0,39}?";
  const point = new RegExp("^(" + idToken + ")(?:\\[([^\\]\\r\\n]*)\\]|\\(([^)\\r\\n]*)\\)|\\{([^}\\r\\n]*)\\})?$");
  const quote = (label:string) => label.replace(/^"(.*)"$/, "$1").trim();
  function add(id:string, label?:string, shape:DiagramNode["shape"]="box") {
    if (!nodes.has(id) || label !== undefined) nodes.set(id,{id,label:label === undefined ? id : quote(label),shape});
    return id;
  }
  function node(token:string, end = false) {
    if (state && token === "[*]") return add(end ? "@end" : "@start", "●", "endpoint");
    const m = point.exec(token.trim());
    if (!m) return;
    return add(m[1], m[2] ?? m[3] ?? m[4], m[3] !== undefined ? "round" : m[4] !== undefined ? "decision" : "box");
  }
  for (const statement of lines) {
    const line = statement.replace(/;$/, "").trim();
    if (sequence) {
      const actor = /^(?:participant|actor)\s+([A-Za-z_]\w{0,39})(?:\s+as\s+(.+))?$/.exec(line);
      if (actor) { add(actor[1],actor[2]); continue; }
      const message = /^([A-Za-z_]\w{0,39})\s*(-->>|->>|-->|->)\s*([A-Za-z_]\w{0,39})\s*:\s*(.+)$/.exec(line);
      if (!message) return;
      edges.push({from:add(message[1]),to:add(message[3]),label:message[4],arrow:true,dashed:message[2].startsWith("--")});
    } else {
      const alias = state && /^state\s+"([^"]+)"\s+as\s+([A-Za-z_]\w{0,39})$/.exec(line);
      if (alias) { add(alias[2],alias[1],"round"); continue; }
      // Whitespace, brackets or a lazy id boundary delimit the arrow, so
      // both A-->B and A[label] -->|yes| B[value] work.
      const edge = /^(.+?)\s*(-->|-\.->|==>|---)\s*(?:\|([^|]*)\|\s*)?(.+)$/.exec(line);
      if (!edge) { if (!node(line)) return; continue; }
      const parts = state ? /^([^:]+)(?::\s*(.*))?$/.exec(edge[4]) : [edge[4],edge[4]];
      const target = parts && node(parts[1],true);
      const from = node(edge[1]);
      if (!from || !target) return;
      edges.push({from,to:target,label:edge[3] ?? parts?.[2] ?? "",arrow:edge[2] !== "---",dashed:edge[2] === "-.->"});
    }
  }
  if (!nodes.size || nodes.size > (sequence ? 8 : 20) || edges.length > 32 ||
      [...nodes.values()].some(n => !n.label || n.label.length > 80) || edges.some(e => e.label.length > 100)) return;
  return {kind:sequence ? "sequence" : "graph",direction,nodes:[...nodes.values()],edges};
}

export function slideSections(body:string) {
  const headers = [...body.matchAll(/^## (?:Slide |第 )([1-9]\d*)\/\d+(?: 页)?(?=\s|$)/gm)];
  return new Map(headers.map((header,i) => [Number(header[1]),body.slice(header.index, headers[i+1]?.index)]));
}
