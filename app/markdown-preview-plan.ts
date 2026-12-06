import type { MarkdownOptions, TextViewBlock, TextViewDocument, TextViewFootnote, TextViewInline, TextViewTable } from "nsh/base";
import { skipHighlighting } from "./load-budget";
import { markdownTableColumns, markdownTableRowColumns } from "./markdown-table";
import { markdownBlockGap, markdownHeadingGap, markdownLayoutSample, markdownListItemGap } from "./preview-layout";
import { markdownSourceLines } from "./markdown-reading-position";

export const markdownOptions = { html: false, images: false };
const virtualizeAfter = 96;
export const sectionSize = 20;
const blockBudget = 384;
const sectionBudget = 768;
// Leave room for the editor viewport without charging for its off-screen lines.
const plainBlockCost = 128;
const maxSplitDepth = 24;
// TextView.parse builds each row before padding or trimming it to the header width.
const tableCellBudget = 8192;
export const plainBlockName = "preview-plain-block";
export const tableBlockName = "preview-grid";

type CodeBlock = Extract<TextViewBlock, { type: "codeBlock" }>;
type Entry = ({ block: TextViewBlock } | { note: TextViewFootnote } | { noteBody: TextViewBlock[] }) &
  { cost: number; sourceLine?: number; continued?: boolean };
type Fragment = { block: TextViewBlock; cost: number; anchor: TextViewBlock; rich: boolean };
export type Section = { document: TextViewDocument; inset: number; sourceLine?: number; noteContinuation?: boolean };
export function autoOpenOutline(headings:number, exceedsThreePages:boolean) {
  return headings > 5 || headings > 0 && exceedsThreePages;
}
export function hasMarkdownHeadingSyntax(source: string) {
  return /^(?: {0,3}#{1,6}(?:[ \t]|$)| {0,3}(?:=+|-+)[ \t\r]*$)/m.test(source);
}
export type OutlineEntry = { section: number; label: string; level: number };

function markdownFence(line:string, fence:string) {
  const marker = /^ {0,3}(`{3,}|~{3,})(.*)$/.exec(line);
  if (!marker) return fence;
  if (fence) return marker[1][0] === fence[0] && marker[1].length >= fence.length && !marker[2].trim() ? "" : fence;
  return marker[1][0] === "~" || !marker[2].includes("`") ? marker[1] : "";
}

export function openingMarkdownHeadings(source:string): OutlineEntry[] {
  const result: OutlineEntry[] = [];
  let fence = "", paragraph = "", html = false;
  for (const line of markdownLayoutSample(source).split(/\r\n?|\n/,320)) {
    const previous = fence;
    fence = markdownFence(line,fence);
    if (fence || previous) { paragraph = ""; continue; }
    if (/^ {0,3}</.test(line)) html = true;
    if (!line.trim()) html = false;
    if (html) { paragraph = ""; continue; }
    const atx = /^ {0,3}(#{1,6})(?:[ \t]+|$)(.*)/.exec(line);
    const setext = /^ {0,3}(=+|-+)[ \t]*$/.exec(line);
    const level = atx ? atx[1].length : setext && paragraph ? (setext[1][0] === "=" ? 1 : 2) : 0;
    const label = (atx ? atx[2].replace(/(?:^|[ \t])#+[ \t]*$/,"") : level ? paragraph : "").trim().slice(0,256);
    if (label) result.push({section:result.length,label,level});
    paragraph = !atx && !setext && !/^ {0,3}(?:>|[-+*][ \t]|\d{1,9}[.)][ \t]|[ \t]|\[[^\]]+\]:)/.test(line)
      ? line.trim() : "";
  }
  return result;
}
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

// Multi-column tables share the content-aware track policy even when short.
// A small single-column table has no tracks to balance.
function needsTableViewport(table:TextViewTable) {
  const rows = table.rows ?? [];
  if (rows.length > 8 || table.head.length > 1) return true;
  const short = (row:TextViewTable["head"]) => row.every(cell =>
    cell.content.length <= 1 && cell.content.every(node => node.type === "text" && node.text.length <= 48));
  return !short(table.head) || !rows.every(short);
}

function renderCost(value: unknown, longCode?: Set<CodeBlock>, limit = blockBudget) {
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
          if (part.length > limit) return limit + 1;
          for (const child of part) stack.push(child);
        } else {
          const record = part as Record<string, unknown>;
          for (const key in record) stack.push(record[key]);
        }
        cost++;
      }
    }
    if (cost > limit) return cost;
  }
  return cost;
}

