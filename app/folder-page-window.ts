import type { OverviewRow } from "./preview-content";

export const folderPageRows = 500;
export const wholeFolderRows = 5000;
type Page = {number:number; items:OverviewRow[]};

// Ordinary folders keep whole-list sort/search. Oversized folders retain at
// most two adjacent pages; evicted pages stay authoritative on disk.
export function slideFolderWindow(pages:Page[], next:Page, total:number, retainWhole = true):Page[] {
  const capacity = retainWhole && total <= wholeFolderRows ? Math.ceil(total / folderPageRows) : 2;
  if (next.number === pages[0].number - 1)
    return [next, ...pages.slice(0, capacity - 1)];
  if (next.number === pages[pages.length - 1].number + 1)
    return [...pages.slice(Math.max(0, pages.length - capacity + 1)), next];
  throw Error("Non-adjacent folder page");
}

export function folderWindowRows(pages:Page[], pageRows = folderPageRows) {
  return pages.flatMap(page => page.items.map((row, slot) => {
    const index = (page.number - 1) * pageRows + slot;
    return {row,index,key:String(index)};
  }));
}
