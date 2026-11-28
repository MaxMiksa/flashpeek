import type { MarkdownOptions, TextViewBlock, TextViewDocument, TextViewFootnote } from "nsh/base";
import { skipHighlighting } from "./load-budget";

export const markdownOptions = { html: false, images: false };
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
type Plan = { kind: "source" } | { kind: "short" } | {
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
        if (Array.isArray(part)) {
          if (part.length > blockBudget) return blockBudget + 1;
          for (const child of part) stack.push(child);
        } else {
          const record = part as Record<string, unknown>;
          for (const key in record) stack.push(record[key]);
        }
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

// Only rewrite obvious top-level blocks. Indented/nested constructs and any
// ambiguous marker placement still use TextView's ordinary parsed fallback.
const blockStart = /^(?:[`~]{3}|#{1,6}(?:\s|$)|>|[-+*]\s|\d{1,9}[.)]\s|<|\[.*?\]:)/;

function tableDelimiter(line: string | undefined) {
  if (!line) return false;
  const columns = line.trim().split("|");
  if (columns.length < 2) return false;
  const start = columns[0] === "" ? 1 : 0;
  const end = columns.at(-1) === "" ? columns.length - 1 : columns.length;
  return start < end && columns.slice(start, end).every(column => /^:?-+:?$/.test(column.trim()));
}

function oversizedUtf8(source: string, start: number, end: number) {
  const limit = 64 * 1024;
  if (end - start <= limit / 3) return false;
  let size = end - start;
  for (let i = start; i < end; i++) {
    const char = source.charCodeAt(i);
    if (char >= 0x80) {
      size += char < 0x800 ? 1 : 2;
      if (char >= 0xd800 && char <= 0xdbff && i + 1 < end &&
          (source.charCodeAt(i + 1) & 0xfc00) === 0xdc00) i++;
      if (size > limit) return true;
    }
  }
  return false;
}

function prescan(source: string) {
  const lines = source.split("\n");
  const offsets = [0];
  let nonblank = 0;
  for (const line of lines) {
    offsets.push(offsets[offsets.length - 1] + line.length + 1);
    if (line.trim()) nonblank++;
  }
  const blocks: { start: number; end: number; textStart: number; textEnd: number }[] = [];
  let remaining = nonblank;
  for (let i = 0; i < lines.length;) {
    const start = i;
    const line = lines[i++];
    const fence = /^(`{3,}|~{3,})([^\r\n]*)/.exec(line);
    if (fence && (fence[1][0] === "~" || !fence[2].includes("`"))) {
      let end = i, big = false, occupied = 1;
      for (; end < lines.length; end++) {
        const candidate = lines[end];
        if (candidate.trim()) occupied++;
        const close = /^ {0,3}(`+|~+)[ \t\r]*$/.exec(candidate);
        if (close?.[1][0] === fence[1][0] && close[1].length >= fence[1].length) break;
        big ||= candidate.length - Number(candidate.endsWith("\r")) > 2048 || end - i >= 1500 ||
          offsets[end + 1] - offsets[i] > 64 * 1024;
      }
      if (big || oversizedUtf8(source, offsets[i], Math.min(source.length, offsets[end]))) {
        blocks.push({ start: offsets[start], end: offsets[Math.min(lines.length, end + 1)],
          textStart: offsets[i], textEnd: offsets[end] });
        remaining -= occupied;
      }
      i = end + 1;
      continue;
    }
    if ((start === 0 || !lines[start - 1].trim()) && /^\S/.test(line) && line.includes("|") &&
        !blockStart.test(line) && tableDelimiter(lines[i])) {
      let end = i + 1;
      while (end < lines.length && /^\S/.test(lines[end]) && lines[end].includes("|") &&
             !blockStart.test(lines[end])) end++;
      if (end - start >= 120) {
        blocks.push({ start: offsets[start], end: offsets[end], textStart: offsets[start], textEnd: offsets[end] });
        remaining -= end - start;
      }
      i = end;
    }
  }
  return { blocks, remaining, nonblank, lines: lines.length };
}

export function planMarkdownPreview(source: string, parse: Parse, options: MarkdownOptions = markdownOptions): Plan {
  const scan = prescan(source);
  const prefix = "PREVIEWBLOCK" + source.length + "X";
  const blocks = source.includes(prefix) ? [] : scan.blocks;
  // Parse once before splitting so link definitions and footnote numbering remain global.
  let document: TextViewDocument;
  let plainBlocks: PlainBlock[] = [];
  const placeholders = new Map<TextViewBlock, number>();
  try {
    if (blocks.length) {
      // When almost all content is one raw block there is nothing to format.
      // Raw HTML block syntax may hide a fence, so keep the parser as arbiter there.
      if (blocks.length === 1 && scan.remaining <= 1 && scan.nonblank - scan.remaining > scan.remaining * 8 &&
          !/^\s*</m.test(source.slice(0, blocks[0].start))) return { kind: "source" };
      let end = 0;
      const pieces: string[] = [];
      for (let id = 0; id < blocks.length; id++) {
        const block = blocks[id];
        pieces.push(source.slice(end, block.start), "\n\n" + prefix + id + "\n\n");
        end = block.end;
      }
      pieces.push(source.slice(end));
      document = parse(pieces.join(""), options);
      const sentinels = new Map(blocks.map((_, id) => [prefix + id, id]));
      const found = new Set<number>();
      for (const block of document.blocks) {
        if (block.type !== "paragraph" || block.content.length !== 1 || block.content[0].type !== "text") continue;
        const id = sentinels.get(block.content[0].text);
        if (id !== undefined) { placeholders.set(block, id); found.add(id); }
      }
      if (placeholders.size === blocks.length && found.size === blocks.length)
        plainBlocks = blocks.map(block => source.slice(block.textStart, block.textEnd));
      else {
        placeholders.clear();
        document = parse(source, options);
      }
    } else if (source.length <= 4096 && scan.lines <= 40 && !skipHighlighting(source)) return { kind: "short" };
    else document = parse(source, options);
  } catch {
    return { kind: "source" };
  }
  const entries: Entry[] = [];
  const placeholder = (data: number): TextViewBlock => ({ type: "custom", name: plainBlockName, data });
  const replace = (raw: TextViewBlock[]) => placeholder(plainBlocks.push(raw) - 1);
  let rich = false;
  for (const block of document.blocks) {
    const id = placeholders.get(block);
    if (id !== undefined) {
      entries.push({ block: placeholder(id), cost: plainBlockCost });
      continue;
    }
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