const plainPlaceholder = (data: number): TextViewBlock => ({ type:"custom", name:plainBlockName, data });
const storePlain = (plain: PlainBlock[], blocks: TextViewBlock[]) => plainPlaceholder(plain.push(blocks) - 1);

function replaceLongCode(block: TextViewBlock, longCode: Set<CodeBlock>, plain: PlainBlock[]): TextViewBlock {
  const visit = (child: TextViewBlock) => replaceLongCode(child, longCode, plain);
  switch (block.type) {
    case "codeBlock": return longCode.has(block) ? storePlain(plain,[block]) : block;
    case "blockquote":
    case "details": return { ...block, children: block.children.map(visit) };
    case "list": return { ...block, items: block.items.map(item => ({ ...item, children: item.children.map(visit) })) };
    default: return block;
  }
}

function* childBatches(children: TextViewBlock[], plain: PlainBlock[], limit: number, depth: number) {
  let blocks: TextViewBlock[] = [], cost = 0, anchor: TextViewBlock | undefined;
  for (const child of children) {
    for (const fragment of blockFragments(child, plain, limit, depth)) {
      if (blocks.length && cost + fragment.cost > Math.min(blockBudget, limit)) {
        yield { blocks, cost, anchor: anchor! };
        blocks = []; cost = 0; anchor = undefined;
      }
      anchor ??= fragment.anchor;
      blocks.push(fragment.block);
      cost += fragment.cost;
    }
  }
  if (anchor) yield { blocks, cost, anchor };
}

// A list item or disclosure has one marker/control, so keep it intact. Its
// children can use a full section; only an exceptional remainder is plain.
function atomicChildren(children: TextViewBlock[], plain: PlainBlock[], limit: number, depth: number) {
  const blocks: TextViewBlock[] = [];
  let cost = 0;
  for (let i = 0; i < children.length; i++) {
    const room = limit - cost - (i + 1 < children.length ? plainBlockCost : 0);
    const checkpoint = plain.length, kept = blocks.length;
    let added = 0;
    for (const fragment of blockFragments(children[i], plain, room, depth)) {
      added += fragment.cost;
      if (added > room) {
        plain.length = checkpoint;
        blocks.length = kept;
        blocks.push(storePlain(plain,children.slice(i)));
        return { blocks, cost:cost + plainBlockCost };
      }
      blocks.push(fragment.block);
    }
    cost += added;
  }
  return { blocks, cost };
}

function* blockFragments(block: TextViewBlock, plain: PlainBlock[], limit = sectionBudget, depth = 0): Generator<Fragment> {
  const softLimit = Math.min(blockBudget, limit);
  const longCode = new Set<CodeBlock>();
  const cost = renderCost(block, longCode, softLimit);
  if (cost <= softLimit && !(block.type === "codeBlock" && longCode.has(block))) {
    yield { block:longCode.size ? replaceLongCode(block, longCode, plain) : block, cost, anchor:block, rich:true };
  } else if (block.type === "list" && depth < maxSplitDepth && limit >= plainBlockCost) {
    const overhead = renderCost({ ...block, items:[] });
    let items: typeof block.items = [], size = overhead, start = 0;
    const fragment = (): Fragment => ({
      block:{ ...block, items, ...(block.ordered && start ? {start:(block.start ?? 1) + start} : {}) },
      cost:size, anchor:block.items[start]?.children[0] ?? block, rich:true,
    });
    for (const item of block.items) {
      const shell = renderCost({ ...item, children:[] });
      const longCode = new Set<CodeBlock>();
      let itemCost = renderCost(item, longCode, Math.min(blockBudget, limit - overhead));
      let value = item;
      if (itemCost > Math.min(blockBudget, limit - overhead)) {
        const content = atomicChildren(item.children, plain, limit - overhead - shell, depth + 1);
        value = { ...item, children:content.blocks };
        itemCost = content.cost + shell;
      } else if (longCode.size) {
        value = { ...item, children:item.children.map(child => replaceLongCode(child, longCode, plain)) };
      }
      if (items.length && size + itemCost > softLimit) {
        yield fragment();
        start += items.length; items = []; size = overhead;
      }
      items.push(value);
      size += itemCost;
    }
    if (items.length) yield fragment();
  } else if (block.type === "blockquote" && depth < maxSplitDepth && limit >= plainBlockCost) {
    const {alert, ...quote} = block;
    const overhead = renderCost({ ...block, children:[] });
    let first = true;
    for (const batch of childBatches(block.children, plain, limit - overhead, depth + 1)) {
      yield { block:{ ...quote, children:batch.blocks, ...(first && alert ? {alert} : {}) },
        cost:batch.cost + overhead, anchor:batch.anchor, rich:true };
      first = false;
    }
  } else if (block.type === "details" && depth < maxSplitDepth) {
    const overhead = renderCost({ ...block, children:[] });
    if (overhead + plainBlockCost <= limit) {
      const content = atomicChildren(block.children, plain, limit - overhead, depth + 1);
      yield { block:{ ...block, children:content.blocks }, cost:content.cost + overhead, anchor:block, rich:true };
      return;
    }
    yield { block:storePlain(plain,[block]), cost:plainBlockCost, anchor:block, rich:false };
  } else {
    yield { block:storePlain(plain,[block]), cost:plainBlockCost, anchor:block, rich:false };
  }
}

