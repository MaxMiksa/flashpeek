import { computed, Scroll, signal, Text, View } from "nsh";
import { DataTable } from "nsh/base";
import type { DataTableRange } from "nsh/base";
import type { ScrollEvent, ScrollRef } from "nsh/types";
import { gridRowHeight as rowHeight } from "../preview-layout";
import { worksheetViewport, type Grid } from "../worksheet-preview";
import type { OfficeCell, OfficeSheet } from "../preview-content";
import { palette, radius, type } from "./preview-theme";

const edge = { borderColor:palette.line, borderBottomWidth:1, borderRightWidth:1 };
const parts = {
  root:{ backgroundColor:palette.canvas, borderWidth:1, borderColor:palette.line, borderRadius:radius.control },
  header:{ backgroundColor:palette.codeBlock },
  headerCell:{ ...edge, color:palette.fg, fontWeight:"600" as const }, cell:{ ...edge, color:palette.fg },
  rowHover:{ backgroundColor:palette.inlineCode }, cellSelected:{ backgroundColor:palette.hover },
  resizeHandle:{ backgroundColor:palette.line },
};
const columnWidth = 136;

type GridProps = { grid: Grid; label: string; worksheet?: boolean; height?: number; scale?:number; sheet?:OfficeSheet;
  openingWidth: number; openingHeight?: number; onActionFocus: (focused: boolean) => void };

function cellKey(row:number,column:number) { return row * 128 + column; }
function columnWidthAt(index:number, widths:Map<number,number>, worksheet?:boolean) {
  return worksheet && index === 0 ? 52 : widths.has(index) ? Math.min(960, Math.max(64, 24 + 8 * widths.get(index)!)) : columnWidth;
}

function WorksheetValue(props:{column:number; text:string; hint?:OfficeCell; scale:number; columnHeader?:boolean}) {
  const header = () => props.columnHeader || props.column === 0 || props.hint?.header;
  return <View style={{flex:1,width:"100%",height:"100%",justifyContent:"center",paddingHorizontal:8 * props.scale,
    backgroundColor:header() ? palette.codeBlock : palette.transparent}}>
    <Text style={{fontSize:type.chrome * props.scale,fontWeight:header() || props.hint?.bold ? "600" : "400",
      textAlign:props.column === 0 ? "right" : props.hint?.align ?? "left",
      fontVariant:props.hint?.type === "number" || props.column === 0 ? ["tabular-nums"] : undefined,
      color:props.hint?.type === "error" ? palette.warning : palette.fg,numberOfLines:1}}>{props.text}</Text>
  </View>;
}

// DataTable has no body spans. Use the same worksheet tokens with a small
// two-axis viewport for sheets that need rectangular cells.
function MergedWorksheet(props:GridProps) {
  const {grid, sheet} = props;
  const scale = () => props.scale ?? 1;
  const h = () => rowHeight * scale();
  const widths = new Map(sheet!.columns.map(col => [col.index,col.widthChars]));
  const hints = new Map(sheet!.cells.map(cell => [cellKey(cell.row,cell.column),cell]));
  const offsets = [0];
  for (let i = 0; i < grid.headers.length; i++) offsets.push(offsets[i] + columnWidthAt(i,widths,true));
  const width = () => offsets.at(-1)! * scale();
  const rowNumber = () => offsets[1] * scale();
  const x = signal(0);
  let y = 0, page = props.openingHeight ?? rowHeight;
  let horizontal: ScrollRef | undefined, vertical: ScrollRef | undefined;
  function columnsAt(offset:number, extent:number) {
    const factor = scale(), right = (offset + extent) / factor;
    let start = 1, end = 1;
    while (start < grid.headers.length && offsets[start + 1] * factor <= offset + rowNumber()) start++;
    for (end = start; end < grid.headers.length && offsets[end] <= right; end++) {}
    return {start:Math.max(1,start - 1),end:Math.min(grid.headers.length,end + 1)};
  }
  const columns = signal(columnsAt(0,props.openingWidth));
  const rows = signal({start:0,end:Math.min(grid.rowCount,Math.ceil(page / h()))});
  function range(target:typeof rows, start:number, end:number) {
    const old = target();
    if (old.start !== start || old.end !== end) target.set({start,end});
  }
  function scrollX({offset,size}:ScrollEvent) {
    x.set(offset.x);
    const next = columnsAt(offset.x,size.width);
    range(columns,next.start,next.end);
  }
  function scrollY({offset,size}:ScrollEvent) {
    y = offset.y;
    page = size.height;
    range(rows,Math.max(0,Math.floor(y / h()) - 1),Math.min(grid.rowCount,Math.ceil((y + page) / h()) + 1));
  }
  const visible = computed(() => worksheetViewport(grid,sheet!.merges!,rows(),columns()));
  const indices = ({start,end}:DataTableRange) => Array.from({length:Math.max(0,end - start)},(_,i) => start + i);
  const keys = ["ArrowLeft","ArrowRight","ArrowUp","ArrowDown","PageUp","PageDown","Home","End"];
  return <Scroll horizontal ref={ref => { horizontal = ref; }} onScroll={scrollX} role="table"
    accessibilityLabel={props.label} focusable captureKeys={keys}
    onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
    onKeyDown={({key,defaultPrevented}) => {
      if (!defaultPrevented) return;
      const columnStep = columnWidth * scale();
      if (key === "ArrowLeft" || key === "ArrowRight")
        horizontal?.scrollTo({x:Math.max(0,x() + (key === "ArrowLeft" ? -columnStep : columnStep))});
      else {
        const end = grid.rowCount * h();
        const next = key === "Home" ? 0 : key === "End" ? end : y + (key === "ArrowUp" ? -h() :
          key === "ArrowDown" ? h() : key === "PageUp" ? -page : key === "PageDown" ? page : 0);
        vertical?.scrollTo({y:Math.max(0,Math.min(end,next))});
      }
    }}
    style={{...parts.root,flex:1,minHeight:0,overflow:"hidden"}} focusVisibleStyle={{borderColor:palette.link}}
    contentStyle={{height:"100%"}}>
    <View style={{flexDirection:"column",width:width(),height:"100%",flexShrink:0}}>
      <View role="row" style={{width:"100%",height:h(),flexShrink:0,backgroundColor:palette.codeBlock}}>
        <Each of={indices(columns())} key={i => i}>{i => <View role="columnheader" style={{...edge,position:"absolute",
          left:offsets[i()] * scale(),width:(offsets[i() + 1] - offsets[i()]) * scale(),height:h()}}>
          <WorksheetValue columnHeader column={i()} text={grid.headers[i()]} scale={scale()}/>
        </View>}</Each>
        <View role="columnheader" style={{...edge,position:"absolute",left:x(),width:rowNumber(),height:h(),zIndex:1}}>
          <WorksheetValue columnHeader column={0} text={grid.headers[0]} scale={scale()}/>
        </View>
      </View>
      <Scroll ref={ref => { vertical = ref; }} style={{flex:1,width:"100%",minHeight:0}} onScroll={scrollY}>
        <View style={{width:width(),height:grid.rowCount * h()}}>
          <Each of={visible()} key={cell => cellKey(cell.row,cell.column)}>{cell =>
            <View role="cell" style={{...edge,position:"absolute",top:cell().row * h(),
              left:offsets[cell().column] * scale(),width:(offsets[cell().endColumn + 1] - offsets[cell().column]) * scale(),
              height:(cell().endRow - cell().row + 1) * h(),overflow:"hidden"}}>
              <WorksheetValue column={cell().column} text={cell().text}
                hint={hints.get(cellKey(cell().row + 1,cell().column))} scale={scale()}/>
            </View>}</Each>
          <Each of={indices(rows())} key={i => i}>{i => <View role="header" style={{...edge,position:"absolute",
            left:x(),top:i() * h(),width:rowNumber(),height:h(),zIndex:1}}>
            <WorksheetValue column={0} text={String(i() + 1)} scale={scale()}/>
          </View>}</Each>
        </View>
      </Scroll>
    </View>
  </Scroll>;
}

