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

export function continuingGuideDepths(row: OutlineRow): number[] {
  const depths: number[] = [];
  for (let ancestor = row.parent; ancestor?.parent; ancestor = ancestor.parent)
    if (!ancestor.lastSibling) depths.push(ancestor.parent.depth);
  return depths;
}