// Match TextView 0.7.2's block gap and extra space above headings.
function sectionInset(previous: Entry | undefined, first: Entry) {
  if (!previous) return 0;
  if (first.continued) return "noteBody" in first ? 4 :
    "block" in first && first.block.type === "list" ? markdownListItemGap : 0;
  if (!("block" in first)) return "block" in previous ? markdownBlockGap : 4;
  if (first.block.type !== "heading") return markdownBlockGap;
  const afterHeading = "block" in previous && previous.block.type === "heading";
  return markdownHeadingGap(first.block.level, afterHeading);
}

function sectionDocument(entries: Entry[]): TextViewDocument {
  const blocks: TextViewBlock[] = [];
  const footnotes: TextViewFootnote[] = [];
  for (const entry of entries) {
    if ("block" in entry) blocks.push(entry.block);
    else if ("note" in entry) footnotes.push(entry.note);
    else blocks.push(...entry.noteBody);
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
    fence = markdownFence(line.trimEnd(),fence);
    if (!fence && sawText && !line.trim()) boundary = next + 1;
    if (line.trim()) sawText = true;
    start = next + 1;
  }
  const complete = limit === source.length && (start === limit || prefix.indexOf("\n", start) < 0);
  const text = complete ? source : prefix.slice(0, boundary || start || limit);
  return { text, complete, plain: tableRanges(text.split(/\r\n?|\n/)).oversized.length > 0 };
}

