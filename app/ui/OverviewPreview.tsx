import { workbookIndex } from "../worksheet-preview";
import { List, Text, View, batch, cleanup, computed, untracked, effect, signal } from "nsh";
import type { Bounds, ListRef } from "nsh/types";
import { Button, Editor, TextView } from "nsh/base";
import type { EditorRef } from "nsh/base";
import { lstat, readFile } from "fs/promises";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { archivePageRows, archiveScrollNearEnd, byteLabel, isOfficeMarkdown, parseArchivePage, parseArchiveReply,
  parseFolderPage, type FolderPages, type Overview, type OverviewRow } from "../preview-content";
import { folderPageRows, folderWindowRows, slideFolderWindow, wholeFolderRows } from "../folder-page-window";
import { hasSessionParts, requestSessionPart, cancelSessionPart } from "../session-parts";
import { sessionFolderIndex, sessionFolderRows, sessionFolderStats } from "../folder-session-parts";
import { catalogMatches, cycleMatch } from "../preview-interaction";
import { boundedJson, publishReady, requestCancelled, requestOperation } from "../request-files";
import type { Item } from "../preview-payload";
import type { OverviewSort } from "../preview-preferences";
import { ChromeTextButton, Icon, OverviewSortControl, PreviewNotice, PreviewStatus } from "./PreviewChrome";
import { ImagePreview, MediaPreview, PdfPreview, MarkdownPreview, prepareImage, prepareVisuals } from "../preview-features";
import { canParseMarkdownForSearch, markdownOptions } from "../markdown-preview-plan";
import { noticeReason } from "../preview-notice";
import type { VisualZoom } from "../preview-zoom";
import type { SearchNavigation } from "./SearchBar";
import { chrome, space, type } from "./preview-theme";
import { markdownStyles, palette } from "./preview-colors";


function modified(ms: number) {
  const d = new Date(ms), n = (v: number) => v.toString().padStart(2, "0");
  return `${d.getFullYear()}-${n(d.getMonth() + 1)}-${n(d.getDate())} ${n(d.getHours())}:${n(d.getMinutes())}`;
}

const column = {flexDirection:"column",width:"100%"} as const;
const stack = {...column,flex:1,minHeight:0} as const;
const rowStyle = () => ({ width:"100%", minHeight:32, paddingHorizontal:space.lg, flexDirection:"row", alignItems:"center", gap:space.sm,
  borderBottomWidth:1, borderColor:palette.line } as const);
const nameStyle = {flex:1,minWidth:0,fontSize:type.chrome,numberOfLines:1,textOverflow:"ellipsis-middle"} as const;
const sizeStyle = () => ({flexShrink:0,textAlign:"right",fontSize:type.chrome,color:palette.secondary,numberOfLines:1,
  fontVariant:["tabular-nums"] as ["tabular-nums"]} as const);
const columns = {size:76,packed:76,modified:132};
const meta = (key:keyof typeof columns, scale:number) => ({...sizeStyle(),width:columns[key] * scale,fontSize:type.chrome * scale});

