import { signal, View } from "nsh";
import { DataTable } from "nsh/base";
import type { DataTableRange } from "nsh/base";
import type { Grid } from "../worksheet-preview";
import { palette, radius, type } from "./preview-theme";

const edge = { borderColor:palette.line, borderBottomWidth:1, borderRightWidth:1 };
const parts = {
  root:{ backgroundColor:palette.canvas, borderWidth:1, borderColor:palette.line, borderRadius:radius.control },
  header:{ backgroundColor:palette.codeBlock },
  headerCell:{ ...edge, color:palette.secondary }, cell:{ ...edge, color:palette.fg },
  rowHover:{ backgroundColor:palette.inlineCode }, cellSelected:{ backgroundColor:palette.hover },
  resizeHandle:{ backgroundColor:palette.line },
};
const rowHeight = 30;
const columnWidth = 136;

export function PreviewGrid(props: { grid: Grid; label: string; worksheet?: boolean; height?: number;
  openingWidth: number; openingHeight?: number; onActionFocus: (focused: boolean) => void }) {
  const grid = props.grid;
  const cache = new Map<number, string[]>();
  let window = {start:0,end:Math.min(grid.headers.length, Math.max(1, Math.ceil(props.openingWidth / columnWidth) + 1))};
  function slice(start: number, end: number) {
    const rows: string[][] = [];
    for (let i = start; i < end; i++) {
      let row = cache.get(i);
      if (!row) { row = grid.readRow(i, window); cache.set(i, row); }
      rows.push(row);
    }
    return { start, rows };
  }
  const firstRows = Math.max(1, Math.ceil((props.height ?? props.openingHeight ?? rowHeight) / rowHeight) - 1);
  const data = signal(slice(0, Math.min(grid.rowCount, firstRows)));
  const columns = grid.headers.map((title, index) => ({
    key:String(index), title, fixed:props.worksheet && index === 0,
    width:props.worksheet && index === 0 ? 52 : columnWidth,
    minWidth:48, maxWidth:960,
  }));
  function visibleRows({ range }: { range: DataTableRange }) {
    const current = data();
    if (range.start >= current.start && range.end <= current.start + current.rows.length) return;
    data.set(slice(Math.max(0, range.start - 4), Math.min(grid.rowCount, range.end + 4)));
  }
  function visibleColumns({ range }: { range: DataTableRange }) {
    if (range.start === range.end || range.start >= window.start && range.end <= window.end) return;
    window = {start:Math.max(0, range.start - 1),end:Math.min(grid.headers.length, range.end + 1)};
    cache.clear();
    const {start, rows} = data();
    data.set(slice(start, start + rows.length));
  }
  return <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
    style={props.height === undefined ? { flex:1,minHeight:0 } : { height:props.height }}>
    <DataTable style={{flex:1,minHeight:0}}
    accessibilityLabel={props.label} styles={parts} fontSize={type.chrome}
    columns={columns} data={data().rows} dataStart={data().start} rowCount={grid.rowCount} rowHeight={rowHeight}
    rowHeader={false} rowSelectable={false} columnSelectable={false} cellSelectable movableColumns={false}
    onVisibleRowsChange={visibleRows} onVisibleColumnsChange={visibleColumns}/>
  </View>;
}

export function embeddedGridHeight(rows: number) {
  return rowHeight * Math.min(rows + 1, 11) + 16;
}