// Definitions can follow the first viewport. Scan only candidate lines and
// append only definitions the bounded prefix can use, never the intervening prose.
export function markdownOpeningSource(source:string, prefix:string) {
  if (source.length === prefix.length || !prefix.includes("[")) return prefix;
  const label = (value:string) => value.trim().replace(/\s+/g," ").toLowerCase();
  const wanted = new Set(Array.from(prefix.matchAll(/\[([^\[\]\r\n]{1,256})\]/g), m => label(m[1])));
  if (!wanted.size) return prefix;
  const definitions: string[] = [];
  const candidates = /^ {0,3}(?:`{3,}[^\r\n]*|~{3,}[^\r\n]*|<[^\r\n]*|\[([^\[\]\r\n]{1,256})\]:[^\r\n]*)/gm;
  let fence = "", size = 0, previousEnd = -1, opaque = false;
  for (const match of source.matchAll(candidates)) {
    const at = match.index, line = match[0];
    const before = fence;
    fence = markdownFence(line,fence);
    if (fence || before) continue;
    // Don't promote ambiguous definitions from an HTML block or a nested
    // fence to interactive links. The authoritative parse handles those.
    if (/^ {0,3}</.test(line)) { opaque = true; continue; }
    const end = at + line.length;
    const eol = at - (source.slice(at - 2,at) === "\r\n" ? 2 : 1);
    const previousLine = Math.max(source.lastIndexOf("\n",eol - 1),source.lastIndexOf("\r",eol - 1));
    const atBoundary = at === 0 || !source.slice(previousLine + 1,eol).trim() ||
      previousEnd >= 0 && at - previousEnd <= 2;
    if (!match[1] || opaque || !atBoundary || line.startsWith(" ")) continue;
    previousEnd = end;
    const key = label(match[1]);
    if (!wanted.has(key)) continue;
    wanted.delete(key);
    if (at >= prefix.length && line.length + size + 2 <= 4096) {
      let definition = line;
      // Keep immediate indented continuations (e.g. footnote text or a title),
      // without growing the opening parse beyond one extra bounded buffer.
      const tail = /^(?:\r\n?|\n)(?:(?: {4}|\t)[^\r\n]*(?:\r\n?|\n|$))+/.exec(source.slice(end,end + 4096));
      if (tail) definition += "\n" + tail[0].replace(/^(?:\r\n?|\n)/,"");
      if ((size += definition.length + 2) > 4096) break;
      definitions.push(definition);
    }
    if (!wanted.size) break;
  }
  if (!definitions.length) return prefix;
  const opening = prefix + "\n\n" + definitions.join("\n\n");
  return tableRanges(opening.split(/\r\n?|\n/)).oversized.length ? prefix : opening;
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
  return { blocks:merged, offsets, remaining, lines:lines.length, hasTable, unsafeTable:oversized.length > 0 };
}

export function* stageMarkdownPreview(source: string, parse: Parse, options: MarkdownOptions = markdownOptions,
  outlineWanted = false, trackPosition = false): Generator<Stage | undefined, MarkdownPlan> {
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
      // Only a code-only file can skip parsing. Even one heading or paragraph
      // alongside the fence still belongs in the formatted document.
      if (!scan.unsafeTable && blocks.length === 1 && scan.remaining === 0) return { kind: "source" };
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
  const sections: Section[] = [], tables: TextViewTable[] = [];
  const locator = trackPosition ? markdownSourceLines(source) : undefined;
  const outline: OutlineEntry[] = [];
  const entries: Entry[] = [];
  let previous: Entry | undefined, total = 0, costInSection = 0;
  function seal(): Stage {
    const {sourceLine} = entries[0];
    const section = { document:sectionDocument(entries), inset:sectionInset(previous, entries[0]),
      ...("noteBody" in entries[0] ? {noteContinuation:true} : {}),
      ...(sourceLine === undefined ? {} : {sourceLine}) };
    previous = entries.at(-1);
    entries.length = costInSection = 0;
    sections.push(section);
    return { section, plainBlocks, tables };
  }
  function* add(entry: Entry, heading?: Omit<OutlineEntry, "section">) {
    if (entries.length && (heading || entry.continued || "noteBody" in entries[0] ||
        trackPosition && "block" in entries[0] || entries.length >= sectionSize || costInSection + entry.cost > sectionBudget))
      yield seal();
    if (heading) outline.push({ section:sections.length, ...heading });
    entries.push(entry);
    total += entry.cost;
    costInSection += entry.cost;
    yield undefined;
  }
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
      yield* add({ block:plainPlaceholder(id), cost:plainBlockCost, sourceLine });
      rich ||= scan.unsafeTable;
      continue;
    }
    if (block.type === "table") {
      const cost = renderCost(block);
      if (cost > blockBudget || needsTableViewport(block)) {
        rich = true;
        const data = tables.push(block) - 1;
        yield* add({ block:{ type:"custom", name:tableBlockName, data }, cost:cost > blockBudget ? sectionBudget : cost,
          sourceLine:locator && blockSourceLine(block,locator) });
        continue;
      }
    }
    if (block.type === "heading") {
      rich = true;
      const label = outlineWanted ? inlineLabel(block.content) : "";
      yield* add({ block, cost:renderCost(block), sourceLine:locator && blockSourceLine(block,locator) },
        label ? { label, level:block.level } : undefined);
      continue;
    }
    let continued = false;
    for (const fragment of blockFragments(block, plainBlocks)) {
      rich ||= fragment.rich;
      yield* add({ block:fragment.block, cost:fragment.rich ? fragment.cost : blockBudget, continued,
        sourceLine:locator && blockSourceLine(fragment.anchor,locator) });
      continued = true;
    }
  }
  for (const note of document.footnotes ?? []) {
    rich = true;
    const shell = renderCost({ ...note, children:[] });
    let continued = false;
    for (const batch of childBatches(note.children, plainBlocks, sectionBudget - shell, 0)) {
      if (continued) yield* add({ noteBody:batch.blocks, cost:batch.cost, continued });
      else yield* add({ note:{ ...note, children:batch.blocks }, cost:shell + batch.cost });
      continued = true;
    }
    if (!continued) yield* add({ note, cost:shell });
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
