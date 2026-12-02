import { PreviewNotice } from "./PreviewChrome";

export function SourceChangeNotice(props: {
  zh:boolean; draft:boolean; kept?:boolean; unavailable?:boolean; failed?:boolean; loading?:boolean;
  onReload:() => void; onKeep:() => void; onCopy:() => void; onActionFocus:(focused:boolean) => void;
}) {
  const zh = props.zh;
  const label = () => props.loading ? (zh ? "正在从磁盘重新加载…" : "Reloading from disk…") : props.draft
    ? props.unavailable ? (zh ? "原文件已删除或无法读取，草稿未丢失" : "File removed or unreadable. Draft kept.")
    : props.failed ? (zh ? "无法重新加载，草稿已保留" : "Couldn’t reload. Draft kept.")
    : props.kept ? (zh ? "草稿已保留，保存已暂停" : "Draft kept. Saving is paused.")
    : (zh ? "原文件已变更，保存已暂停" : "File changed on disk. Saving is paused.")
    : props.unavailable ? (zh ? "原文件已删除或无法读取，正在显示上次内容" : "File removed or unreadable. Showing the last preview.")
    : props.failed ? (zh ? "无法重新加载，正在显示上次内容" : "Couldn’t reload. Showing the last preview.")
    : (zh ? "原文件已变更" : "File changed on disk.");
  return <PreviewNotice warning={!props.loading} docked label={label()} onActionFocus={props.onActionFocus}
    actions={props.loading ? undefined : props.draft ? [
      {label:zh ? "重新加载（放弃草稿）" : "Reload (discard draft)", onPress:props.onReload},
      ...(!props.kept ? [{label:zh ? "保留当前草稿" : "Keep current draft", onPress:props.onKeep}] : []),
      {label:zh ? "复制草稿" : "Copy draft", onPress:props.onCopy},
    ] : [{label:zh ? "重试加载" : "Retry reload", onPress:props.onReload}]}/>;
}
