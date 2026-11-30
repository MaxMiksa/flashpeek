import type { OutlineEntry } from "./markdown-preview-plan";

export type OutlineRow = OutlineEntry & {
  parent?: OutlineRow;
  depth: number;
  lastSibling: boolean;
  // Exclusive end of the branch, including descendants of all depths.
  end: number;
  hasChildren: boolean;
};

export function buildMarkdownOutline(entries: readonly OutlineEntry[]): OutlineRow[] {
  const rows: OutlineRow[] = [];
  const path: { row: OutlineRow; lastChild?: OutlineRow }[] = [];
  for (const entry of entries) {
    while (path.length && path.at(-1)!.row.level >= entry.level) path.pop()!.row.end = rows.length;
    const branch = path.at(-1);
    const row: OutlineRow = { ...entry, parent:branch?.row, depth:path.length,
      lastSibling:true, end:entries.length, hasChildren:false };
    if (branch) {
      branch.row.hasChildren = true;
      if (branch.lastChild) branch.lastChild.lastSibling = false;
      branch.lastChild = row;
    }
    rows.push(row);
    path.push({row});
  }
  return rows;
}

export function visibleOutlineRows(rows: readonly OutlineRow[], collapsed: ReadonlySet<number>): readonly OutlineRow[] {
  if (!collapsed.size) return rows;
  const visible: OutlineRow[] = [];
  for (let i = 0; i < rows.length;) {
    const row = rows[i];
    visible.push(row);
    i = row.hasChildren && collapsed.has(row.section) ? row.end : i + 1;
  }
  return visible;
}

export function outlineIndexAt(rows: readonly OutlineEntry[], section: number) {
  let lo = 0, hi = rows.length;
  while (lo < hi) {
    const mid = (lo + hi) >>> 1;
    if (rows[mid].section <= section) lo = mid + 1;
    else hi = mid;
  }
  // For a hidden heading, the preceding visible row is its closest visible ancestor.
  return lo - 1;
}

type ListPosition = { index:number; offset:number };

// A heading takes over when it reaches the upper quarter of the unobscured
// reading area, rather than waiting until its predecessor has left the view.
export function markdownReadingEdge(headerInset:number, viewportHeight:number) {
  const top = Math.max(0,headerInset);
  return viewportHeight > top ? top + (viewportHeight - top) * 0.25 : top;
}

// Require movement away from the initial position and compare the real,
// measured end to the viewport edge, not a virtual list's estimated extent.
export function markdownAtMeasuredEnd(position:ListPosition, paddingTop:number, end:number, viewportHeight:number) {
  return !(position.index === 0 && position.offset + paddingTop <= 1) &&
    viewportHeight > 0 && Math.abs(end - viewportHeight) <= 1;
}

export function activeMarkdownSection(outline: readonly OutlineEntry[], position: ListPosition,
    readingEdge:number, rowCount:number, heightAt:(index:number) => number, insetAt:(index:number) => number) {
  let {index,offset} = position;
  offset += readingEdge;
  while (index + 1 < rowCount) {
    const height = heightAt(index);
    if (height <= 0 || offset < height) break;
    offset -= height;
    index++;
  }
  // The list's top padding is inside the viewport; a heading opening the document is already being read.
  if (index === 0 && position.offset < 0 && outline[0]?.section === 0) return 0;
  const section = offset < insetAt(index) ? index - 1 : index;
  return outline[outlineIndexAt(outline,section)]?.section;
}

export function outlineFollowPosition(index:number, position:ListPosition, viewportHeight:number, rowHeight:number) {
  const top = (index - position.index) * rowHeight - position.offset;
  if (top < -0.5) return 0;
  if (top + rowHeight > viewportHeight + 0.5) return 1;
  return undefined;
}

export function continuingGuideDepths(row: OutlineRow): number[] {
  const depths: number[] = [];
  for (let ancestor = row.parent; ancestor?.parent; ancestor = ancestor.parent)
    if (!ancestor.lastSibling) depths.push(ancestor.parent.depth);
  return depths;
}
