import type { MarkdownOptions, TextViewBlock, TextViewDocument, TextViewFootnote, TextViewInline, TextViewTable } from "nsh/base";
import { skipHighlighting } from "./load-budget";
import { markdownTableColumns, markdownTableRowColumns } from "./markdown-table";
import { markdownBlockGap, markdownHeadingGap } from "./preview-layout";
import { markdownSourceLines } from "./markdown-reading-position";

export const markdownOptions = { html: false, images: false };
const virtualizeAfter = 96;
export const sectionSize = 20;
const blockBudget = 384;
const sectionBudget = 768;
// Leave room for the editor viewport without charging for its off-screen lines.
const plainBlockCost = 128;
// TextView.parse builds each row before padding or trimming it to the header width.
const tableCellBudget = 8192;
export const plainBlockName = "preview-plain-block";
export const tableBlockName = "preview-grid";

type CodeBlock = Extract<TextViewBlock, { type: "codeBlock" }>;
type Entry = ({ block: TextViewBlock } | { note: TextViewFootnote }) & { cost: number; sourceLine?: number };
export type Section = { document: TextViewDocument; inset: number; sourceLine?: number };
export function autoOpenOutline(headings:number, exceedsThreePages:boolean) {
  return headings > 5 || headings > 0 && exceedsThreePages;
}
export function hasMarkdownHeadingSyntax(source: string) {
  return /^(?: {0,3}#{1,6}(?:[ \t]|$)| {0,3}(?:=+|-+)[ \t\r]*$)/m.test(source);
}
export type OutlineEntry = { section: number; label: string; level: number };
type Parse = (source: string, options: MarkdownOptions) => TextViewDocument;
type PlainText = (document: TextViewDocument) => string;
type PlainBlock = TextViewBlock[] | string;
export type MarkdownPlan = { kind: "source" } | { kind: "short" } | {
  kind: "formatted";
  sections: Section[];
  virtualize: boolean;
  plainBlocks: PlainBlock[];
  tables: TextViewTable[];
  outline: OutlineEntry[];
};
type Stage = { section: Section; plainBlocks: PlainBlock[]; tables: TextViewTable[] };

export function inlineLabel(content: TextViewInline[], limit = 256) {
  let text = "";
  const stack = [{ content, at:0 }];
  while (stack.length && text.length < limit) {
    const group = stack.at(-1)!;
    const node = group.content[group.at++];
    if (!node) { stack.pop(); continue; }
    if ("content" in node && node.content) stack.push({ content:node.content, at:0 });
    else if ("text" in node && node.text) text += node.text.slice(0, limit - text.length);
    else if (node.type === "code") text += node.code.slice(0, limit - text.length);
    else if (node.type === "image") text += node.alt?.slice(0, limit - text.length) ?? "";
    else if (node.type === "break") text += " ";
    else if (node.type === "math") text += node.tex.slice(0, limit - text.length);
  }
  return text.trim();
}

function blockSourceLine(block: TextViewBlock, locator: ReturnType<typeof markdownSourceLines>, depth = 0): number | undefined {
  if (depth >= 32) return;
  switch (block.type) {
    case "heading": return locator.find("heading",inlineLabel(block.content));
    case "paragraph": return locator.find("text",inlineLabel(block.content));
    case "table": return locator.find("text",block.head.slice(0,8).map(cell => inlineLabel(cell.content,48)).join(" "));
    case "rule": return locator.find("rule","");
    case "codeBlock": return locator.find("verbatim",block.code.trimStart().split(/\r?\n/,1)[0]) ??
      locator.find("text",block.code.trimStart().split(/\r?\n/,1)[0]);
    case "math": return locator.find("verbatim",block.tex.trimStart().split(/\r?\n/,1)[0]);
    case "custom": return typeof block.data === "string" ?
      locator.find("verbatim",block.data.trimStart().split(/\r?\n/,1)[0]) : undefined;
    case "details": return locator.find("text",inlineLabel(block.summary));
    case "blockquote": return block.children[0] && blockSourceLine(block.children[0],locator,depth + 1);
    case "list": {
      const first = block.items[0]?.children[0];
      return first && blockSourceLine(first,locator,depth + 1);
    }
  }
}

function isCodeBlock(value: object): value is CodeBlock {
  return "type" in value && value.type === "codeBlock";
}

// Leave ordinary small tables inside their existing TextView: no extra scroll
// host, measurement signal or nested rich-text tree for a few short cells.
function needsTableViewport(table:TextViewTable) {
  const rows = table.rows ?? [];
  if (rows.length > 8 || table.head.length > 7) return true;
  const short = (row:TextViewTable["head"]) => row.every(cell =>
    cell.content.length <= 1 && cell.content.every(node => node.type === "text" && node.text.length <= 48));
  return !short(table.head) || !rows.every(short);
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
  if (!previous) return 0;
  if ("note" in first) return "note" in previous ? 4 : markdownBlockGap;
  if (first.block.type !== "heading") return markdownBlockGap;
  const afterHeading = "block" in previous && previous.block.type === "heading";
  return markdownHeadingGap(first.block.level, afterHeading);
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

export function firstMarkdownFrame(source: string, height: number, scale = 1) {
  const lineLimit = Math.max(8, Math.min(40, Math.ceil((height - 52) / (16 * scale))));
  const prefix = source.slice(0, 4096);
  const limit = prefix.length;
  let start = 0, boundary = 0, fence = "", sawText = false;
  for (let i = 0; i < lineLimit && start < limit; i++) {
    const next = prefix.indexOf("\n", start);
    if (next < 0) break;
    const line = prefix.slice(start, next);
    const marker = /^ {0,3}(`{3,}|~{3,})(.*)$/.exec(line.trimEnd());
    if (marker && !fence) fence = marker[1];
    else if (marker && marker[1][0] === fence[0] && marker[1].length >= fence.length && !marker[2].trim())
      fence = "";
    if (!fence && sawText && !line.trim()) boundary = next + 1;
    if (line.trim()) sawText = true;
    start = next + 1;
  }
  const complete = limit === source.length && (start === limit || prefix.indexOf("\n", start) < 0);
  const text = complete ? source : prefix.slice(0, boundary || start || limit);
  return { text, complete, plain: tableRanges(text.split(/\r\n?|\n/)).oversized.length > 0 };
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

// A conservative lexical upper bound, not a Markdown parser. Count even
// pipe-less body lines and include candidates inside containers and fences;
// a fence-like line inside another block need not actually open a fence.
function tableRanges(lines: string[]) {
  const oversized: { start: number; end: number }[] = [];
  const blank = /^[ \t]*$/;
  let hasTable = false, cells = 0;
  for (let end = 0; end < lines.length;) {
    const start = end++;
    if (blank.test(lines[start])) continue;
    while (end < lines.length && !blank.test(lines[end])) end++;
    for (let i = start + 1; i < end; i++) {
      const columns = markdownTableColumns(lines[i - 1], lines[i]);
      if (!columns) continue;
      hasTable = true;
      let nextCells = cells + columns;
      for (let row = i + 1; row < end && nextCells <= tableCellBudget; row++)
        nextCells += Math.max(columns, markdownTableRowColumns(lines[row]));
      if (nextCells > tableCellBudget) {
        oversized.push({ start:i - 1, end });
        break;
      }
      cells = nextCells;
    }
  }
  return { oversized, hasTable };
}

export function canParseMarkdownForSearch(source: string) {
  return !tableRanges(source.split(/\r\n?|\n/)).oversized.length && !oversizedUtf8(source, 0, source.length);
}

function prescan(source: string) {
  const lines = source.split(/\r\n?|\n/);
  const offsets = [0];
  const { oversized, hasTable } = tableRanges(lines);
  let nonblank = 0;
  for (const line of lines) {
    const end = offsets.at(-1)! + line.length;
    offsets.push(end + (source.startsWith("\r\n", end) ? 2 : end < source.length ? 1 : 0));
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
  }
  for (const {start, end} of oversized) {
    const from = offsets[start], to = offsets[end];
    blocks.push({start:from, end:to, textStart:from, textEnd:to});
  }
  blocks.sort((a, b) => a.start - b.start);
  const merged: typeof blocks = [];
  for (const block of blocks) {
    const previous = merged.at(-1);
    if (previous && previous.end > block.start) {
      previous.end = Math.max(previous.end, block.end);
      previous.textStart = previous.start;
      previous.textEnd = previous.end;
    } else merged.push(block);
  }
  return { blocks:merged, offsets, remaining, nonblank, lines:lines.length, hasTable, unsafeTable:oversized.length > 0 };
}

export function* stageMarkdownPreview(source: string, parse: Parse, options: MarkdownOptions = markdownOptions,
  outlineWanted = false, trackPosition = false,
  onHeadings?: (headings: OutlineEntry[]) => void): Generator<Stage | undefined, MarkdownPlan> {
  const scan = prescan(source);
  const prefix = "PREVIEWBLOCK" + source.length + "X";
  const blocks = source.includes(prefix) ? [] : scan.blocks;
  if (!blocks.length && scan.unsafeTable) return { kind: "source" };
  // Parse once before splitting so link definitions and footnote numbering remain global.
  let document: TextViewDocument;
  let plainBlocks: PlainBlock[] = [];
  const placeholders = new Map<TextViewBlock, number>();
  try {
    if (blocks.length) {
      // When almost all content is one raw block there is nothing to format.
      // Raw HTML block syntax may hide a fence, so keep the parser as arbiter there.
      if (!scan.unsafeTable && blocks.length === 1 && scan.remaining <= 1 && scan.nonblank - scan.remaining > scan.remaining * 8 &&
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
        if (scan.unsafeTable) return { kind: "source" };
        placeholders.clear();
        document = parse(source, options);
      }
    } else if (!trackPosition && !outlineWanted && !scan.hasTable && source.length <= 4096 && scan.lines <= 40 && !skipHighlighting(source))
      return { kind: "short" };
    else document = parse(source, options);
  } catch {
    return { kind: "source" };
  }
  // The opening decision needs the parser's real top-level headings, not
  // heading-like lines in fences, HTML blocks, tables or list items.
  let headingLabels: Map<TextViewBlock,string> | undefined;
  if (onHeadings) {
    headingLabels = new Map();
    const headings: OutlineEntry[] = [];
    for (const block of document.blocks) {
      if (block.type !== "heading") continue;
      const label = inlineLabel(block.content);
      if (!label) continue;
      headingLabels.set(block,label);
      headings.push({section:headings.length,label,level:block.level});
    }
    onHeadings(headings);
    yield undefined;
  }
  const sections: Section[] = [], tables: TextViewTable[] = [];
  const locator = trackPosition ? markdownSourceLines(source) : undefined;
  const outline: OutlineEntry[] = [];
  const entries: Entry[] = [];
  let previous: Entry | undefined, total = 0, costInSection = 0;
  function seal(): Stage {
    const {sourceLine} = entries[0];
    const section = { document:sectionDocument(entries), inset:sectionInset(previous, entries[0]),
      ...(sourceLine === undefined ? {} : {sourceLine}) };
    previous = entries.at(-1);
    entries.length = costInSection = 0;
    sections.push(section);
    return { section, plainBlocks, tables };
  }
  function* add(entry: Entry, heading?: Omit<OutlineEntry, "section">) {
    if (entries.length && (heading || trackPosition && "block" in entries[0] || entries.length >= sectionSize || costInSection + entry.cost > sectionBudget))
      yield seal();
    if (heading) outline.push({ section:sections.length, ...heading });
    entries.push(entry);
    total += entry.cost;
    costInSection += entry.cost;
    yield undefined;
  }
  const placeholder = (data: number): TextViewBlock => ({ type: "custom", name: plainBlockName, data });
  const replace = (raw: TextViewBlock[]) => placeholder(plainBlocks.push(raw) - 1);
  let rich = false;
  for (const block of document.blocks) {
    const id = placeholders.get(block);
    if (id !== undefined) {
      let sourceLine: number | undefined;
      if (locator) {
        sourceLine = scan.offsets.indexOf(blocks[id].start);
        const nextLine = scan.offsets.indexOf(blocks[id].end,sourceLine + 1);
        locator.advance(nextLine >= 0 ? nextLine : scan.lines);
      }
      yield* add({ block: placeholder(id), cost: plainBlockCost, sourceLine });
      rich ||= scan.unsafeTable;
      continue;
    }
    const longCode = new Set<CodeBlock>();
    const cost = renderCost(block, longCode);
    const sourceLine = locator && blockSourceLine(block,locator);
    if (block.type === "table" && (cost > blockBudget || needsTableViewport(block))) {
      rich = true;
      const data = tables.push(block) - 1;
      yield* add({ block:{ type:"custom", name:tableBlockName, data }, cost:cost > blockBudget ? sectionBudget : cost, sourceLine });
    } else if (block.type !== "heading" && (cost > blockBudget || (block.type === "codeBlock" && longCode.has(block)))) {
      yield* add({ block: replace([block]), cost: blockBudget, sourceLine });
    } else {
      rich = true;
      const label = outlineWanted && block.type === "heading" ?
        (headingLabels ? headingLabels.get(block) : inlineLabel(block.content)) : "";
      const heading = label && block.type === "heading" ? { label, level:block.level } : undefined;
      yield* add({ block: longCode.size ? replaceLongCode(block, longCode, replace) : block, cost, sourceLine }, heading);
    }
  }
  for (const note of document.footnotes ?? []) {
    const longCode = new Set<CodeBlock>();
    const cost = renderCost(note, longCode);
    if (cost > blockBudget) {
      // Keep the original label/index; only the content of this note is plain.
      yield* add({ note: { ...note, children: [replace(note.children)] }, cost: blockBudget });
    } else {
      rich = true;
      const children = longCode.size ? note.children.map(block => replaceLongCode(block, longCode, replace)) : note.children;
      yield* add({ note: { ...note, children }, cost });
    }
  }
  if (!rich && plainBlocks.length) return { kind: "source" };
  if (entries.length) yield seal();
  const virtualize = sections.length > 1 || document.blocks.length > virtualizeAfter || total > sectionBudget * 2;
  return { kind: "formatted", sections, virtualize, plainBlocks, tables, outline };
}

export function planMarkdownPreview(source: string, parse: Parse, options = markdownOptions, outlineWanted = false, trackPosition = false): MarkdownPlan {
  const stages = stageMarkdownPreview(source, parse, options, outlineWanted, trackPosition);
  for (;;) {
    const step = stages.next();
    if (step.done) return step.value;
  }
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
