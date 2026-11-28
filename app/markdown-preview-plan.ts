import type { MarkdownOptions, TextViewBlock, TextViewDocument, TextViewFootnote } from "nsh/base";
import { skipHighlighting } from "./load-budget";

const options = { html: false, images: false };
const virtualizeAfter = 96;
export const sectionSize = 20;
const blockBudget = 384;
const sectionBudget = 768;
// Leave room for the editor viewport without charging for its off-screen lines.
const plainBlockCost = 128;
export const plainBlockName = "preview-plain-block";

type CodeBlock = Extract<TextViewBlock, { type: "codeBlock" }>;
type Entry = ({ block: TextViewBlock } | { note: TextViewFootnote }) & { cost: number };
type Section = { document: TextViewDocument; inset: number };
type Parse = (source: string, options: MarkdownOptions) => TextViewDocument;
type PlainText = (document: TextViewDocument) => string;
type PlainBlock = TextViewBlock[] | string;
type Plan = { kind: "source" } | {
  kind: "formatted";
  sections: Section[];
  virtualize: boolean;
  plainBlocks: PlainBlock[];
};

function isCodeBlock(value: object): value is CodeBlock {
  return "type" in value && value.type === "codeBlock";
}

function renderCost(value: unknown, longCode?: Set<CodeBlock>) {
  let cost = 0;
  const stack = [value];
  while (stack.length > 0) {
    const part = stack.pop();
    if (typeof part === "string") cost += Math.ceil(part.length / 128);
    else if (part && typeof part === "object") {
      if (longCode && isCodeBlock(part) &&
          (skipHighlighting(part.code) || renderCost(part) > blockBudget)) {
        longCode.add(part);
        cost += plainBlockCost;
      } else {
        const children = Array.isArray(part) ? part : Object.values(part);
        if (children.length > blockBudget) return blockBudget + 1;
        for (const child of children) stack.push(child);
        cost++;
      }
    }
    if (cost > blockBudget) return cost;
  }
  return cost;
}

function replaceLongCode(block: TextViewBlock, longCode: Set<CodeBlock>,
  replace: (blocks: TextViewBlock[]) => TextViewBlock): TextViewBlock {
  const visit = (child: TextViewBlock) => replaceLongCode(child, longCode, replace);
  switch (block.type) {
    case "codeBlock": return longCode.has(block) ? replace([block]) : block;
    case "blockquote":
    case "details": return { ...block, children: block.children.map(visit) };
    case "list": return { ...block, items: block.items.map(item => ({ ...item, children: item.children.map(visit) })) };
    default: return block;
  }
}

// Match TextView 0.7.2's block gap and extra space above headings.
function sectionInset(previous: Entry | undefined, first: Entry) {
  const gap = 11.25;
  if (!previous) return 0;
  if ("note" in first) return "note" in previous ? 4 : gap;
  if (first.block.type !== "heading") return gap;
  const sizes = [27, 20, 17, 15, 15, 15];
  const spacing = [1.1, 1.6, 1.4, 1.4, 1.4, 1.4];
  const index = first.block.level - 1;
  const afterHeading = "block" in previous && previous.block.type === "heading";
  return Math.max(gap, sizes[index] * (afterHeading ? 0.6 : spacing[index]));
}

function sectionDocument(entries: Entry[]): TextViewDocument {
  const blocks: TextViewBlock[] = [];
  const footnotes: TextViewFootnote[] = [];
  for (const entry of entries) {
    if ("block" in entry) blocks.push(entry.block);
    else footnotes.push(entry.note);
  }
  return { blocks, footnotes: footnotes.length ? footnotes : undefined };
}

function sectionsFor(entries: Entry[]): Section[] {
  const sections: Section[] = [];
  for (let i = 0; i < entries.length;) {
    let end = i + 1, cost = entries[i].cost;
    while (end < entries.length && end - i < sectionSize && cost + entries[end].cost <= sectionBudget)
      cost += entries[end++].cost;
    sections.push({ document: sectionDocument(entries.slice(i, end)), inset: sectionInset(entries[i - 1], entries[i]) });
    i = end;
  }
  return sections;
}

export function planMarkdownPreview(source: string, parse: Parse): Plan {
  // Parse once before splitting so link definitions and footnote numbering remain global.
  // TextView does not expose source offsets; keep the parsed content for plain serialization.
  let document: TextViewDocument;
  try {
    document = parse(source, options);
  } catch {
    return { kind: "source" };
  }
  const entries: Entry[] = [];
  const plainBlocks: PlainBlock[] = [];
  const replace = (blocks: TextViewBlock[]): TextViewBlock =>
    ({ type: "custom", name: plainBlockName, data: plainBlocks.push(blocks) - 1 });
  let rich = false;
  for (const block of document.blocks) {
    const longCode = new Set<CodeBlock>();
    const cost = renderCost(block, longCode);
    if (cost > blockBudget || (block.type === "codeBlock" && longCode.has(block))) {
      entries.push({ block: replace([block]), cost: blockBudget });
    } else {
      rich = true;
      entries.push({ block: longCode.size ? replaceLongCode(block, longCode, replace) : block, cost });
    }
  }
  for (const note of document.footnotes ?? []) {
    const longCode = new Set<CodeBlock>();
    const cost = renderCost(note, longCode);
    if (cost > blockBudget) {
      // Keep the original label/index; only the content of this note is plain.
      entries.push({ note: { ...note, children: [replace(note.children)] }, cost: blockBudget });
    } else {
      rich = true;
      const children = longCode.size ? note.children.map(block => replaceLongCode(block, longCode, replace)) : note.children;
      entries.push({ note: { ...note, children }, cost });
    }
  }
  if (!rich && plainBlocks.length) return { kind: "source" };
  const virtualize = entries.length > virtualizeAfter ||
    entries.reduce((total, entry) => total + entry.cost, 0) > sectionBudget * 2;
  const sections = virtualize ? sectionsFor(entries) : [{ document: sectionDocument(entries), inset: 0 }];
  return { kind: "formatted", sections, virtualize, plainBlocks };
}

// Serialize only a mounted fallback, not the whole document or any off-screen section.
export function plainBlockText(plainBlocks: PlainBlock[], id: number, serialize: PlainText): string {
  const blocks = plainBlocks[id];
  if (typeof blocks === "string") return blocks;
  if (!blocks) throw new Error("Missing Markdown plain block");
  const code = blocks.length === 1 && blocks[0].type === "codeBlock" ? blocks[0].code : undefined;
  const text = code ?? serialize({ blocks });
  if (code === undefined && !text.trim()) throw new Error("Markdown block has no plain-text representation");
  // A recycled cell can reuse the text without keeping a large AST and its text alive.
  plainBlocks[id] = text;
  return text;
}