function Entry(props: {row: () => OverviewRow; kind: Overview["kind"]; zh: boolean;
  active:boolean; scale:number; metaScale:number; packed:boolean; wide:boolean; onOpen?:() => void; busy:boolean}) {
  const folder = props.kind === "folder";
  const rowMetrics = () => ({...rowStyle(),minHeight:32 * props.scale,paddingHorizontal:space.lg * props.scale,gap:space.sm * props.scale});
  const labels = () => [
    props.row().cloud ? (props.zh ? "云端" : "Cloud") : "",
    props.row().link ? (props.zh ? "链接" : "Link") : "",
    props.row().partial ? (props.zh ? "部分" : "Partial") : "",
  ].filter(Boolean).join(" · ");
  const cells = () => <>
    <View style={{flex:1,minWidth:0,flexDirection:"row",alignItems:"center",gap:space.sm * props.metaScale}}>
      <Icon name={props.row().directory ? "folder" : "file"} size={16 * props.metaScale}/>
      <Text style={{...nameStyle,color:palette.fg,fontSize:type.chrome * props.scale,fontWeight:props.active ? "600" : "400"}}>{props.row().name}</Text>
      {props.wide && labels() ? <Text style={{fontSize:type.small * props.metaScale,color:palette.secondary,numberOfLines:1}}>{labels()}</Text> : null}
      {props.wide && props.row().encrypted ? <Icon name="lock" size={14 * props.metaScale}/> : null}
    </View>
    <Text style={meta("size",props.metaScale)}>{!folder && props.row().directory || props.row().sizeKnown === false ? "—" :
      byteLabel(props.row().size)}</Text>
    {props.packed ? <Text style={meta("packed",props.metaScale)}>{props.row().directory ? "—" : byteLabel(props.row().packed)}</Text> : null}
    <Text style={meta("modified",props.metaScale)}>{props.row().modified ? modified(props.row().modified) : "—"}</Text>
  </>;
  const render = () => props.onOpen ?
    <Button accessibilityLabel={(props.zh ? "预览 " : "Preview ") + props.row().name} onPress={props.onOpen}
      disabled={props.busy} selected={props.active}
      style={{...rowMetrics(),backgroundColor:props.active ? palette.selected : palette.transparent}}
      hoverStyle={{backgroundColor:props.active ? palette.selected : palette.hover}} activeStyle={{backgroundColor:palette.pressed}}
      focusVisibleStyle={{outlineWidth:2,outlineStyle:"solid",outlineColor:palette.focus,outlineOffset:-2}}>{cells()}</Button> :
    <View style={{...rowMetrics(),backgroundColor:props.active ? palette.selected : palette.transparent}} role="row"
      accessibilityHint={[labels(),props.row().encrypted ? (props.zh ? "已加密" : "Encrypted") : ""].filter(Boolean).join(" · ") || undefined}>
      {cells()}
    </View>;
  // A folder's unsorted prefix and final index reuse the same row keys.
  return folder ? <>{render}</> : render();
}

type EntryView = {name:string; size:number; ext:string; nested?:Item; body?:string; truncated?:boolean; missingPrefix?:boolean; image?:{src:string;width:number;height:number}};

