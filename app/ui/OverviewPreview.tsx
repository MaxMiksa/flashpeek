import { List, Text, View } from "nsh";
import type { Overview, OverviewRow } from "../preview-content";
import { Icon } from "./PreviewChrome";
import { chrome, palette, space, type } from "./preview-theme";

export function byteLabel(bytes: number) {
  const units = ["B", "KiB", "MiB", "GiB", "TiB", "PiB"];
  let i = 0;
  while (bytes >= 1024 && i < units.length - 1) { bytes /= 1024; i++; }
  return `${i === 0 ? bytes : bytes.toFixed(1)} ${units[i]}`;
}

function modified(ms: number) {
  const d = new Date(ms), n = (v: number) => v.toString().padStart(2, "0");
  return `${d.getFullYear()}-${n(d.getMonth() + 1)}-${n(d.getDate())} ${n(d.getHours())}:${n(d.getMinutes())}`;
}

const rowStyle = { minHeight:32, paddingHorizontal:space.lg, flexDirection:"row", alignItems:"center", gap:space.sm,
  borderBottomWidth:1, borderColor:palette.line } as const;
const nameStyle = {flex:1,minWidth:0,fontSize:type.chrome,color:palette.fg,numberOfLines:1,textOverflow:"ellipsis-middle"} as const;
const sizeStyle = {width:68,textAlign:"right",fontSize:type.chrome,color:palette.secondary,numberOfLines:1,
  fontVariant:["tabular-nums"] as ["tabular-nums"]} as const;
const rightStyle = (zip: boolean) => ({...sizeStyle,width:zip ? 76 : 117});

function Entry(props: {row: () => OverviewRow; kind: Overview["kind"]; zh: boolean}) {
  const folder = props.kind === "folder";
  return <View style={rowStyle} role="row" accessibilityLabel={props.row().encrypted
    ? (props.zh ? "已加密：" : "Encrypted: ") + props.row().name : undefined}>
    <Icon name={props.row().directory ? "folder" : "file"}/>
    <Text style={nameStyle}>{props.row().name}</Text>
    {props.row().encrypted ? <Icon name="lock" size={14}/> : null}
    <Text style={sizeStyle}>{props.row().directory ? "—" : byteLabel(props.row().size)}</Text>
    {props.kind === "7z" ? null : <Text style={rightStyle(!folder)}>{folder ? modified(props.row().modified) :
      props.row().directory ? "—" : byteLabel(props.row().packed)}</Text>}
  </View>;
}

export function OverviewPreview(props: {overview: Overview; zh: boolean}) {
  const data = props.overview, zh = props.zh, folder = data.kind === "folder";
  const packed = data.kind === "zip" || data.kind === "rar";
  const stats = !folder
    ? (zh ? `${data.total} 个条目 · ${data.folders} 个文件夹` : `${data.total} entries · ${data.folders} folders`)
    : (zh ? `${data.files} 个文件 · ${data.folders} 个子文件夹` : `${data.files} files · ${data.folders} folders`);
  const sizes = packed ? `${byteLabel(data.bytes)} → ${byteLabel(data.packedBytes)}` : byteLabel(data.bytes);
  const rate = data.compression === null ? "" : (zh ? "压缩率 " : "Savings ") + `${(100 * data.compression).toFixed(1)}%`;
  const footnote = [data.timedOut ? (zh ? "扫描超时，仅显示已扫描项目" : "Scan timed out; totals are partial") :
    data.truncated ? (zh ? "达到扫描上限，统计不完整" : "Scan limit reached; totals are partial") : "",
    data.listLimited ? (zh ? "仅列出前 500 项" : "First 500 entries listed") : "",
    data.skipped ? (zh ? `跳过 ${data.skipped} 项` : `${data.skipped} items skipped`) : ""].filter(Boolean).join(" · ");
  return <View style={{flex:1,minHeight:0,paddingTop:chrome.height}}>
    <View style={{minHeight:64,justifyContent:"center",gap:space.xs,paddingHorizontal:space.lg,paddingVertical:space.sm}}>
      <Text style={{color:palette.fg,fontSize:type.body,fontWeight:"600"}}>{stats}</Text>
      <Text style={{color:palette.fg,fontSize:type.chrome}}>{rate ? `${sizes}  ·  ${rate}` : sizes}</Text>
    </View>
    <View style={{...rowStyle,backgroundColor:palette.notice,borderTopWidth:1}}>
      <Text style={nameStyle}>{folder ? (zh ? "顶层名称" : "Top-level name") : (zh ? "路径" : "Path")}</Text>
      <Text style={sizeStyle}>{folder ? (zh ? "大小" : "Size") : (zh ? "原始大小" : "Original")}</Text>
      {data.kind === "7z" ? null : <Text style={rightStyle(!folder)}>{folder ? (zh ? "修改时间" : "Modified") :
        (zh ? "压缩后" : "Packed")}</Text>}
    </View>
    <List each={data.entries} role="table" accessibilityLabel={zh ? "条目" : "Entries"} focusable smoothWheel
      style={{flex:1,minHeight:0}}
      empty={() => <Text style={{padding:space.lg,fontSize:type.body,color:palette.fg}}>
        {zh ? "没有可显示的条目" : "No entries to show"}
      </Text>}>
      {row => <Entry row={row} kind={data.kind} zh={zh}/>}
    </List>
    {footnote ? <Text style={{paddingHorizontal:space.lg,paddingVertical:space.sm,borderTopWidth:1,borderColor:palette.line,
      fontSize:type.chrome,color:palette.fg}}>{footnote}</Text> : null}
  </View>;
}
