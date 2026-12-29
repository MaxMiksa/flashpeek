import { cleanup, List, signal, Text, View } from "nsh";
import { Button } from "nsh/base";
import type { KeyEvent, ListRef } from "nsh/types";
import { cancelSessionPart, requestSessionPart } from "../session-parts";
import { isSqliteTable, sqliteCellLabel, sqliteLabel, type SqlitePreview as Content, type SqliteTable } from "../sqlite-preview";
import { ChromeTextButton } from "./PreviewChrome";
import { PreviewGrid } from "./PreviewGrid";
import { palette } from "./preview-colors";
import { chrome, radius, space, type } from "./preview-theme";

type Selection = {index:number; table?:SqliteTable; failed?:true};
type Props = {
  content:Content; request:string; zh:boolean; scale:number; headerInset:number;
  openingSize:{width:number;height:number}; onActionFocus:(focused:boolean) => void;
  loadTable?:(index:number) => Promise<unknown>;
};

export function SqlitePreview(props: Props) {
  // App mounts a new preview for every request. Each response also belongs to
  // a local selection so returning to the cached first table can overtake it.
  const {content, request, zh} = props;
  const selection = signal<Selection>({index:0, table:content.first ?? undefined});
  let rail:ListRef | undefined;
  let revision = 0;
  const cancel = () => { ++revision; cancelSessionPart(request,"sqlite-table"); };
  cleanup(cancel);
  const n = (size:number) => size * props.scale;
  const name = (index:number) => sqliteLabel(content.tables[index] ?? "") || (zh ? "未命名" : "Unnamed");
  async function select(index:number) {
    const last = selection();
    if (index === last.index && !last.failed) return;
    if (index === 0) {
      cancel();
      selection.set({index, table:content.first ?? undefined});
      return;
    }
    const ticket = ++revision;
    selection.set({index});
    try {
      const table = await (props.loadTable?.(index) ?? requestSessionPart(request,"sqlite-table",index));
      if (!isSqliteTable(table)) throw Error("Invalid SQLite table");
      if (ticket === revision) selection.set({index,table});
    } catch {
      if (ticket === revision) selection.set({index,failed:true});
    }
  }
  function moveTable(key:KeyEvent) {
    if (key.modifiers.alt || key.modifiers.control || key.modifiers.platform || key.modifiers.shift) return;
    const index = selection().index, last = content.tables.length - 1;
    const next = key.key === "ArrowUp" ? Math.max(0,index - 1) : key.key === "ArrowDown" ? Math.min(last,index + 1) :
      key.key === "Home" ? 0 : key.key === "End" ? last : index;
    if (next !== index) {
      rail?.scrollToIndex({index:next,viewPosition:0.5,animated:false});
      void select(next);
    }
  }
  const flag = (focused:boolean) => props.onActionFocus(focused);
  const readOnly = zh ? "SQLite · 只读" : "SQLite · Read-only";
  const status = () => {
    const {table} = selection();
    const labels = [readOnly];
    if (table) {
      const rows = table.rows.length, columns = table.columns.length;
      labels.push(zh ? `${table.rowsLimited ? "仅显示前 " : ""}${rows} 行` :
        `${table.rowsLimited ? "First " : ""}${rows} ${rows === 1 ? "row" : "rows"}`);
      if (table.columnsLimited) labels.push(zh ? `仅显示 ${columns} 列` : `Only ${columns} ${columns === 1 ? "column" : "columns"}`);
    }
    if (content.tablesLimited) labels.push(zh ? "部分表未列出" : "Some tables not listed");
    return labels.join(" · ");
  };
  const gridPane = () => {
    const {index,table,failed} = selection();
    if (!table) return <View style={{flex:1,alignItems:"center",justifyContent:"center",gap:space.sm,padding:space.sm}}
        onFocusIn={() => flag(true)} onFocusOut={() => flag(false)}>
      <Text accessibilityLiveRegion="polite" style={{color:palette.fg,fontSize:n(type.body)}}>
        {!content.tables.length ? (zh ? "没有可预览的数据表。" : "No tables to preview.") :
          failed ? (zh ? "无法读取此表。" : "Couldn’t read this table.") : (zh ? "正在读取此表…" : "Reading table…")}
      </Text>
      {failed ? <ChromeTextButton label={zh ? "重试" : "Retry"} onPress={() => void select(index)} scale={props.scale}/> : null}
    </View>;
    const headers = table.columns.map(col => {
      const label = sqliteLabel(col.name) || (zh ? "未命名列" : "Unnamed column");
      return col.type ? label + " · " + sqliteLabel(col.type) : label;
    });
    return <PreviewGrid grid={{headers,rowCount:table.rows.length,
      readRow:i => table.rows[i].map(cell => sqliteCellLabel(cell,zh))}}
      label={name(index)} openingWidth={props.openingSize.width} openingHeight={props.openingSize.height}
      scale={props.scale} onActionFocus={props.onActionFocus}/>;
  };

  return <View style={{flex:1,minHeight:0,width:"100%",paddingTop:props.headerInset,flexDirection:"column"}}>
    <Text accessibilityLiveRegion="polite" style={{color:palette.fg,fontSize:n(type.chrome),
      paddingHorizontal:space.md,paddingVertical:space.sm,borderBottomWidth:1,borderColor:palette.line}}>{status()}</Text>
    <View style={{flex:1,minHeight:0,flexDirection:"row"}}>
      {content.tables.length > 1 ? <List each={content.tables} keyExtractor={(_,i) => String(i)} ref={ref => { rail = ref; }}
        accessibilityLabel={zh ? "数据表" : "Database tables"} estimatedItemSize={n(chrome.control + space.xs)}
        focusable focusVisibleStyle={{outlineWidth:2,outlineStyle:"solid",outlineColor:palette.focus,outlineOffset:-2}}
        captureKeys={["up","down","home","end"]} onKeyDown={moveTable}
        style={{width:n(152),maxWidth:"40%"}}
        onFocusIn={() => flag(true)} onFocusOut={() => flag(false)}>
        {(_,i) => <Button accessibilityLabel={name(i())} selected={selection().index === i()}
          style={{minHeight:n(chrome.control + space.xs),padding:space.sm,justifyContent:"center",borderRadius:radius.control,
            backgroundColor:selection().index === i() ? palette.selected : palette.canvas}}
          hoverStyle={{backgroundColor:selection().index === i() ? palette.selected : palette.hover}}
          activeStyle={{backgroundColor:palette.pressed}}
          focusVisibleStyle={{outlineWidth:2,outlineStyle:"solid",outlineColor:palette.focus,outlineOffset:-2}}
          onPress={() => void select(i())}>
          <Text style={{color:palette.fg,fontSize:n(type.chrome),numberOfLines:1}}>{name(i())}</Text>
        </Button>}
      </List> : null}
      <View style={{flex:1,minWidth:0,minHeight:0,flexDirection:"column"}}>{gridPane}</View>
    </View>
  </View>;
}
