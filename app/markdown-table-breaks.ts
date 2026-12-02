import { TextView } from "nsh/base";
import type { MarkdownOptions, TextViewBlock, TextViewDocument, TextViewInline } from "nsh/base";

const bareBreak = /<br[ \t]*\/?>/i;
export const hasTableBreak = (source:string) => bareBreak.test(source) &&
  (source.includes("|") || /(?:^|\n)[> \t]*(?::[-]+:?|[-]+:)[ \t]*\r?(?:\n|$)/.test(source));

// HTML stays disabled. Only text leaves in an actual parsed table may gain a
// newline; code, destinations, titles, prose and the original source stay intact.
function* cellText(blocks:TextViewBlock[]): Generator<Extract<TextViewInline,{type:"text"}>> {
  function* text(nodes:TextViewInline[]): Generator<Extract<TextViewInline,{type:"text"}>> {
    for (const node of nodes) {
      if (node.type === "text") yield node;
      else if ("content" in node && node.content) yield* text(node.content);
    }
  }
  for (const block of blocks) {
    if (block.type === "table") {
      for (const cell of block.head) yield* text(cell.content);
      for (const row of block.rows ?? []) for (const cell of row) yield* text(cell.content);
    } else if (block.type === "list") {
      for (const item of block.items) yield* cellText(item.children);
    } else if ("children" in block && block.children) yield* cellText(block.children);
  }
}

function* tableText(document:TextViewDocument) {
  yield* cellText(document.blocks);
  for (const note of document.footnotes ?? []) yield* cellText(note.children);
}

export function parseMarkdownTables(source:string, options?:MarkdownOptions | null) {
  const settings = options ?? {html:false,images:false};
  const document = TextView.parse(source, settings);
  if (!hasTableBreak(source)) return document;

  // With HTML off NSH merges raw tags, escaped text and decoded entities into
  // the same leaf. Only ambiguous sources need a companion parse. A same-width
  // tag name distinguishes raw breaks without ever using its links or content.
  let peer: ReturnType<typeof tableText> | undefined;
  if (/\\[<>/]|&(?:#|[a-z][a-z0-9]*;)/i.test(source)) {
    let needsPeer = false;
    for (const {text} of tableText(document)) if (bareBreak.test(text)) { needsPeer = true; break; }
    if (!needsPeer) return document;
    const tagged = source.replace(/<br(?=[ \t]*\/?>)/gi, (tag:string, at:number) => {
      let i = at;
      while (i && source[i-1] === "\\") i--;
      return (at-i) % 2 ? tag : "<qx";
    });
    if (tagged === source) return document;
    peer = tableText(TextView.parse(tagged,settings));
  }
  for (const node of tableText(document)) {
    const other = peer?.next().value?.text;
    if (!bareBreak.test(node.text)) continue;
    // Skip comments and other tags as a unit (including quoted attributes).
    node.text = node.text.replace(/<!--[\s\S]*?(?:-->|$)|<[a-z](?:[^<>"']|"[^"]*"|'[^']*')*>/gi,
      (tag:string, at:number) => /^<br[ \t]*\/?>$/i.test(tag) &&
        (!peer || other?.length === node.text.length && other.startsWith("<qx" + tag.slice(3),at)) ? "\n" : tag);
  }
  return document;
}