export function PreviewGrid(props: GridProps) {
  if (props.worksheet && props.sheet?.merges?.length) return <MergedWorksheet {...props}/>;
  const grid = props.grid;
  const n = (size:number) => size * (props.scale ?? 1);
  const hints = new Map(props.sheet?.cells.map(cell => [cell.row * 128 + cell.column,cell]));
  const widths = new Map(props.sheet?.columns.map(col => [col.index,col.widthChars]));
  let window = {start:0,end:Math.min(grid.headers.length, Math.max(1, Math.ceil(props.openingWidth / columnWidth) + 1))};
  function slice(start: number, end: number, previous?: {start:number; rows:string[][]}) {
    const rows: string[][] = [];
    for (let i = start; i < end; i++) {
      rows.push(previous?.rows[i - previous.start] ?? grid.readRow(i, window));
    }
    return { start, rows };
  }
  const firstRows = Math.max(1, Math.ceil((props.height ?? props.openingHeight ?? rowHeight) / rowHeight) - 1);
  const data = signal(slice(0, Math.min(grid.rowCount, firstRows)));
  const columns = () => grid.headers.map((title, index) => ({
    key:String(index), title, fixed:props.worksheet && index === 0,
    width:n(columnWidthAt(index,widths,props.worksheet)),
    minWidth:n(48), maxWidth:n(960),
  }));
  function formatCell(row:number,column:number,text:string) {
    const hint:OfficeCell | undefined = hints.get((row + 1) * 128 + column);
    return <WorksheetValue column={column} text={text} hint={hint} scale={props.scale ?? 1}/>;
  }
  function visibleRows({ range }: { range: DataTableRange }) {
    const current = data();
    if (range.start >= current.start && range.end <= current.start + current.rows.length) return;
    data.set(slice(Math.max(0, range.start - 4), Math.min(grid.rowCount, range.end + 4), current));
  }
  function visibleColumns({ range }: { range: DataTableRange }) {
    if (range.start === range.end || range.start >= window.start && range.end <= window.end) return;
    window = {start:Math.max(0, range.start - 1),end:Math.min(grid.headers.length, range.end + 1)};
    const {start, rows} = data();
    data.set(slice(start, start + rows.length));
  }
  return <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
    style={{width:"100%",flexDirection:"column",...(props.height === undefined ? {flex:1,minHeight:0} : {height:n(props.height)})}}>
    <DataTable style={{flex:1,minHeight:0}}
    accessibilityLabel={props.label} styles={parts} fontSize={n(type.chrome)}
    columns={columns()} data={data().rows} dataStart={data().start} rowCount={grid.rowCount} rowHeight={n(rowHeight)}
    renderCell={props.worksheet ? cell => formatCell(cell.row,cell.column,cell.text) : undefined}
    rowHeader={false} rowSelectable={false} columnSelectable={false} cellSelectable movableColumns={false}
    onVisibleRowsChange={visibleRows} onVisibleColumnsChange={visibleColumns}/>
  </View>;
}