export function OverviewPreview(props: {headerInset:number; railWidth:number; onSidebar:(width:number) => void; onEntry:(entry?:EntryView) => Bounds["size"] | undefined; overview: Overview; zh: boolean; request:string; folderPages?:FolderPages;
  onFolderEntry?:(index:number, name:string) => void;
  archiveEntry?:true; archiveFormat?:string; archivePages?:boolean; search:SearchNavigation; searchOpen:boolean;
  sort:OverviewSort | null; onSort:(sort:OverviewSort) => void;
  scale:number; visualZoom:VisualZoom; openingSize:Bounds["size"]; onSpace:(toggle:(() => void) | undefined) => void;
  onActionFocus:(focus:boolean) => void; onFeedback:(label:string) => void; onZoomChange:(zoomed:boolean) => void}) {
  const data = props.overview, zh = props.zh, folder = data.kind === "folder";
  const session = folder && hasSessionParts(props.request);
  const archivePaged = !folder && props.archivePages === true && hasSessionParts(props.request);
  const archiveMore = signal(archivePaged);
  const paging = signal<FolderPages | undefined>(props.folderPages);
  const stats = signal<Overview | undefined>(undefined);
  const indexFailed = signal(false), statsFailed = signal(false);
  const pages = signal([{number:1, items:data.entries}]);
  const firstPage = () => pages()[0].number, lastPage = () => pages()[pages().length - 1].number;
  const rows = computed(() => folderWindowRows(pages(), archivePaged ? archivePageRows : folderPageRows));
  const width = signal(props.openingSize.width);
  const loading = signal(false), pageFailed = signal(false), archiveBusy = signal(false);
  const entry = signal<EntryView | undefined>(undefined);
  const inner = () => entry()?.nested?.overview;
  const catalog = () => inner() ?? stats() ?? data;
  const displayingRows = () => !entry() || !!inner();
  const childSize = signal(props.openingSize);
  let sizedEntry:EntryView | undefined;
  effect(() => {
    const selected = entry();
    if (selected !== sizedEntry) {
      sizedEntry = selected;
      const size = untracked(() => props.onEntry(selected));
      if (size) childSize.set(size);
    }
  });
  const dir = dirname(props.request);
  const matchIndex = signal(0);
  let archiveRevision = 0, list: ListRef | undefined, live = true, searchFrame: number | undefined;
  let entryEditor: EditorRef | undefined;
  const ordered = computed(() => {
    const mode = props.sort, items = inner()?.entries.map((row,index) => ({row,index,key:"inner-" + index})) ?? rows();
    if (!mode) return items;
    return [...items].sort((a,b) => {
      const byName = a.row.name.localeCompare(b.row.name);
      const compare = mode.key === "name" ? byName : a.row[mode.key] - b.row[mode.key];
      return (mode.asc ? compare : -compare) || byName || a.index - b.index;
    });
  });
  const matches = computed(() => catalogMatches(ordered(), item => item.row.name, props.search.query()));
  const active = () => props.searchOpen && displayingRows() ? matches().row(matchIndex()) : -1;
  function reveal(index: number) {
    if (index === -1) return;
    cancelAnimationFrame(searchFrame);
    searchFrame = requestAnimationFrame(() => list?.scrollToIndex({index,animated:false,viewPosition:0.5}));
  }
  effect(() => {
    if (!displayingRows()) { props.search.report(0,0); return; }
    const hits = matches();
    matchIndex.set(0);
    props.search.report(hits.count, hits.count ? 1 : 0);
    reveal(hits.row(0));
  });
  effect(() => {
    props.search.register(step => {
      if (!displayingRows()) { entryEditor?.run(step === 1 ? "findNext" : "findPrevious"); return; }
      const hits = matches();
      if (!hits.count) return;
      const index = cycleMatch(matchIndex(), hits.count, step);
      matchIndex.set(index);
      props.search.report(hits.count, index + 1);
      reveal(hits.row(index));
    });
    return () => props.search.register(undefined);
  });
  let indexFrame:number | undefined, statsRevision = 0;
  const refreshed = new WeakSet<OverviewRow[]>();
  cleanup(() => {
    live = false; ++statsRevision; cancelAnimationFrame(searchFrame); cancelAnimationFrame(indexFrame);
    if (session) for (const op of ["folder-index","folder-stats","folder-page"]) cancelSessionPart(props.request,op);
    if (archivePaged) cancelSessionPart(props.request,"archive-page");
  });
  async function loadIndex() {
    indexFailed.set(false);
    try {
      const value = await requestSessionPart(props.request,"folder-index",0);
      if (!live) return;
      const result = sessionFolderIndex(data,value);
      // Replace the enumeration prefix wholesale. Its offsets have no meaning
      // in the final, directories-first order and must never be appended.
      pages.set([{number:1,items:result.entries}]);
      paging.set(result.paging);
      if (!loading()) void loadStats();
    } catch { if (live) indexFailed.set(true); }
  }
  async function loadArchivePage(manual = false) {
    if (!live || !archiveMore() || loading() || entry() || archiveBusy()) return;
    if (!manual && (pageFailed() || props.sort || props.searchOpen)) return;
    const page = lastPage() + 1;
    batch(() => { loading.set(true); pageFailed.set(false); });
    try {
      const value = await requestSessionPart(props.request,"archive-page",page);
      if (!live) return;
      const result = parseArchivePage(value,data,page,props.archiveEntry === true);
      if (!result) throw Error("Invalid archive page");
      batch(() => {
        pages.update(old => [...old,{number:page,items:result.entries}]);
        archiveMore.set(result.more);
      });
      if (manual && !props.searchOpen) reveal(ordered().findIndex(item => item.index === (page - 1) * archivePageRows));
    } catch { if (live) pageFailed.set(true); }
    finally { if (live) loading.set(false); }
  }
  async function loadStats() {
    if (!live || !session || !paging() || stats()) return;
    const revision = ++statsRevision;
    statsFailed.set(false);
    try {
      const value = await requestSessionPart(props.request,"folder-stats",0);
      if (live && revision === statsRevision) {
        stats.set(sessionFolderStats(value));
        void refreshSizes(revision);
      }
    } catch { if (live && revision === statsRevision) statsFailed.set(true); }
  }
  // Only already-visible pages with directory sizes to fill can be refreshed.
  // A page turn takes over the mailbox immediately; never resurrect an eviction.
  async function refreshSizes(revision:number) {
    const p = paging();
    if (!p || p.total > wholeFolderRows || !stats()) return;
    for (const old of pages()) {
      if (!live || revision !== statsRevision || loading()) return;
      if (refreshed.has(old.items) || !old.items.some(row => row.directory && !row.link && !row.cloud)) continue;
      try {
        const value = await requestSessionPart(props.request,"folder-page",old.number);
        if (!live || revision !== statsRevision) return;
        const items = sessionFolderRows(data,p,old.number,value);
        refreshed.add(items);
        pages.set(pages().map(page => page === old ? {number:old.number,items} : page));
      } catch { return; } // sizes remain explicitly unknown, listing still navigable
    }
  }
  if (session) indexFrame = requestAnimationFrame(() => { if (live) void loadIndex(); });
  effect(() => {
    // Ordinary folders sort/search over all their staged rows. Very large
    // folders stay page-by-page so a keystroke cannot pull unbounded data.
    const p = paging();
    if (p && p.total <= wholeFolderRows && (props.sort || props.search.query()) &&
        !loading() && !pageFailed()) {
      if (firstPage() > 1) void loadPage(-1);
      else if (lastPage() < p.count) void loadPage(1);
    }
  });
  async function loadPage(step:1 | -1, manual = false) {
    const p = paging();
    if (!live || !p || loading()) return;
    const value = step === 1 ? lastPage() + 1 : firstPage() - 1;
    if (value < 1 || value > p.count) return;
    if (session) { ++statsRevision; cancelSessionPart(props.request,"folder-stats"); }
    loading.set(true);
    pageFailed.set(false);
    try {
      const next = session ? sessionFolderRows(data,p,value,await requestSessionPart(props.request,"folder-page",value)) :
        value === 1 ? data.entries : parseFolderPage(
        await boundedJson(join(dir, "folder-page-" + value + ".json"), 1024 * 1024), p, value);
      if (!next) throw Error();
      if (live) {
        if (stats()) refreshed.add(next);
        pages.set(slideFolderWindow(pages(), {number:value, items:next}, p.total,!session || !!(props.sort || props.search.query())));
        if (manual && !props.search.query()) reveal(ordered().findIndex(item => item.index === (value - 1) * folderPageRows));
      }
    } catch { if (live) {
      pageFailed.set(true);
      props.onFeedback(zh ? "无法加载条目" : "Couldn’t load entries");
    } }
    finally { if (live) {
      loading.set(false);
      if (session && !loading()) { if (stats()) void refreshSizes(statsRevision); else void loadStats(); }
    } }
  }
  async function openEntry(index: number) {
    if (!live || !props.archiveEntry || archiveBusy() || entry()) return;
    archiveBusy.set(true);
    const revision = ++archiveRevision;
    try {
      const reply = await requestOperation(props.request, "archive-entry", {revision,index},
        value => parseArchiveReply(value, revision), () => live);
      if (reply === "failed") throw Error();
      if (!live) return;
      if ("previewRequest" in reply && reply.previewRequest !== undefined) {
        const sibling = join(dirname(dir), reply.previewRequest), request = join(sibling,"request.previewreq");
        if (sibling === dir || !(await lstat(sibling)).isDirectory()) throw Error("Invalid nested request directory");
        const {previewPayload} = await import("../preview-payload");
        const current = () => live && revision === archiveRevision;
        const nested = await previewPayload(await boundedJson(request, 1024 * 1024,current), request, undefined, true,current);
        if (nested.name !== reply.name || nested.size !== reply.size) throw Error("Mismatched nested entry");
        await prepareVisuals(nested, isOfficeMarkdown(nested));
        if (!live || await requestCancelled(request) || !live) return;
        await publishReady(request);
        if (live) entry.set({name:reply.name,size:reply.size,ext:reply.name.split(".").pop()?.toLowerCase() ?? "",nested});
        return;
      }
      const path = join(dir, reply.asset);
      const info = await lstat(path);
      if (!info.isFile() || info.size !== reply.size) throw Error();
      const ext = /\.[^.]+$/.exec(reply.name)?.[0].slice(1).toLowerCase() ?? "";
      const selected: EntryView = {name:reply.name,size:reply.size,ext};
      const {archiveProbeLimit,archiveProbePlan,entryImageSize,entryText} = await import("../staged-entry");
      const plan = archiveProbePlan(reply.name, ext, info.size, reply.prefixBytes);
      if (!plan && archiveProbeLimit(reply.name, ext, info.size)) selected.missingPrefix = true;
      if (live && plan) {
        const probe = path + plan.suffix;
        const probeInfo = plan.suffix ? await lstat(probe) : info;
        if (!probeInfo.isFile() || probeInfo.size !== plan.bytes) throw Error("Invalid archive prefix");
        if (!live) return;
        const bytes = await readFile(probe);
        if (!live) return;
        if (bytes.length !== plan.bytes) throw Error();
        const sample = bytes.subarray(0, plan.sample);
        const dimensions = entryImageSize(sample, ext);
        if (dimensions) selected.image = {...dimensions, src:pathToFileURL(path).href};
        else {
          selected.truncated = info.size > plan.sample;
          selected.body = entryText(reply.name, sample, selected.truncated);
          if (ext === "svg" && selected.body && !selected.truncated)
            selected.image = (await import("../visual-source")).inertSvg(selected.body);
        }
      }
      if (selected.image && live) await prepareImage();
      if (live) entry.set(selected);
    } catch { if (live) props.onFeedback(zh ? "无法预览此归档条目" : "Couldn’t preview this archive entry"); }
    finally { if (live) archiveBusy.set(false); }
  }
  const sp = (points:number) => points * props.scale;
  const packed = () => catalog().kind === "zip" || catalog().kind === "rar";
  const metaScale = () => Math.min(props.scale, Math.max(0.75, width() / 365));
  const wide = () => width() >= 460 * metaScale();
  const showPacked = () => packed() && wide();
  const summary = () => {
    const data = catalog(), format = inner() ? entry()?.nested?.archiveFormat : props.archiveFormat;
    if (session && !paging())
      return zh ? `已预览 ${data.entries.length} 项 · 非最终顺序` : `${data.entries.length} entries previewed · Unsorted`;
    if (session && !stats())
      return zh ? `${paging()!.total} 个顶层条目` : `${paging()!.total} top-level entries`;
    if (archivePaged && !inner() && data.truncated) {
      const count = Math.max(data.total,rows().length);
      return (format ?? data.kind).toUpperCase() + (zh ? ` · 至少 ${count} 个条目` : ` · At least ${count} entries`);
    }
    const counts = !folder
      ? (zh ? `${data.total} 个条目 · ${data.folders} 个文件夹` : `${data.total} entries · ${data.folders} folders`)
      : (zh ? `${data.files} 个文件 · ${data.folders} 个子文件夹` : `${data.files} files · ${data.folders} folders`);
    const sizes = packed() ? `${byteLabel(data.bytes)} → ${byteLabel(data.packedBytes)}` : byteLabel(data.bytes);
    const rate = data.compression === null ? "" : (zh ? "压缩率 " : "Savings ") + `${(100 * data.compression).toFixed(1)}%`;
    return [folder ? "" : (format ?? data.kind).toUpperCase(), counts, sizes, rate].filter(Boolean).join(" · ");
  };
  const footnote = () => {
    const data = catalog();
    if (session && !paging()) return indexFailed() ? (zh ? "无法加载完整目录" : "Full listing unavailable") :
      (zh ? "正在整理完整目录…" : "Sorting the full listing…");
    if (session && !stats()) return statsFailed() ? (zh ? "文件夹统计不可用" : "Folder totals unavailable") :
      (zh ? "正在统计文件夹…" : "Counting folder contents…");
    return [data.timedOut ? (zh ? "扫描超时，统计不完整" : "Scan timed out; totals are partial") :
      data.truncated ? archivePaged && !inner() ? (zh ? "统计不完整" : "Totals are partial") :
        (zh ? "达到扫描上限，统计不完整" : "Scan limit reached; totals are partial") : "",
      data.listLimited && !paging() && (!archivePaged || inner()) ? (zh ? "仅列出前 500 项" : "First 500 entries listed") : "",
      data.skipped ? (zh ? `跳过 ${data.skipped} 项` : `${data.skipped} items skipped`) : ""].filter(Boolean).join(" · ");
  };
  return <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
    onLayout={({bounds}) => width.set(bounds.size.width)}
    style={{...stack,paddingTop:props.headerInset}}>
    {() => {
      const item = entry();
      if (!item) return null;
      return <View style={inner() ? column : stack}>
        <View style={{flexDirection:"row",gap:space.xs,alignItems:"center",paddingHorizontal:space.sm,
          borderBottomWidth:1,borderColor:palette.line}}>
          <ChromeTextButton scale={props.scale} label={zh ? "返回压缩包目录" : "Back to archive"}
            onPress={() => { entryEditor = undefined; entry.set(undefined); }}/>
          <Text style={{...nameStyle,color:palette.fg,fontSize:sp(type.chrome)}}>{item.name}</Text>
        </View>
        {inner() ? null : item.nested ? <NestedPreview railWidth={props.railWidth} onSidebar={props.onSidebar} file={item.nested} scale={props.scale} visualZoom={props.visualZoom}
          openingSize={childSize()} keyboard={() => !props.searchOpen} onActionFocus={props.onActionFocus}
          onFeedback={props.onFeedback} onSpace={props.onSpace} search={props.search} searchOpen={props.searchOpen}
          onSearchEditor={editor => { entryEditor = editor; }}/> :
          item.image ? <ImagePreview visualZoom={props.visualZoom} scale={props.scale} {...item.image} zh={zh} keyboard={() => !props.searchOpen}
          onReady={() => {}} onError={() => entry.set({...item,image:undefined})} onFeedback={props.onFeedback}
          onActionFocus={props.onActionFocus} onZoomChange={props.onZoomChange}/> :
          item.body !== undefined ? <View style={{...stack,padding:space.sm}}>
            <Editor readOnly softWrap fontSize={sp(13)} lineHeight={sp(20)} activeLine={false} scrollBeyondLastLine={false}
              ref={ref => { entryEditor = ref; }}
              search={props.searchOpen ? {query:props.search.query()} : null}
              onSearchChange={({result}) => { if (props.searchOpen) props.search.report(result.count,
                result.current == null ? 0 : result.current + 1); }}
              style={{flex:1,backgroundColor:palette.canvas}} value={item.body} language={item.ext}/>
            {item.truncated ? <PreviewNotice label={zh ? "仅显示条目开头" : "Showing only the beginning"}/> : null}
          </View> : <PreviewStatus name={item.name} size={byteLabel(item.size)}
            reason={item.missingPrefix ? (zh ? "宿主未提供预览前缀，请先解压此条目。" : "The host did not provide a preview prefix. Extract the entry to preview it.") : zh ? "此条目已提取，但不支持在压缩包内预览。" : "This entry was extracted, but its format can’t be previewed inside the archive."}/>}
      </View>;
    }}
    <View accessibilityElementsHidden={!displayingRows()} style={{...stack,display:displayingRows() ? "flex" : "none"}}>
    <View style={{width:"100%",flexDirection:"row",justifyContent:"space-between",alignItems:"center",
      height:38 * metaScale(),flexShrink:0,gap:space.sm,paddingHorizontal:sp(space.lg)}}>
      <Text accessibilityLabel={summary()} style={{...nameStyle,color:palette.fg,textOverflow:"ellipsis",fontSize:type.chrome * metaScale()}}>{summary()}</Text>
      <OverviewSortControl sort={props.sort} zh={zh} scale={metaScale()} onSort={props.onSort}/>
    </View>
    <View role="row" style={{...rowStyle(),minHeight:sp(32),flexShrink:0,gap:sp(space.sm),paddingHorizontal:sp(space.lg),
      backgroundColor:palette.codeBlock,borderTopWidth:1}}>
      <Text role="columnheader" style={{...nameStyle,color:palette.secondary,fontSize:type.chrome * metaScale()}}>{folder ?
        (zh ? "名称" : "Name") : (zh ? "路径" : "Path")}</Text>
      <Text role="columnheader" style={meta("size",metaScale())}>{zh ? "大小" : "Size"}</Text>
      {showPacked() ? <Text role="columnheader" style={meta("packed",metaScale())}>{zh ? "压缩后" : "Packed"}</Text> : null}
      <Text role="columnheader" style={meta("modified",metaScale())}>{zh ? "修改时间" : "Modified"}</Text>
    </View>
    <List each={ordered()} keyExtractor={value => value.key} ref={ref => { list = ref; }}
      estimatedItemSize={sp(32)} role="table" accessibilityLabel={zh ? "条目" : "Entries"} focusable smoothWheel
      onScroll={archivePaged ? ({offset,size,contentSize}) => {
        if (archiveScrollNearEnd(offset.y,size.height,contentSize.height)) void loadArchivePage();
      } : undefined}
      style={stack}
      empty={() => <Text style={{padding:space.lg,fontSize:sp(type.body),color:palette.fg}}>
        {zh ? "没有可显示的条目" : "No entries to show"}
      </Text>}>
      {(value, index) => <Entry row={() => value().row} kind={catalog().kind} zh={zh}
        active={active() === index()} busy={archiveBusy()} scale={props.scale} metaScale={metaScale()} packed={showPacked()} wide={wide()}
        onOpen={folder && props.onFolderEntry && !value().row.link && !value().row.cloud ?
          () => props.onFolderEntry?.(value().index,value().row.name) : !inner() && props.archiveEntry && value().row.extractable ? () => void openEntry(value().index) : undefined}/>}
    </List>
    {footnote() ? <Text style={{paddingHorizontal:sp(space.lg),paddingVertical:sp(space.sm),borderTopWidth:1,borderColor:palette.line,
      fontSize:sp(type.chrome),color:palette.fg}}>{footnote()}</Text> : null}
    {indexFailed() || statsFailed() ? <ChromeTextButton scale={props.scale} label={zh ? "重试" : "Retry"}
      onPress={() => { if (indexFailed()) void loadIndex(); else void loadStats(); }}/> : null}
    {archivePaged && !inner() ? <View style={{flexDirection:"row",alignItems:"center",justifyContent:"space-between",
      paddingHorizontal:sp(space.lg),borderTopWidth:1,borderColor:palette.line}}>
      <Text style={{color:palette.fg,fontSize:sp(type.chrome)}}>
        {pageFailed() ? (zh ? "无法加载更多条目" : "Couldn’t load more entries") :
          data.truncated ? (zh ? `已加载 ${rows().length} 项` : `${rows().length} entries loaded`) :
          (props.sort || props.searchOpen) && archiveMore() ? (zh ? `当前范围 · ${rows().length} / ${data.total}` :
            `Current range · ${rows().length} / ${data.total}`) : `${rows().length} / ${data.total}`}
      </Text>
      {archiveMore() ? <ChromeTextButton scale={props.scale} label={loading() ? (zh ? "正在加载…" : "Loading…") :
        pageFailed() ? (zh ? "重试" : "Retry") : (zh ? "加载更多" : "Load more")}
        disabled={loading() || archiveBusy()} onPress={() => void loadArchivePage(true)}/> : null}
    </View> : null}
    {(paging()?.count ?? 0) > 1 ? <View style={{flexDirection:"row",alignItems:"center",justifyContent:"space-between",
      paddingHorizontal:sp(space.lg),borderTopWidth:1,borderColor:palette.line}}>
      <Text style={{color:palette.secondary,fontSize:sp(type.chrome)}}>
        {(firstPage() > 1 || lastPage() < paging()!.count) && (props.sort || props.searchOpen) ? (zh ? "当前范围 · " : "Current range · ") : ""}
        {(firstPage() - 1) * folderPageRows + 1}–{Math.min(lastPage() * folderPageRows, paging()!.total)} / {paging()!.total}
      </Text>
      {firstPage() > 1 ? <ChromeTextButton scale={props.scale} label={zh ? "上一页" : "Previous"}
        disabled={loading()} onPress={() => void loadPage(-1,true)}/> : null}
      {lastPage() < paging()!.count ? <ChromeTextButton scale={props.scale} label={loading() ? (zh ? "正在加载…" : "Loading…") : (zh ? "加载更多" : "Load more")}
        disabled={loading()} onPress={() => void loadPage(1,true)}/> : null}
    </View> : null}
    </View>
  </View>;
}

