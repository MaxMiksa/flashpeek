import { isOverview, whole, type Overview, type FolderPages, type OverviewRow } from "./preview-content.ts";

// A final page count may legitimately be zero. Neither a provisional first
// screen nor a v1 folderPages descriptor is ever used as a sorted page.
export function sessionFolderRows(first:Overview, paging:FolderPages, page:number, value:unknown):OverviewRow[] {
  if (!whole(page,1,Math.max(1,paging.count)) || !Array.isArray(value) ||
      value.length !== Math.min(500, paging.total - (page - 1) * 500) ||
      !isOverview({...first,entries:value})) throw Error("Invalid sorted folder page");
  return value;
}

export function sessionFolderIndex(first:Overview, value:unknown) {
  const v = value as {total?:unknown;count?:unknown;entries?:unknown} | null;
  if (!v || !whole(v.total,0,0x7fffffff) || !whole(v.count) || v.count !== Math.ceil(v.total / 500))
    throw Error("Invalid folder index");
  const paging = {total:v.total,count:v.count};
  return {paging,entries:sessionFolderRows(first,paging,1,v.entries)};
}

export function sessionFolderStats(value:unknown):Overview {
  if (!isOverview(value) || value.kind !== "folder" || value.entries.length) throw Error("Invalid folder totals");
  return value;
}