function NestedPreview(props:{railWidth:number; onSidebar:(width:number) => void; file:Item; scale:number; visualZoom:VisualZoom; openingSize:Bounds["size"]; keyboard:() => boolean;
  search:SearchNavigation; searchOpen:boolean; onSearchEditor:(editor:EditorRef | undefined) => void;
  onActionFocus:(focused:boolean) => void; onFeedback:(label:string) => void; onSpace:(toggle:(() => void) | undefined) => void}) {
  const f = props.file;
  const failed = signal(false);
  if (f.notice) return <PreviewStatus name={f.name} size={byteLabel(f.size)} reason={noticeReason(f.notice,f.zh)} detail={f.noticeDetail}/>;
  if (f.media) return <MediaPreview headerInset={0} media={f.media} name={f.name} size={f.size} zh={f.zh}
    src={pathToFileURL(join(dirname(f.request),f.media.asset)).href} request={f.request} frameEnabled={f.videoFrame}
    visualZoom={props.visualZoom} scale={props.scale} keyboard={props.keyboard} onActionFocus={props.onActionFocus}
    onSpace={props.onSpace} onFeedback={props.onFeedback}/>;
  if (f.page !== undefined) return <If when={!failed()} else={<PreviewStatus name={f.name} size={byteLabel(f.size)}
    reason={noticeReason({kind:"failed",code:"invalid-pdf"},f.zh)}/>}>
    <PdfPreview headerInset={0} railWidth={props.railWidth} onSidebar={props.onSidebar} request={f.request} count={f.pageCount!}
      textAvailable={!!(f.pdfText || f.pdfTextPage)} textByPage={f.pdfTextPage === true}
      first={{page:f.page,image:f.image!,width:f.width!,height:f.height!,imageWidth:f.imageWidth,imageHeight:f.imageHeight}}
      zh={f.zh} onReady={() => {}} onError={() => failed.set(true)} onActionFocus={props.onActionFocus}
      scale={props.scale} visualZoom={props.visualZoom} onFeedback={props.onFeedback}/>
  </If>;
  if (f.image) return <ImagePreview src={pathToFileURL(join(dirname(dirname(f.request)),f.image)).href}
    font={f.font} width={f.width!} height={f.height!} pixelWidth={f.imageWidth} pixelHeight={f.imageHeight}
    zh={f.zh} keyboard={props.keyboard} visualZoom={props.visualZoom} scale={props.scale}
    onFeedback={props.onFeedback} onActionFocus={props.onActionFocus} onZoomChange={() => {}}
    onReady={() => {}} onError={() => props.onFeedback(f.zh ? "无法显示图像" : "Couldn’t display the image")}/>;
  let searchText:string | undefined;
  function searchable() {
    if (searchText === undefined) {
      searchText = f.body ?? "";
      try {
        if (isOfficeMarkdown(f) && canParseMarkdownForSearch(searchText))
          searchText = TextView.plainText(TextView.parse(searchText,{...markdownOptions,links:false,math:false})) || searchText;
      } catch { /* The staged body is still searchable. */ }
    }
    return searchText;
  }
  cleanup(() => props.onSearchEditor(undefined));
  return <View style={stack}>
    <View accessibilityElementsHidden={props.searchOpen} style={{...stack,display:props.searchOpen ? "none" : "flex"}}>
      <MarkdownPreview keyboard={() => /\.pptx$/i.test(f.name) && !props.searchOpen} headerInset={0} railWidth={props.railWidth} onSidebar={props.onSidebar} body={f.body!} styles={markdownStyles()} office workbook={/\.xlsx?$/i.test(f.name)}
        worksheets={/\.xlsx?$/i.test(f.name) ? workbookIndex(f) : undefined}
        zh={f.zh} request={f.request} officeImages={f.officeImages} officeSheets={f.officeSheets} officeSlides={f.officeSlides}
        scale={props.scale} openingSize={props.openingSize} onReady={() => {}} onActionFocus={props.onActionFocus}/>
    </View>
    <If when={props.searchOpen}>
      <Editor readOnly softWrap activeLine={false} scrollBeyondLastLine={false} value={searchable()}
        fontSize={13 * props.scale} lineHeight={20 * props.scale} style={{flex:1,backgroundColor:palette.canvas}}
        ref={props.onSearchEditor} search={{query:props.search.query()}}
        onSearchChange={({result}) => { if (props.searchOpen) props.search.report(result.count,result.current == null ? 0 : result.current + 1); }}/>
    </If>
  </View>;
}
