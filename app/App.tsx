import { Clipboard, Text, View, batch, computed, effect, keymap, mount, reduceMotion, signal } from "nsh";
import type { MouseEvent, ViewRef } from "nsh";
import { AlertDialog, Editor, TextView } from "nsh/base";
import type { EditorRef } from "nsh/base";
import { Application, currentWindow, displays } from "nsh/desktop";
import { lstat, readFile, rename, stat, unlink, writeFile } from "fs/promises";
import { dirname, join } from "path";
import process from "process";
import { pathToFileURL } from "url";
import { runnerBudget, skipHighlighting } from "./load-budget";
import { isOfficeMarkdown, parseTextReply, type TextAction } from "./preview-content";
import { previewPayload, type Item } from "./preview-payload";
import { activateSessionParts } from "./session-parts";
import { gridPanel, workbookIndex } from "./worksheet-preview";
import { fontFooterHeight, markdownReadingSize, minWindow, previewWindowSize, sidebarSize, windowCap } from "./preview-layout";
import { interpolatePreviewFrame, nextZoom, physicalZoomKey, previewFrame as centeredFrame, previewResizeAnchor,
  type OpeningPlacement } from "./preview-zoom";
import { noticeReason, readOnlyLabel } from "./preview-notice";
import { boundedJson, notifyRequestChange, optionalStat, publishReady, requestCancelled, requestChanges, requestOperation, saveReply, waitForRequest, writePinned } from "./request-files";
import { ChromeTextButton, PreviewChrome, PreviewNotice, PreviewStatus } from "./ui/PreviewChrome";
import { GraphvizSummary } from "./ui/GraphvizSummary";
import { SourceChangeNotice } from "./ui/SourceChangeNotice";
import { SqlitePreview } from "./ui/SqlitePreview";
import type { OutlineAction } from "./ui/PreviewChrome";
import type { ImageViewPosition } from "./ui/ImagePreview";
import type { MediaViewPosition } from "./ui/MediaPreview";
import type { PdfViewPosition } from "./ui/pdf-reading-position";
import { SearchBar } from "./ui/SearchBar";
import type { SearchNavigation } from "./ui/SearchBar";
import { ImagePreview, MarkdownPreview, MediaPreview, NotebookPreview, OverviewPreview, PdfPreview, PreviewGrid,
  prepareMarkdownOpening, prepareVisuals, preloadCommonVisuals } from "./preview-features";
import type { MarkdownOpening } from "./MarkdownPreview";
import { readPreferences, writePreferences, type OverviewSort, type PreviewPreferences } from "./preview-preferences";
import { createWarmStandby, primedMarker, standbyMilliseconds, warmMarker } from "./warm-standby";
import { deferPreviewReveal } from "./preview-reveal";
import { idleVisualPreload } from "./idle-visual-preload";
import { chrome, motion, shortcuts, space, type } from "./ui/preview-theme";
import { markdownStyles, palette } from "./ui/preview-colors";
import { configExtension, createNavigationIntent, hasUnsavedDraft, isNewVersion, launchMonitor,
  delimitedRevision, matchesExplorerReplacement, navigationKeys, type parseDelimited, replacementReply,
  type Direction, type Navigable } from "./preview-interaction";
import { canParseMarkdownForSearch, markdownOptions } from "./markdown-preview-plan";
import { parseMarkdownTables } from "./markdown-table-breaks";
import { placeMarkdownEditor, type MarkdownPositionReader } from "./markdown-reading-position";
import { allowSourceReload, sourceRefreshAction, watchSourceChange, type SourceChange } from "./source-refresh";
import type { ChildTarget } from "./ui/child-window";
import manifest from "./nsh.json";

type DismissAction = "closed" | "open" | "locate";
type SaveResult = "saved" | "conflict" | "limit" | "invalid" | "error";
type SaveStatus = "editable" | "dirty" | "saving" | SaveResult;
type Draft = {
  item: Item; value: string; saved: string; revision: number; status: SaveStatus;
  timer?: ReturnType<typeof setTimeout>; pending?: Promise<SaveResult>;
  queuedSave?: {body:string; task:Promise<SaveResult>};
};
type Replacement = {from:Item; direction:Direction} |
  {from:Item; reload:true; edit?:Draft; value?:string; discard:boolean; decision:number; automatic?:number};
type ReloadPosition = {
  line?:number; scroll?:Awaited<ReturnType<EditorRef["scrollOffset"]>>;
  selections?:Awaited<ReturnType<EditorRef["selections"]>>;
  editorFocused?:boolean; searchFocused?:boolean;
  outlineOpen?:boolean;
  image?:ImageViewPosition; media?:MediaViewPosition; pdf?:PdfViewPosition;
};
const saveDelay = 450;
const textLimit = 160 * 1024;
const dismissArg = "--dismiss-preview=";
const validRequest = /^(?:(?:windows|cli)\/(?:v2\/(?:sessions\/)?)?)?[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}\/request\.previewreq$/;
const requestRoot = process.dataDir ? join(process.dataDir, "requests") : "";
const requestPrefix = requestRoot && requestRoot.replace(/\\/g, "/").toLowerCase() + "/";
const topBarPreference = process.dataDir ? join(process.dataDir, "top-bar.preference") : "";
// The packaged Windows launcher binds this NSH filesystem anchor to LocalAppData.
const settingsDir = "${homeDir}/FlashPeek";
const preferencesPath = settingsDir + "/preferences.json";

function requestPath(input: string) {
  if (typeof input !== "string" || !requestPrefix) return null;
  const candidate = input.replace(/\\/g, "/");
  if (candidate.slice(0, requestPrefix.length).toLowerCase() !== requestPrefix) return null;
  const relative = candidate.slice(requestPrefix.length);
  if (!validRequest.test(relative)) return null;
  return join(requestRoot, ...relative.split("/"));
}

function mark(request: string, kind: "failed" | DismissAction | "recycle" | "blocked",
    pid = "") {
  const dir = dirname(request);
  if (kind !== "recycle") return writeFile(join(dir, kind), "").catch(() => {});
  const tmp = join(dir, kind + ".tmp");
  return writeFile(tmp, pid)
    .then(() => rename(tmp, join(dir, kind))).catch(() => {});
}

async function readRunnerPid() {
  const launch = process.env.FLASHPEEK_LAUNCH ?? "";
  if (!requestRoot || !/^[1-9][0-9]{0,9}$/.test(launch)) return "";
  const file = join(requestRoot, "runner-" + launch);
  try {
    const info = await lstat(file);
    const pid = info.isFile() && info.size <= 10 ? await readFile(file, "utf8") : "";
    if (!/^[1-9][0-9]{0,9}$/.test(pid)) return "";
    await unlink(file).catch(() => {});
    return pid;
  } catch { return ""; }
}

function sizeLabel(size: number) {
  if (size >= 1048576) return `${(size / 1048576).toFixed(1)} MiB`;
  if (size >= 1024) return `${(size / 1024).toFixed(1)} KiB`;
  return `${size} B`;
}

function extension(f: Item) {
  return typeof f.ext === "string" && f.ext ? f.ext.toLowerCase() : /\.([^.]+)$/.exec(f.name.toLowerCase())?.[1] ?? "";
}

function delimiter(f: Item) {
  const ext = /\.(csv|tsv)$/i.exec(f.name)?.[1].toLowerCase() ?? extension(f);
  return ext === "csv" ? "," : ext === "tsv" ? "\t" : undefined;
}

function openingFrame(...[base,current,work,minimum,cap]:[...Parameters<typeof centeredFrame>,typeof minWindow]) {
  const size = {width:Math.min(cap.width,base.width),height:Math.min(cap.height,base.height)};
  return centeredFrame(size,current,work,{
    width:Math.min(minimum.width,cap.width),height:Math.min(minimum.height,cap.height),
  });
}

function openingContent(f:Item, headerPinned:boolean, table?:ReturnType<typeof parseDelimited>):Parameters<typeof previewWindowSize>[0] {
  const header = headerPinned ? chrome.height : 0;
  if (f.notice) return {notice:true};
  if (f.graphviz) return {panel:{width:620,height:Math.min(500,210 + 20 * (f.body?.split("\n",15).length ?? 0))}};
  if (f.notebookContent) return {panel:{width:680,height:f.notebookContent.cells.length ? 540 : 200}};
  if (f.sqlite) {
    const table = f.sqlite.first;
    const panel = gridPanel(table?.columns.length ?? 0,table?.rows.length ?? 0,new Map(),false);
    return {panel:{width:Math.max(400,panel.width + (f.sqlite.tables.length > 1 ? 152 : 0)),
      height:Math.max(220,panel.height + chrome.control)}};
  }
  if (f.overview?.kind === "folder") return {panel:{width:630,
    height:header + 38 + 32 + 32 * Math.max(1,f.overview.entries.length) + 24}};
  if (f.overview) return {panel:{width:630,height:Math.min(520,136 + f.overview.entries.length * 32)}};
  if (f.media) return f.media.kind === "audio" ? {panel:{width:460,height:300}} :
    {width:f.media.width,height:f.media.height,footer:96 + header};
  if (f.image || f.svgPreview) return {width:f.width ?? f.svgPreview!.width,height:f.height ?? f.svgPreview!.height,
    footer:header + (f.font ? fontFooterHeight : f.page !== undefined ? 44 : 0)};
  const slide = f.officeSlides?.find(page => page.frame)?.frame;
  if (slide) return {width:slide.width,height:slide.height,footer:chrome.height + space.xs};
  if (table) return {panel:gridPanel(table.headers.length,table.rows.length,new Map(),false)};
  if (isOfficeMarkdown(f) && /\.xlsx?$/i.test(f.name)) {
    const grid = workbookIndex(f)[0]?.grid;
    if (grid) return {panel:gridPanel(grid.headers.length,grid.rowCount,
      new Map(f.officeSheets?.[0]?.columns.map(c => [c.index,c.widthChars])),true)};
  }
  return {body:f.body ?? "",markdown:!f.textPaging && isMarkdown(f),lineNumbers:editorHasLineNumbers(extension(f))};
}

function isMarkdown(f: Item) {
  return f.body !== undefined && !f.notice && (isOfficeMarkdown(f) ||
    ["md", "markdown"].includes(extension(f)) || /\.(?:md|markdown)$/i.test(f.name));
}

function editorHasLineNumbers(ext: string) {
  return Boolean(ext && !["txt", "md", "markdown", "log"].includes(ext));
}

async function readLegacyPin() {
  if (!topBarPreference) return false;
  try {
    const stored = await stat(topBarPreference);
    return stored.isFile() && stored.size === 1 && (await readFile(topBarPreference, "utf8")) === "0";
  } catch {
    return false;
  }
}

async function pendingUpdate() {
  try {
    const value = await boundedJson(settingsDir + "/update-state.json", 8192) as {version?: unknown} | null;
    return isNewVersion(value?.version, manifest.version) ? value.version : "";
  } catch { return ""; }
}

function saveLabel(status: SaveStatus, zh: boolean, manual: boolean) {
  switch (status) {
    case "editable": return manual
      ? (zh ? "可编辑 · Ctrl+S 保存" : "Editable · Ctrl+S to save")
      : (zh ? "可编辑 · 自动保存" : "Editable · Autosave");
    case "dirty": return zh ? "未保存 · Ctrl+S 保存" : "Unsaved · Ctrl+S to save";
    case "saving": return zh ? "正在保存…" : "Saving…";
    case "saved": return zh ? "已保存" : "Saved";
    case "conflict": return zh ? "原文件已变更，未覆盖" : "File changed on disk; not overwritten";
    case "limit": return zh ? "超出编辑限制，未保存" : "Edit limit exceeded; not saved";
    case "invalid": return zh ? "配置语法无效，未保存" : "Invalid config syntax; not saved";
    case "error": return zh ? "保存失败 · Ctrl+S 重试" : "Save failed · Ctrl+S to retry";
  }
}

function App() {
  const win = currentWindow();
  // NSH 0.7.2 opens an implicit content window even with defaultVisible:false.
  // Hide it before the first native show; the IPC host stays available.
  win.hide();
  const item = signal<Item | null>(null);
  const primingShell = signal(process.env.FLASHPEEK_RESIDENT === "renew" || process.env.FLASHPEEK_RESIDENT === "prewarm");
  // Only a render model, never an active item or a filesystem request. Prepare
  // the real text layout and toolbar glyphs on the hidden successor.
  const emptyShell: Item = {request:"",name:"",size:0,openable:false,locatable:false,zh:false,body:""};
  const saveStatus = signal<SaveStatus>("editable");
  const pinned = signal(false);
  const zoom = signal(100);
  const scale = () => zoom() / 100;
  const fullScreen = computed(() => win.state()?.mode === "fullScreen");
  const scaled = (points:number) => points * scale();
  const chunk = signal<Item["textPaging"]>(undefined), chunkBusy = signal(false), chunkChanged = signal(false);
  let chunkRevision = 0;
  const update = signal("");
  const feedback = signal("");
  const viewBody = signal("");
  const sourceMode = signal(false);
  const sourceEditorMounted = signal(false);
  const plainMarkdown = signal(false);
  const autoHide = signal(true);
  const overviewSort = signal<OverviewSort | null>(null);
  const readOnlyDismissed = signal(false);
  const hoverTop = signal(false);
  const actionFocused = signal(false);
  const showSaved = signal(false);
  const searchOpen = signal(false), searchQuery = signal("");
  const searchInputFocused = signal(false), imageZoomed = signal(false);
  const searchCount = signal({count:0, current:0});
  let searchEditor: EditorRef | undefined;
  let listSearch: ((step: 1 | -1) => void) | undefined;
  let mediaSpace: (() => void) | undefined;
  let returnFocus: EditorRef | undefined;
  let searchFocus: (() => void) | undefined;
  const chromeVisible = computed(() => !autoHide() || hoverTop() || actionFocused() || searchOpen());
  const monitorHint = process.env.FLASHPEEK_LAUNCH_MONITOR;
  let firstWindow = true;
  const legacyPin = readLegacyPin();
  let preferenceWrite = Promise.resolve();
  let preferenceRevision = 0;
  let preferencesInitialized = false;
  let leaveTimer: ReturnType<typeof setTimeout> | undefined;
  let savedTimer: ReturnType<typeof setTimeout> | undefined;
  let feedbackTimer: ReturnType<typeof setTimeout> | undefined;
  let updateTimer: ReturnType<typeof setTimeout> | undefined;
  let resizeFrame: number | undefined;
  const contentFrames = new Set<number>();
  function afterContentFrame(callback:() => void) {
    const frame = requestAnimationFrame(() => {
      contentFrames.delete(frame);
      callback();
    });
    contentFrames.add(frame);
  }
  function cancelContentFrames() {
    for (const frame of contentFrames) cancelAnimationFrame(frame);
    contentFrames.clear();
  }
  let updateCheckedAt = -Infinity;
  let viewportHeight = 0;
  let rootView:ViewRef | undefined;
  let focusDepartures = 0;
  let childHandoff:Item | undefined;
  let needsKeyTarget = false;
  let openingSize = minWindow;
  let openingReadingSize = minWindow;
  let appliedMinimum = minWindow;
  let markdownOpening: MarkdownOpening | undefined;
  let openingPlacement: OpeningPlacement | undefined;
  let rootBase = minWindow, sidebar = 0, railBase:typeof minWindow | undefined;
  const railWidth = signal(0), nestedArrowKeys = signal(false);
  let windowBase = minWindow;
  let tableRevision: ReturnType<typeof delimitedRevision> | undefined;
  let serial = 0, lastRequest = "", timer: ReturnType<typeof setTimeout>;
  let queued: {request: string; monitor?:string; ticket: number; wake:Promise<void>} | undefined;
  let reading = false;
  let replacing = false, replacementRevision = 0;
  const navigation = createNavigationIntent();
  let recycle = "";
  const runnerPid = readRunnerPid();
  const standbyMs = standbyMilliseconds(process.env.FLASHPEEK_WARM_STANDBY_MS);
  let resident = standbyMs > 0 && !!process.env.FLASHPEEK_RESIDENT;
  const idleMarker = (permanent:boolean) => runnerPid.then(pid =>
    manifest.singleInstance && standbyMs > 0 ? warmMarker(requestRoot,pid,permanent) : undefined);
  const standby = createWarmStandby(standbyMs, idleMarker(false), () => Application.quit(), idleMarker(true));
  let primeCancelled = false, primeFile:ReturnType<typeof primedMarker>;
  let primeWrite:Promise<void> = Promise.resolve();
  const primeCurrent = () => !primeCancelled && serial === 0 && !item() && primingShell();
  function cancelPrime() {
    primeCancelled = true;
    return primeWrite = primeWrite.then(async () => { await primeFile?.remove(); primeFile = undefined; }).catch(() => {});
  }
  const primeVisuals = idleVisualPreload(() => resident && !item() && !reading && !queued && !recycle,
    () => preloadCommonVisuals());
  const recycleMarks = new Map<string, Promise<void>>();
  function markRecycle(request: string) {
    const sent = recycleMarks.get(request) ?? runnerPid.then(pid => mark(request, "recycle", pid));
    recycleMarks.set(request, sent);
    return sent;
  }
  let draft: Draft | undefined;
  let sourceWatch: ReturnType<typeof watchSourceChange> | undefined;
  let sourceChange: SourceChange | undefined, sourceAttempt = 0, sourceDecision = 0;
  const sourceUnavailable = signal(false), sourceReloadFailed = signal(false);
  const sourceReloading = signal<"manual" | "automatic" | false>(false);
  const keepingDraft = signal(false);
  const conflictHasDraft = signal(false);
  let reloadPosition: ReloadPosition | undefined;
  let readImagePosition:(() => ImageViewPosition) | undefined, readMediaPosition:(() => MediaViewPosition) | undefined;
  let readPdfPosition:(() => PdfViewPosition) | undefined;
  let sourceEditor: EditorRef | undefined;
  let readMarkdownLine: MarkdownPositionReader | undefined, markdownLine: number | undefined;
  let readOutlineOpen: (() => boolean) | undefined;
  let lastMarkdownEditorLine: number | undefined;
  let editorBookmark: { editor:EditorRef; line:number; offset:number } | undefined;
  let modeChange = 0;
  const editorFocused = signal(false);
  const editing = () => Boolean(item()?.editable && (sourceMode() || editorFocused()));
  let paintedRequest = "";
  let navigationReady = "";
  let awaitingPresentation: { item:Item; reveal:ReturnType<typeof deferPreviewReveal> } | undefined;
  let visibleHandoff: (() => void) | undefined;
  const dismissing = signal(false);
  let pinWrite = Promise.resolve();
  function syncPin(request:string, enabled:boolean) {
    pinWrite = pinWrite.then(async () => writePinned(request, enabled ? await runnerPid : null,
      () => pinned() && item()?.request === request && paintedRequest === request)).catch(() => {
      const f = item();
      if (f?.request === request && pinned() === enabled) showFeedback(f.zh ?
        "无法同步并排预览状态" : "Couldn’t sync comparison window state");
    });
    return pinWrite;
  }
  function togglePin() {
    const enabled = !pinned();
    win.set({level:enabled ? "floating" : "normal"});
    pinned.set(enabled);
    const f = item();
    if (f && (!enabled || paintedRequest === f.request)) void syncPin(f.request, enabled);
  }
  function toggleFullScreen() {
    if (!item() || dismissing()) return;
    cancelAnimationFrame(resizeFrame);
    resizeFrame = undefined;
    openingPlacement = undefined;
    railBase = undefined;
    railWidth.set(sidebar);
    win.setMode(fullScreen() ? "normal" : "fullScreen");
  }
  function setZoom(direction:-1 | 0 | 1) {
    if (!item() || dismissing()) return;
    const percent = nextZoom(zoom(), direction);
    zoom.set(percent);
    showFeedback(`${percent}%`);
  }
  function setSidebar(width:number, force = false) {
    if (!force && sidebar === width) return;
    const wasClosed = !sidebar;
    sidebar = width;
    const state = win.state();
    if (state?.mode === "fullScreen") { railWidth.set(width); return; }
    const anchor = previewResizeAnchor(openingPlacement,state);
    openingPlacement = undefined;
    if (!anchor) { railWidth.set(width); return; }
    const {frame:current,work} = anchor;
    if (force) railBase = undefined;
    else if (wasClosed && resizeFrame === undefined) railBase = current.size;
    const base = railBase ?? windowBase;
    // A late automatic rail also respects the opening cap. Don't shrink a
    // preview that was already resized larger by the user.
    const cap = anchor.cap ?? windowCap(state?.display?.bounds.size ?? work.size,work.size);
    const limit = {width:Math.max(cap.width,current.size.width),height:Math.max(cap.height,current.size.height)};
    const from = railWidth();
    resizeTo(openingFrame({width:base.width + width,height:base.height},current,work,minWindow,limit),current,
      t => railWidth.set(from + (width - from) * t));
  }
  function resizeTo(target:ReturnType<typeof centeredFrame>, from?:ReturnType<typeof centeredFrame>, animate?:(progress:number) => void) {
    cancelAnimationFrame(resizeFrame);
    resizeFrame = undefined;
    if (!from || reduceMotion() ||
        !animate && from.origin.x === target.origin.x && from.origin.y === target.origin.y &&
        from.size.width === target.size.width && from.size.height === target.size.height) {
      animate?.(1);
      win.setBounds(target);
      return;
    }
    // NSH 0.7.2's Windows setBounds does not animate. Ease one full frame at a
    // time so position and size change in the same native operation.
    let start:number | undefined;
    function step(timestamp:number) {
      start ??= timestamp;
      const progress = (timestamp - start) / motion.resize;
      animate?.(1 - (1 - Math.min(1,progress)) ** 3);
      win.setBounds(progress >= 1 ? target : interpolatePreviewFrame(from!,target,progress));
      resizeFrame = progress < 1 ? requestAnimationFrame(step) : undefined;
    }
    resizeFrame = requestAnimationFrame(step);
  }
  async function changeChunk(action:TextAction) {
    const f = item(), page = chunk();
    if (!f || !page || chunkBusy() || chunkChanged() || paintedRequest !== f.request ||
        action === "next" && !page.hasNext || action === "prev" && !page.hasPrevious) return;
    chunkBusy.set(true);
    const revision = ++chunkRevision, current = () => item() === f && !dismissing();
    const offset = action === "next" ? page.chunkEnd : action === "prev" ? page.chunkStart : undefined;
    try {
      const response = await requestOperation(f.request, "text-chunk", {revision,action,offset},
        value => parseTextReply(value, revision, page.totalBytes, action), current);
      if (!current()) return;
      if (response.status === "ok") {
        const paging = response.paging;
        batch(() => { viewBody.set(response.body); chunk.set(paging); searchCount.set({count:0,current:0}); });
        afterContentFrame(() => {
          if (item() !== f || chunk() !== paging) return;
          if (action === "tail") sourceEditor?.run("moveDocumentEnd");
          else sourceEditor?.run("moveDocumentStart");
        });
      } else if (response.status === "changed") {
        chunkChanged.set(true);
        showFeedback(f.zh ? "文件已变更，请重新打开预览。" : "File changed. Reopen the preview.");
      } else if (response.status === "busy") {
        showFeedback(f.zh ? "文件正被其他程序占用，请重试。" : "Another program is using the file. Try again.");
      } else if (response.status === "end") {
        showFeedback(f.zh ? "没有更多内容" : "No more content");
      } else throw Error("Text chunk unavailable");
    } catch { if (current()) showFeedback(f.zh ? "无法读取此段，可重试。" : "Couldn’t read this section. Try again."); }
    finally { if (item() === f) chunkBusy.set(false); }
  }
  function showFeedback(label: string) {
    clearTimeout(feedbackTimer);
    feedback.set(label);
    feedbackTimer = setTimeout(() => feedback.set(""), 2100);
  }
  function resetSearch() {
    searchOpen.set(false);
    searchInputFocused.set(false);
    searchQuery.set("");
    searchCount.set({count:0,current:0});
    returnFocus = undefined;
  }
  function closeSearch() {
    const focus = returnFocus, active = item();
    batch(resetSearch);
    if (focus) afterContentFrame(() => { if (item() === active) focus.focus(); });
  }
  function openSearch() {
    if (searchOpen()) searchFocus?.();
    else {
      returnFocus = editorFocused() ? sourceEditor : undefined;
      searchOpen.set(true);
    }
  }
  function searchMove(step: 1 | -1) {
    if (item()?.overview && listSearch) listSearch(step);
    else searchEditor?.run(step === 1 ? "findNext" : "findPrevious");
  }
  const search: SearchNavigation = {
    query:searchQuery,
    report:(count, current) => searchCount.set({count,current}),
    register:move => { listSearch = move; },
  };
  function toggleAutoHide() {
    if (!item() || dismissing()) return;
    const enabled = !autoHide();
    batch(() => {
      autoHide.set(enabled);
      if (!enabled) clearHover();
    });
    persist({pinHeader:!enabled});
  }
  function changeOverviewSort(sort:OverviewSort) {
    if (!item()?.overview || dismissing()) return;
    overviewSort.set(sort);
    persist({overviewSort:sort});
  }
  function persist(patch:Partial<PreviewPreferences>) {
    preferenceRevision++;
    preferenceWrite = preferenceWrite.then(() => writePreferences(preferencesPath, patch)).catch(() => {
      const f = item();
      if (f) showFeedback(f.zh ? "无法保存预览设置" : "Couldn’t save preview settings");
    });
  }
  async function loadPreferences() {
    const revision = preferenceRevision;
    await preferenceWrite;
    const fallback = await legacyPin;
    return {revision, fallback, value:await readPreferences(preferencesPath, fallback).catch(() => undefined)};
  }
  function applyPreferences(settings:Awaited<ReturnType<typeof loadPreferences>>) {
    if (settings.revision !== preferenceRevision) return;
    if (settings.value) {
      autoHide.set(!settings.value.pinHeader);
      overviewSort.set(settings.value.overviewSort);
    } else if (!preferencesInitialized) autoHide.set(!settings.fallback);
    preferencesInitialized = true;
  }
  function clearHover() {
    clearTimeout(leaveTimer);
    leaveTimer = undefined;
    hoverTop.set(false);
  }
  function leaveTop() {
    if (!hoverTop() || leaveTimer !== undefined) return;
    leaveTimer = setTimeout(clearHover, motion.grace);
  }
  function trackPointer(e: MouseEvent) {
    if (!(viewportHeight > 0) || e.pressedButton != null) return;
    if (e.position.y < 0 || e.position.y >= viewportHeight / 4) {
      leaveTop();
      return;
    }
    clearTimeout(leaveTimer);
    leaveTimer = undefined;
    hoverTop.set(true);
  }
  function resetChrome() {
    clearHover();
    clearTimeout(savedTimer);
    showSaved.set(false);
    actionFocused.set(false);
    clearTimeout(feedbackTimer);
    feedback.set("");
    resetSearch();
    searchEditor = undefined;
    searchFocus = undefined;
    listSearch = undefined;
    mediaSpace = undefined;
    imageZoomed.set(false);
    readOnlyDismissed.set(false);
  }
  function arm(delay = 500) {
    clearTimeout(timer);
    const ticket = serial;
    timer = setTimeout(() => {
      if (ticket === serial && !item()) Application.quit();
    }, delay);
  }
  function releaseContent() {
    sourceWatch?.close();
    sourceWatch = undefined;
    sourceChange = reloadPosition = undefined;
    childHandoff = undefined;
    markdownOpening = undefined;
    readImagePosition = readMediaPosition = readPdfPosition = undefined;
    activateSessionParts();
    clearTimeout(timer);
    clearTimeout(updateTimer);
    cancelContentFrames();
    cancelAnimationFrame(resizeFrame);
    resizeFrame = undefined;
    openingPlacement = undefined;
    railBase = undefined;
    sidebar = 0;
    if (draft) clearTimeout(draft.timer);
    draft = undefined;
    sourceEditor = undefined;
    readOutlineOpen = undefined;
    readMarkdownLine = markdownLine = lastMarkdownEditorLine = undefined;
    editorBookmark = undefined;
    const oldTable = tableRevision;
    tableRevision = undefined;
    paintedRequest = "";
    navigationReady = "";
    navigation.clear();
    awaitingPresentation?.reveal.cancel();
    awaitingPresentation = undefined;
    needsKeyTarget = false;
    batch(() => {
      resetChrome();
      item.set(null);
      editorFocused.set(false);
      viewBody.set("");
      sourceMode.set(false);
      sourceEditorMounted.set(false);
      sourceReloading.set(false);
      plainMarkdown.set(false);
      chunk.set(undefined);
      chunkBusy.set(false);
      chunkChanged.set(false);
      railWidth.set(0);
      nestedArrowKeys.set(false);
      keepingDraft.set(false);
      conflictHasDraft.set(false);
      sourceUnavailable.set(false);
      sourceReloadFailed.set(false);
      saveStatus.set("editable");
      dismissing.set(false);
      zoom.set(100);
      pinned.set(false);
    });
    oldTable?.clear();
  }
  async function hide(action: DismissAction = "closed") {
    const active = item();
    const host = active?.fileActionHost;
    if (action !== "closed" && active && typeof host === "number" && Number.isInteger(host) && host > 0 && host < 0xffffffff &&
        process.env.FLASHPEEK_FOCUS_RELAY === "1" &&
        /^(windows|cli)\//.test(active.request.replace(/\\/g, "/").slice(requestPrefix.length))) {
      // Transfer the user's click/keystroke before hiding the only foreground window we own.
      const before = serial;
      try { await process.run("FlashPeekFocus.exe", [String(host)], {timeoutMs:350}); }
      catch { /* The action still works if Windows declines the focus transfer. */ }
      if (serial !== before || item() !== active) return;
    }
    const closing = ++serial;
    notifyRequestChange();
    clearTimeout(timer);
    const pending = queued, request = item()?.request, supersedes = item()?.supersedes;
    queued = undefined;
    win.hide();
    if (fullScreen()) win.setMode("normal");
    win.set({level:"normal"});
    releaseContent();
    if (pending) void mark(pending.request, "closed");
    await Promise.all([request && syncPin(request, false).then(() => mark(request, action)),
      supersedes && syncPin(supersedes, false).then(() => mark(supersedes, "closed"))]);
    if (!recycle && closing === serial) await standby.enter(() => closing === serial && !item() && !recycle,
      runnerBudget.shouldRecycleOnHide(), resident);
    if (closing === serial && !runnerBudget.shouldRecycleOnHide()) primeVisuals.schedule();
  }
  function setStatus(edit: Draft, status: SaveStatus) {
    edit.status = status;
    if (draft !== edit) return;
    clearTimeout(savedTimer);
    batch(() => {
      showSaved.set(status === "saved");
      saveStatus.set(status);
      if (status === "conflict") conflictHasDraft.set(hasUnsavedDraft(edit));
    });
    if (status === "saved") savedTimer = setTimeout(() => showSaved.set(false), 1600);
  }
  async function setSourceMode(source: boolean) {
    const f = item();
    const edit = draft;
    if (dismissing() || !f || !(f.visualSource?.kind === "svg" || delimiter(f) && f.body !== undefined ||
        isMarkdown(f) && f.editable) || sourceMode() === source) return;
    const sep = delimiter(f);
    if (!source && sep && !tableRevision?.(edit?.value ?? f.body ?? "")) {
      showFeedback(f.zh ? "表格格式无效，已保留源码视图" : "Invalid table format; staying in source view");
      return;
    }
    const change = ++modeChange;
    const markdown = !sep && f.visualSource?.kind !== "svg" && !f.textPaging && isMarkdown(f);
    const editor = sourceEditor;
    if (markdown) {
      try {
        let line: number | undefined;
        if (source) line = await readMarkdownLine?.();
        else if (editor) {
          const [visible,scroll] = await Promise.all([editor.visibleRange(),editorBookmark?.editor === editor ? editor.scrollOffset() : undefined]);
          const bookmark = editorBookmark;
          line = bookmark?.editor === editor && scroll && Math.abs(scroll.y - bookmark.offset) < 0.5
            ? bookmark.line : visible.start.line;
        }
        if (item() !== f || modeChange !== change || dismissing()) return;
        if (line !== undefined) markdownLine = line;
        if (!source) lastMarkdownEditorLine = line;
      } catch { /* Keep the last position if the native viewport is unavailable. */ }
      if (item() !== f || modeChange !== change || dismissing()) return;
    }
    if (searchOpen()) resetSearch();
    if (!source) {
      sourceEditor?.blur();
      batch(() => {
        if (edit) viewBody.set(edit.value);
        sourceMode.set(false);
        if (!edit || !edit.pending && edit.value === edit.saved) sourceEditorMounted.set(false);
      });
    } else {
      batch(() => {
        sourceEditorMounted.set(true);
        sourceMode.set(true);
      });
      afterContentFrame(() => {
        if (item() !== f || !sourceMode() || modeChange !== change) return;
        const target = sourceEditor;
        if (!target) return;
        target.focus();
        const line = markdownLine;
        if (markdown && line !== undefined && (target !== editor || lastMarkdownEditorLine !== line)) {
          const active = () => item() === f && sourceMode() && modeChange === change;
          void placeMarkdownEditor(target,line,active,true).then(async () => {
            const scroll = await target.scrollOffset();
            if (active()) editorBookmark = {editor:target,line,offset:scroll.y};
          }).catch(() => {});
        }
      });
    }
  }
  function toggleSourceMode() {
    void setSourceMode(!sourceMode());
  }
  function openFile() {
    const active = item();
    if (!active || !active.openable && active.locatable === false) return;
    void dismiss(active.openable || active.locatable === undefined ? "open" : "locate").catch(() => {});
  }
  function locateFile() {
    if (item()?.locatable) void dismiss("locate").catch(() => {});
  }
  async function copyDraft() {
    const edit = draft;
    if (!edit || edit.status !== "conflict") return;
    const zh = edit.item.zh;
    const result = await Clipboard.writeText(edit.value).catch(() => "failed");
    if (draft === edit) showFeedback(result === "failed" ? (zh ? "无法复制草稿" : "Couldn’t copy the draft")
      : (zh ? "草稿已复制" : "Draft copied"));
  }
  function reconsiderSource(f:Item, change?:SourceChange) {
    if (item() !== f || paintedRequest !== f.request || recycle) return;
    if (change) {
      sourceChange = change;
      batch(() => {
        sourceUnavailable.set(change.status === "unavailable");
        sourceReloadFailed.set(false);
      });
    }
    if (!sourceChange) return;
    const action = sourceRefreshAction(sourceChange,draft,sourceAttempt);
    if (action === "protect" && draft && draft.status !== "conflict") {
      clearTimeout(draft.timer);
      setStatus(draft,"conflict");
    } else if (action === "reload" && !replacing && !reading && !queued && !dismissing()) {
      const automatic = sourceAttempt = sourceChange.revision;
      void replace({from:f,reload:true,edit:draft,value:draft?.value,discard:false,decision:sourceDecision,automatic});
    }
  }
  function keepDraft() {
    if (draft?.status !== "conflict") return;
    sourceDecision++;
    keepingDraft.set(true);
    if (sourceEditor && win.state()?.focused) sourceEditor.focus();
    else rootView?.focus();
  }
  async function reloadFile() {
    const f = item(), edit = draft;
    if (!f || dismissing() || sourceReloading()) return;
    if (f.reloadable) {
      if (reading || replacing || queued || edit?.pending) {
        showFeedback(f.zh ? "正在处理当前预览，请稍后再试" : "Preview is busy. Try again in a moment.");
        return;
      }
      await replace({from:f,reload:true,edit,value:edit?.value,discard:hasUnsavedDraft(edit),decision:sourceDecision});
      return;
    }
    if (!edit || edit.status !== "conflict") return;
    const zh = edit.item.zh;
    // Older or non-participating hosts can still offer a safe way out.
    dismissing.set(true);
    try {
      const result = await AlertDialog.show({
        title:zh ? "重新打开以查看磁盘版本" : "Reopen to see the disk version",
        description:zh ? "当前入口不能在原窗口重新读取文件。可先复制草稿，或关闭并丢弃草稿，再从原入口重新打开。"
          : "This session can’t reload in place. Copy your draft first, or close and discard it, then reopen from the original entry point.",
        closeOnEscape:true,
        actions:[
          {id:"keep",label:zh ? "保留草稿" : "Keep draft",role:"cancel"},
          {id:"copy",label:zh ? "复制草稿" : "Copy draft"},
        {id:"close",label:edit.item.locatable ? (zh ? "丢弃并定位文件" : "Discard and locate file") :
          (zh ? "关闭并丢弃" : "Close and discard"),role:"destructive"},
        ],
      });
      if (draft !== edit) return;
      if (result.action === "copy") await copyDraft();
      else if (result.action === "close") await hide(edit.item.locatable ? "locate" : "closed");
    } finally { if (draft === edit) dismissing.set(false); }
  }
  function navigate(direction: Direction, fromButton = false) {
    const from = item();
    if (!from?.navigable?.[direction] || dismissing() || (!fromButton && (editing() || searchInputFocused()))) return;
    if (hasUnsavedDraft(draft)) {
      navigation.clear();
      showFeedback(from.zh ? "请先保存修改，再切换文件" : "Save your changes before switching files");
      return;
    }
    navigation.press(direction);
    drainNavigation();
  }
  function drainNavigation() {
    const from = item();
    if (!from || dismissing() || recycle || childHandoff === from) { navigation.clear(); return; }
    const direction = navigation.take(from.navigable,
      replacing || reading || !!queued || navigationReady !== from.request, hasUnsavedDraft(draft));
    if (direction) void replace({from, direction});
  }
  async function replace(change: Replacement) {
    const {from} = change;
    if (replacing || reading || queued || item() !== from || paintedRequest !== from.request) return;
    const reload = "reload" in change;
    const allowed = () => !dismissing() && (reload
      ? change.decision === sourceDecision &&
        (change.automatic === undefined || sourceChange?.revision === change.automatic) &&
        allowSourceReload(draft,change.edit,change.value,change.discard)
      : !hasUnsavedDraft(draft));
    if (!allowed()) return;
    replacing = true;
    if (reload) sourceReloading.set(change.automatic === undefined ? "manual" : "automatic");
    const ticket = serial;
    const current = () => ticket === serial && item() === from && !recycle;
    const revision = ++replacementRevision;
    let result: "unavailable" | "failed" | undefined;
    try {
      const reply = await requestOperation(from.request, reload ? "reload" : "navigate",
        reload ? {revision} : {revision, direction:change.direction},
        value => replacementReply(value, revision, reload ? undefined : from.explorerSelection?.count), current);
      if (typeof reply === "string") result = reply;
      else if (current()) {
        const request = requestPath(join(dirname(dirname(from.request)), reply.request, "request.previewreq"));
        if (!request || request === from.request) throw Error("Invalid replacement");
        await load(request, ticket, {from, allowed, reload, direction:reload ? undefined : change.direction, steps:reply.steps});
      }
    } catch { result = "failed"; }
    finally {
      replacing = false;
      if (reload) sourceReloading.set(false);
      // Mark failure or adopt the successor before trying the merged target.
      void Promise.resolve().then(drainNavigation);
    }
    if (!current()) return;
    if (reload) {
      if (allowed()) {
        batch(() => {
          if (result === "unavailable") sourceUnavailable.set(true);
          sourceReloadFailed.set(true);
        });
      }
      else if (change.automatic === sourceAttempt) sourceAttempt = 0;
      reconsiderSource(from);
      return;
    }
    if (allowed()) navigation.failed(change.direction);
    else navigation.clear();
    const zh = from.zh;
    showFeedback(!allowed() ? (zh ? "已保留未保存的修改" : "Unsaved changes kept") :
      result === "unavailable" ? (zh ? "该方向没有可预览的文件" : "No file to preview in that direction.") :
      (zh ? "无法切换文件" : "Couldn’t switch files"));
  }
  async function offerUpdate() {
    const active = item();
    if (!active || !update() || dismissing()) return;
    const zh = active.zh;
    dismissing.set(true);
    try {
      await AlertDialog.show({
        title:zh ? "新版本 v" + update() : "Version " + update() + " is available",
        description:zh ? "请从 FlashPeek 托盘菜单安装更新，或在安装目录运行 FlashPeekUpdater.exe --update。"
          : "Use the FlashPeek tray menu to install the update, or run FlashPeekUpdater.exe --update from the installation folder.",
        closeOnEscape:true,
        actions:[{id:"ok", label:zh ? "知道了" : "OK", role:"cancel"}],
      });
    } finally { dismissing.set(false); }
  }
  function schedule(edit: Draft) {
    clearTimeout(edit.timer);
    if (edit.item.saveMode !== "manual" && edit.status !== "conflict" && edit.value !== edit.saved)
      edit.timer = setTimeout(() => void save(edit), saveDelay);
  }
  function changed(f: Item, value: string) {
    if (item() === f) editorBookmark = undefined;
    const edit = draft;
    if (!edit || edit.item !== f || edit.value === value) return;
    edit.value = value;
    if (hasUnsavedDraft(edit)) navigation.clear();
    if (!edit.pending && edit.status !== "conflict")
      setStatus(edit, value === edit.saved ? "saved" : edit.item.saveMode === "manual" ? "dirty" : "saving");
    if (!edit.pending && !dismissing()) schedule(edit);
  }
  async function send(edit: Draft, body: string): Promise<SaveResult> {
    const revision = ++edit.revision;
    const dir = dirname(edit.item.request), result = join(dir, "save-result.json");
    const tmp = join(dir, "save.tmp");
    const changes = requestChanges(), current = () => draft === edit && edit.revision === revision;
    try {
      if (!current()) return "error";
      await writeFile(tmp, JSON.stringify({revision, body}));
      if (!current()) { await unlink(tmp).catch(() => {}); return "error"; }
      await rename(tmp, join(dir, "save.json"));
      const deadline = Date.now() + 5000;
      while (current() && Date.now() < deadline) {
        try {
          if (await optionalStat(result)) {
            const response = saveReply(await boundedJson(result, 256, current),revision);
            if (!current()) return "error";
            if (response !== null) return response;
          }
        } catch { /* Host has not yet published the reply. */ }
        await changes.wait(deadline);
      }
      return "error";
    } finally { changes.close(); }
  }
  function saveExplicit(edit: Draft): Promise<SaveResult> {
    if (!edit.pending || edit.item.saveMode !== "manual") return save(edit);
    if (edit.queuedSave) {
      edit.queuedSave.body = edit.value;
      return edit.queuedSave.task;
    }
    // Forward the latest explicit snapshot after success or a definite rejection.
    // A conflict or an unknown write outcome still requires a fresh user action.
    const queued: NonNullable<Draft["queuedSave"]> = {body:edit.value, task:edit.pending.then(result => {
      edit.queuedSave = undefined;
      return draft !== edit ? "error" : result === "conflict" || result === "error" ? result : save(edit, queued.body);
    })};
    edit.queuedSave = queued;
    return queued.task;
  }
  function save(edit: Draft, body = edit.value): Promise<SaveResult> {
    clearTimeout(edit.timer);
    if (edit.pending) return edit.pending;
    if (body === edit.saved) return Promise.resolve("saved");
    if (edit.status === "conflict") return Promise.resolve("conflict");
    if (body.length > textLimit) {
      setStatus(edit, "limit");
      return Promise.resolve("limit");
    }
    const ext = configExtension(edit.item.name, edit.item.ext);
    setStatus(edit, "saving");
    const submit = async (): Promise<SaveResult> => {
      if (ext === "json") {
        try { JSON.parse(body); } catch { return "invalid"; }
      } else if (ext) {
        const { validConfig } = await import("./config-syntax.mjs");
        if (!validConfig(ext, body)) return "invalid";
      }
      return draft === edit ? send(edit, body) : "error";
    };
    const task = submit().catch((): SaveResult => "error").then(status => {
      edit.pending = undefined;
      if (status === "saved") edit.saved = body;
      if (draft === edit && !sourceMode() && edit.value === edit.saved) sourceEditorMounted.set(false);
      const newer = edit.value !== body;
      setStatus(edit, status === "conflict" || !newer ? status : edit.value === edit.saved
        ? "saved" : edit.item.saveMode === "manual" ? "dirty" : "saving");
      if (!dismissing() && draft === edit && newer) schedule(edit);
      return status;
    });
    edit.pending = task;
    return task;
  }
  async function dismiss(action: DismissAction = "closed") {
    if (dismissing()) return;
    const active = item();
    navigation.clear();
    dismissing.set(true);
    try {
      const edit = draft;
      if (edit) {
        const manual = edit.item.saveMode === "manual";
        const pending = edit.queuedSave?.task ?? edit.pending;
        if (pending) await pending;
        while (edit.value !== edit.saved) {
          if (!manual && (await save(edit) === "saved" || edit.value === edit.saved)) continue;
          const zh = edit.item.zh;
          const result = await AlertDialog.show({
            title: zh ? "关闭并丢弃未保存的修改？" : "Discard unsaved changes?",
            description: saveLabel(edit.status, zh, manual),
            closeOnEscape: true,
            actions: [
              { id: "keep", label: zh ? "继续编辑" : "Keep editing", role: "cancel" },
              { id: "discard", label: zh ? "丢弃修改" : "Discard", role: "destructive" },
            ],
          });
          if (result.action !== "discard") return;
          break;
        }
      }
      if (action === "closed" && active && process.env.FLASHPEEK_NESTED === "1" &&
          process.env.FLASHPEEK_FOCUS_RELAY === "1" && win.state()?.focused) {
        try { await process.run("FlashPeekFocus.exe", ["--back"], {timeoutMs:350}); }
        catch { /* The parent may have closed or the user may have switched away. */ }
        if (item() !== active) return;
      }
      await hide(action);
    } finally {
      if (item() === active) dismissing.set(false);
    }
  }
  async function presentWithLauncher(f: Item) {
    const folder = dirname(f.request), offer = join(folder, "focus-offer");
    const current = () => item() === f && !dismissing();
    const live = async () => {
      if (!current()) return false;
      const [cancelled, request] = await Promise.all([requestCancelled(f.request), optionalStat(f.request)]);
      return current() && !cancelled && !!request?.isFile();
    };
    if (!current()) return false;
    if (win.state()?.visible && !win.state()?.minimized) return live();
    const changes = requestChanges(), visible = () => changes.close();
    try {
      const [pid, offered, active] = await Promise.all([runnerPid, optionalStat(offer), live()]);
      if (!active || !current()) return false;
      if (pid && offered?.isFile()) {
        visibleHandoff = visible;
        await writeFile(join(folder, "focus-ready"), pid);
        // The launcher shows the prepared window, then hands off focus.
        // A cancelled/old launcher can never leave a rendered preview hidden.
        const deadline = Date.now() + 240;
        let open = true;
        while (current() && !win.state()?.visible && Date.now() < deadline && open) {
          await changes.wait(deadline);
          if (win.state()?.visible) break;
          open = !!await optionalStat(offer);
        }
        if (!current()) return false;
        if (win.state()?.visible && !win.state()?.minimized) return true;
      } else {
        win.show();
        return true;
      }
    } catch { /* Present without taking focus if the handoff failed. */ }
    finally {
      if (visibleHandoff === visible) visibleHandoff = undefined;
      changes.close();
    }
    if (!await live().catch(() => false) || !current()) return false;
    if (!win.state()?.visible || win.state()?.minimized) win.show();
    return true;
  }
  // External ShowWindow can become visible before a filesystem hint arrives.
  // Wake the already-authorized handoff; visibility is not a paint receipt.
  effect(() => {
    if (win.state()?.visible) visibleHandoff?.();
  });
  function painted(f: Item) {
    if (item() !== f || paintedRequest === f.request) return;
    const request = paintedRequest = f.request;
    clearTimeout(updateTimer);
    if (Date.now() - updateCheckedAt >= 60_000) {
      // Not on the first paint or in the Markdown hydration callback.
      updateTimer = setTimeout(() => {
        if (item()?.request !== request) return;
        void pendingUpdate().then(value => {
          if (item() !== f || recycle) return;
          updateCheckedAt = Date.now();
          update.set(value);
        });
      }, 180);
    }
    return (async () => {
      const presentation = awaitingPresentation;
      if (presentation?.item === f) {
        const shown = await presentation.reveal.start();
        if (awaitingPresentation === presentation) awaitingPresentation = undefined;
        if (!shown) return;
      }
      if (item() !== f) return;
      if (win.state()?.focused) confirmKeyTarget();
      await publishReady(request, () => item() === f).catch(() => {});
      if (item() === f) {
        navigationReady = request;
        if (f.sourceChanges) sourceWatch = watchSourceChange(f.request, change => reconsiderSource(f,change));
        await syncPin(f.request, pinned());
      }
      if (f.supersedes) { await syncPin(f.supersedes, false); await mark(f.supersedes, "closed"); }
      drainNavigation();
    })();
  }
  function failed(f: Item) {
    if (item()?.request !== f.request) return;
    if (f.supersedes) {
      const notice: Item = {...f, image:undefined, notice:{kind:"failed", code:f.page === undefined ? "invalid-image" : "invalid-pdf"}};
      activateSessionParts();
      imageZoomed.set(false);
      if (awaitingPresentation?.item === f) {
        awaitingPresentation.reveal.cancel();
        awaitingPresentation = {item:notice, reveal:deferPreviewReveal(() => presentWithLauncher(notice))};
      }
      item.set(notice);
      if (!awaitingPresentation) afterContentFrame(() => painted(notice));
      return;
    }
    win.hide();
    win.set({level:"normal"});
    releaseContent();
    arm();
    void syncPin(f.request, false).then(() => mark(f.request, "failed"));
  }
  function receive(path: string, monitor?:string) {
    const request = requestPath(path);
    if (!request || request === lastRequest) return;
    void cancelPrime();
    primeVisuals.cancel();
    lastRequest = request;
    if (recycle) {
      void markRecycle(request);
      return;
    }
    if (queued) void mark(queued.request, "closed");
    navigation.clear();
    clearTimeout(timer);
    queued = {request, ticket:++serial, wake:standby.cancel(), monitor};
    notifyRequestChange(); // Don't leave an obsolete preparing read asleep on its fallback tick.
    if (!reading) void readLatest();
  }
  async function readLatest() {
    reading = true;
    try {
      while (queued) {
        const {request, ticket, wake, monitor} = queued;
        queued = undefined;
        if (ticket === serial) await load(request, ticket, undefined, monitor, wake);
        else void mark(request, "closed");
      }
    } finally {
      reading = false;
      drainNavigation();
    }
  }
  async function captureReloadPosition(): Promise<ReloadPosition> {
    const active = item(), edit = draft, before = edit?.value, editable = sourceEditor;
    const editor = searchOpen() ? searchEditor : editable;
    // A native edit can already be visible while its change event is queued.
    const pendingValue = edit && editable ? editable.value().catch(() => undefined) : undefined;
    const position:ReloadPosition = {editorFocused:editorFocused(),searchFocused:searchOpen() ? searchInputFocused() : undefined,
      image:readImagePosition?.(),media:readMediaPosition?.(),pdf:readPdfPosition?.(),
      outlineOpen:active && isMarkdown(active) && !isOfficeMarkdown(active) ? readOutlineOpen?.() ?? false : undefined};
    if (!sourceMode()) position.line = await readMarkdownLine?.().catch(() => undefined);
    if (editor && (sourceMode() || !readMarkdownLine || searchOpen())) {
      [position.scroll,position.selections] = await Promise.all([
        editor.scrollOffset().catch(() => undefined),editor.selections().catch(() => undefined),
      ]);
    }
    const nativeValue = await pendingValue;
    if (edit && draft === edit && item() === active && sourceEditor === editable &&
        edit.value === before && nativeValue !== undefined && nativeValue !== before) {
      changed(edit.item,nativeValue);
      reconsiderSource(edit.item);
    }
    return position;
  }
  async function navigationDraftIsCurrent(from:Item) {
    const edit = draft, editor = sourceEditor, before = edit?.value;
    if (!edit || !editor || hasUnsavedDraft(edit)) return !hasUnsavedDraft(edit);
    // A native edit might be visible before its change event reaches JS.
    const value = await editor.value().catch(() => undefined);
    if (item() !== from || draft !== edit || sourceEditor !== editor || value === undefined) return false;
    if (edit.value === before && value !== before) changed(from, value);
    return !hasUnsavedDraft(edit);
  }
  async function load(request: string, ticket: number,
      handoff?: {from:Item; allowed:() => boolean; reload:boolean; direction?:Direction; steps?:number},
      monitor?:string, wake?:Promise<void>): Promise<void> {
    const stale = () => {
      if (ticket === serial && !recycle && (!handoff || item() === handoff.from)) return false;
      if (handoff) void mark(request, "blocked");
      else if (recycle) void markRecycle(request);
      else void mark(request, "closed");
      return true;
    };
    // The next launcher can be on its way while this preparing request is
    // cancelled. Keep the hidden receiver available until the idle timer;
    // receive() clears it before handing off to the next request.
    const abandon = () => { if (!stale() && !item()) arm(); };
    try {
      let settings:Awaited<ReturnType<typeof loadPreferences>> | undefined;
      const preferences = loadPreferences().then(value => settings = value);
      const status = await waitForRequest(request, () => ticket === serial && !recycle);
      if (stale()) return;
      if (!status) { abandon(); return; }
      if (!status.isFile() || !status.size || status.size > 1024 * 1024) throw Error("Invalid request");
      // Read only after the type/size check. Idle marker cleanup may overlap
      // the bounded read, but must finish before this request takes ownership.
      let [payload] = await Promise.all([readFile(request, "utf8"), wake]);
      if (stale()) return;
      if (payload.length > 1024 * 1024) throw Error("Invalid request");
      const value = JSON.parse(payload);
      payload = "";
      const [next] = await Promise.all([previewPayload(value, request, handoff?.from.request, false,
        () => ticket === serial && !recycle, candidate => {
          const grid = candidate.body !== undefined && !candidate.textPaging && !!delimiter(candidate);
          const markdown = isMarkdown(candidate) && candidate.visualSource?.kind !== "svg" && !candidate.textPaging && !grid;
          if (grid || markdown || candidate.image || candidate.svgPreview || candidate.media ||
              candidate.overview || candidate.notebookContent) return prepareVisuals(candidate,markdown,grid);
        }), preferencesInitialized ? undefined : preferences]);
      if (stale()) return;
      if (handoff && !matchesExplorerReplacement(handoff.from.explorerSelection, next.explorerSelection, handoff.direction, handoff.steps))
        throw Error("Invalid Explorer replacement");
      const sep = next.body !== undefined && !next.textPaging ? delimiter(next) : undefined;
      const markdown = isMarkdown(next) && next.visualSource?.kind !== "svg" && !next.textPaging && !sep;
      const [stopped, present] = await Promise.all([requestCancelled(request), optionalStat(request)]);
      if (stopped || !present?.isFile()) { abandon(); return; }
      if (stale()) return;
      if (handoff?.reload && (next.name !== handoff.from.name || next.notice || next.overview?.kind === "folder" ||
          !handoff.from.sourceChanges && (next.body === undefined || next.truncated)))
        throw Error("Invalid reload payload");
      const inPlace = handoff?.reload === true;
      const position = inPlace ? await captureReloadPosition() : undefined;
      const cleanNavigation = !handoff?.direction || await navigationDraftIsCurrent(handoff.from);
      if (stale()) return;
      if (!cleanNavigation || (handoff ? !handoff.allowed() : dismissing() || hasUnsavedDraft(draft))) {
        if (!cleanNavigation) navigation.clear();
        void mark(request, "blocked");
        return;
      }
      const old = item();
      if (!handoff) navigation.clear();
      if (next.image && !runnerBudget.reserve(join(dirname(dirname(request)), next.image),
        next.imageWidth ?? next.width!, next.imageHeight ?? next.height!, next.page !== undefined ? "pdf-body" : "image")) {
        if (inPlace) { void mark(request, "blocked"); return; }
        recycle = request;
        // Let the old request's owner transfer the staged candidate before
        // seeing the close. An unsaved draft has already vetoed this branch.
        await markRecycle(request);
        await hide();
        Application.quit();
        return;
      }
      clearTimeout(timer);
      cancelContentFrames();
      const oldTable = tableRevision;
      if (inPlace) {
        cancelAnimationFrame(resizeFrame);
        resizeFrame = undefined;
      }
      sourceWatch?.close();
      sourceWatch = sourceChange = undefined;
      sourceAttempt = 0;
      reloadPosition = position;
      readImagePosition = readMediaPosition = readPdfPosition = undefined;
      if (next.media?.kind === "video") runnerBudget.account("media",request,next.media.width,next.media.height);
      next.notebookContent?.cells.forEach((cell,i) => cell.outputs.forEach((output,j) => {
        if (output.kind === "image") runnerBudget.account("image",request + ":cell:" + i + ":" + j,output.width,output.height);
      }));
      if (draft) clearTimeout(draft.timer);
      draft = next.editable
        ? {item:next, value:next.body!, saved:next.body!, revision:0, status:"editable"}
        : undefined;
      sourceEditor = undefined;
      readOutlineOpen = undefined;
      readMarkdownLine = lastMarkdownEditorLine = undefined;
      markdownLine = position?.line;
      editorBookmark = undefined;
      const state = win.state();
      const hint = !old ? monitor ?? (firstWindow ? monitorHint : undefined) : undefined;
      const screens = hint || !state?.display ? displays() : [];
      const preferred = hint ? launchMonitor(hint, screens) : undefined;
      const display = preferred?.display ?? state?.display ?? screens.find(screen => screen.primary) ?? screens[0];
      tableRevision = sep ? delimitedRevision(sep) : undefined;
      const initialTable = tableRevision?.(next.body!);
      const invalidTable = initialTable === null;
      const keepSource = inPlace && sourceMode() && (markdown && next.editable || !!sep || next.visualSource?.kind === "svg");
      const headerPinned = settings?.revision === preferenceRevision
        ? settings.value?.pinHeader ?? (!preferencesInitialized ? settings.fallback : !autoHide()) : !autoHide();
      const content = openingContent(next,headerPinned,initialTable);
      const work = preferred?.work ?? display?.visibleBounds;
      const screen = display?.bounds.size;
      const size = previewWindowSize(content,screen,work?.size);
      const factor = scale();
      markdownOpening = markdown && !isOfficeMarkdown(next) && !keepSource
        ? prepareMarkdownOpening(next.body!,size,position?.outlineOpen)
        : undefined;
      const previousRail = sidebar;
      sidebar = markdownOpening?.width ? (inPlace && previousRail || markdownOpening.width) : 0;
      const deferShow = !handoff && (!state?.visible || state.minimized);
      const cap = windowCap(screen,work?.size);
      const frameSize = sidebarSize(size,sidebar,cap);
      if (!inPlace) rootBase = size;
      railBase = sidebar ? (inPlace ? railBase : size) : undefined;
      if (!inPlace) windowBase = size;
      const frame = work && openingFrame({width:size.width + sidebar,height:size.height},
        old ? state?.bounds : undefined,work,minWindow,cap);
      const keepFullScreen = !!old && state?.mode === "fullScreen";
      openingSize = inPlace || keepFullScreen ? state?.bounds.size ?? openingSize : frame?.size ?? frameSize;
      openingReadingSize = markdownReadingSize(openingSize,sidebar * factor);
      // Prime a hidden surface, or switch away from/to a Markdown split,
      // before mounting the new content. Automatic rails never use resizeTo.
      const positionWindow = () => {
        if (keepFullScreen) return;
        const width = Math.min(openingSize.width,minWindow.width), height = Math.min(openingSize.height,minWindow.height);
        if (width !== appliedMinimum.width || height !== appliedMinimum.height) {
          appliedMinimum = {width,height};
          win.set({minSize:appliedMinimum});
        }
        cancelAnimationFrame(resizeFrame);
        resizeFrame = undefined;
        openingPlacement = frame && work ? {frame,work,previous:state?.bounds,cap} : undefined;
        if (frame) win.setBounds(frame);
        else {
          win.setBounds({size:frameSize});
          if (!old) win.center();
        }
      };
      const preposition = !old || !inPlace && (sidebar > 0 || previousRail > 0);
      if (preposition) positionWindow();
      activateSessionParts(request,next.sessionParts);
      awaitingPresentation?.reveal.cancel();
      awaitingPresentation = deferShow ? {item:next, reveal:deferPreviewReveal(() => presentWithLauncher(next),
        next.image || next.svgPreview || next.media?.cover ? 120 : undefined)} : undefined;
      const title = next.name + " — FlashPeek";
      // A hidden native layout callback may arrive as soon as the new body mounts.
      if (deferShow) win.set({title});
      batch(() => {
        primingShell.set(false);
        if (!inPlace) resetChrome();
        else {
          actionFocused.set(false);
          imageZoomed.set(false);
          mediaSpace = undefined;
          returnFocus = undefined;
          listSearch = undefined;
          searchCount.set({count:0,current:0});
          clearTimeout(savedTimer);
          showSaved.set(false);
          clearTimeout(feedbackTimer);
          feedback.set("");
        }
        searchEditor = undefined;
        keepingDraft.set(false);
        sourceUnavailable.set(false);
        sourceReloadFailed.set(false);
        if (settings) applyPreferences(settings);
        railWidth.set(sidebar);
        item.set(next);
        nestedArrowKeys.set(false);
        editorFocused.set(false);
        saveStatus.set("editable");
        sourceMode.set(invalidTable || keepSource);
        sourceEditorMounted.set(invalidTable || keepSource);
        plainMarkdown.set(false);
        chunk.set(next.textPaging);
        chunkBusy.set(false);
        chunkChanged.set(false);
        chunkRevision = 0;
        viewBody.set(next.body ?? "");
      });
      oldTable?.clear();
      // A slow settings read/write cannot hold a warm preview. External edits
      // still apply to this window, unless superseded by a local edit.
      if (!settings) void preferences.then(loaded => {
        if (item() === next) batch(() => applyPreferences(loaded));
      });
      if (!handoff && old && old.request !== request) {
        void syncPin(old.request, false).then(() => mark(old.request, "closed"));
        if (old.supersedes) void syncPin(old.supersedes, false).then(() => mark(old.supersedes!, "closed"));
      }
      if (!preposition && !inPlace) positionWindow();
      firstWindow = false;
      needsKeyTarget = !inPlace;
      if (!deferShow) win.set({title});
      if (!handoff && !deferShow && (!state?.visible || state.minimized)) win.show();
      // Editor-only surfaces have no image onLoad receipt. Keep the paint
      // frame and a fresh Editor per request (including undo/selection state).
      if (!deferShow && (!next.image && !markdown && !next.svgPreview && !next.media?.cover) &&
          next.body === undefined) {
        afterContentFrame(() => { if (item() === next) void painted(next); });
      }
    } catch {
      if (stale()) return;
      const [cancelled, missing] = await Promise.all([requestCancelled(request).catch(() => false),
        optionalStat(request).then(info => !info, () => false)]);
      if (cancelled || missing) { abandon(); return; }
      if (stale()) return;
      await mark(request, "failed");
      if (ticket === serial && !item()) arm();
    }
  }
  Application.on("openFiles", ({ paths }) => { if (paths[0]) void receive(paths[0]); });
  Application.on("secondInstance", ({ args }) => {
    const arg = args[0];
    if (arg === "--preview-files-changed") { notifyRequestChange(); return; }
    if (arg === "--preview-retire-idle") {
      // A native handoff never authorizes dismissal of a live document.
      if (resident && !item() && !draft && !reading && !queued && !recycle) {
        const ticket = serial;
        void standby.cancel().then(() => {
          if (ticket === serial && !item() && !reading && !queued && !draft) Application.quit();
        });
      }
      return;
    }
    if (arg === "--preview-resident" || arg === "--preview-release") {
      const next = standbyMs > 0 && arg === "--preview-resident";
      if (next === resident) return;
      resident = next;
      primeVisuals.cancel();
      if (!item() && !reading && !queued && !recycle) {
        clearTimeout(timer);
        const ticket = ++serial;
        void standby.cancel().then(() => standby.enter(() => ticket === serial && !item(), false, next)).then(() => {
          if (ticket === serial) primeVisuals.schedule();
        });
      }
      return;
    }
    if (!arg) return;
    if (!arg.startsWith(dismissArg)) {
      void receive(arg, args[1]);
      return;
    }
    const request = requestPath(arg.slice(dismissArg.length));
    if (!request || request !== item()?.request) return;
    if (args[1] === "--space") {
      if (mediaSpace) { mediaSpace(); return; }
      if (editing() || searchOpen() || actionFocused()) return;
    } else if (searchOpen()) { closeSearch(); return; }
    void dismiss().catch(() => {});
  });
  Application.on("quit", async () => {
    const request = item()?.request;
    primeVisuals.cancel();
    releaseContent();
    await Promise.all([standby.cancel(), cancelPrime(), preferenceWrite, ...recycleMarks.values(),
      request ? syncPin(request, false).then(() => mark(request, "closed")) : pinWrite]);
  });
  win.set({ closeOnPress: false, activate: false, minSize:appliedMinimum });
  win.on("closePress", () => { void dismiss().catch(() => {}); });
  function confirmKeyTarget() {
    if (needsKeyTarget && rootView && item()?.request === paintedRequest) {
      needsKeyTarget = false;
      rootView.focus();
    }
  }
  win.on("focusChange", ({focused}) => {
    if (focused) { confirmKeyTarget(); void sourceWatch?.check(); }
    else { ++focusDepartures; clearHover(); }
  });
  effect(() => {
    if (!item() || dismissing()) return;
    return keymap.bind("escape", () => { if (searchOpen()) closeSearch(); else if (childHandoff !== item()) void dismiss().catch(() => {}); },
      { when: "always", overFocused: true });
  });
  effect(() => {
    if (!item() || editing() || searchOpen() || dismissing()) return;
    return keymap.bind("backspace", () => { if (childHandoff !== item()) void dismiss().catch(() => {}); }, {when:"notEditing"});
  });
  effect(() => {
    if (!item() || editing() || dismissing() || actionFocused() || searchOpen()) return;
    return keymap.bind("space", () => {
      if (childHandoff === item()) return;
      if (mediaSpace) mediaSpace();
      else if (item() && !editing() && !actionFocused()) void dismiss().catch(() => {});
    },
      { when: "always", forFocus: true, overFocused: true });
  });
  keymap.bind("mod+s", () => { if (draft && !dismissing()) void saveExplicit(draft); }, { when: "always", overFocused: true });
  effect(() => {
    if (!item() || dismissing()) return;
    return keymap.bind({
      [shortcuts.edit.key]: toggleSourceMode,
      [shortcuts.file.key]: openFile,
      [shortcuts.autoHide.key]: toggleAutoHide,
      [shortcuts.pin.key]: togglePin,
      [shortcuts.fullScreen.key]: toggleFullScreen,
      "mod+plus": () => setZoom(1),
      "mod+shift+plus": () => setZoom(1),
      "mod+minus": () => setZoom(-1),
      "mod+0": () => setZoom(0),
    }, { when: "always", overFocused: true });
  });
  effect(() => {
    const f = item();
    if (!f || dismissing() || !(f.overview || f.body !== undefined)) return;
    return keymap.bind("mod+f", openSearch, {when:"always",overFocused:true});
  });
  effect(() => {
    const f = item();
    if (!f || dismissing()) return;
    const keys = navigationKeys(f.navigable, {editing:editing(), input:searchInputFocused(),
      slides:f.officeParts?.kind === "pptx" || extension(f) === "pptx" && !!f.officeSlides?.length || nestedArrowKeys(), video:f.media?.kind === "video", pdf:f.pageCount !== undefined || extension(f) === "pdf", zoomed:imageZoomed()});
    if (!Object.keys(keys).length) return;
    return keymap.bind(Object.fromEntries(Object.entries(keys).map(([key, direction]) =>
      [key, () => { if (key.startsWith("alt+") || !editorFocused()) navigate(direction); }])),
      {when:"notEditing", repeat:true});
  });
  if (!reading && (process.env.FLASHPEEK_RESIDENT === "prewarm" || primingShell())) {
    const ready = () => { void standby.enter(() => serial === 0 && !item(), false, resident).then(() => {
      if (serial === 0) primeVisuals.schedule();
    }); };
    if (primingShell()) {
      // A real hidden resize initializes the native text surface and its swap
      // chain (WM_SIZE); mounting an editor alone does not allocate that surface.
      win.setBounds({size:previewWindowSize({body:"",markdown:false,lineNumbers:false})});
      // Hidden windows do not reliably receive animation frames. Publish the
      // standby marker immediately after sizing; a real request can take over.
      ready();
      requestAnimationFrame(() => {
        if (!primeCurrent()) return;
        requestAnimationFrame(() => {
          if (!primeCurrent()) return;
          primeWrite = runnerPid.then(async pid => {
            if (!primeCurrent()) return;
            primeFile = primedMarker(requestRoot,pid);
            if (!primeFile) return;
            await primeFile.publish(primeCurrent);
            if (primeCurrent()) primingShell.set(false);
          }).catch(() => {});
        });
      });
    }
    else ready();
  }
  else if (!reading) arm();

  return <View ref={ref => { rootView = ref; }} focusable style={{width:"100%",height:"100%",flexDirection:"column",overflow:"hidden",backgroundColor:palette.canvas}}
    onKeyDown={event => {
      if (event.repeat || event.defaultPrevented || !event.modifiers.control || event.modifiers.alt || event.modifiers.platform) return;
      const direction = physicalZoomKey(event.code,event.key);
      if (direction !== undefined) setZoom(direction);
    }}
    onLayout={({bounds}) => { viewportHeight = bounds.size.height; }}
    onMouseMove={autoHide() ? trackPointer : undefined} onMouseLeave={autoHide() ? leaveTop : undefined}>
    {() => {
      const f = item() ?? (primingShell() ? emptyShell : null);
      if (!f) return null;
      const headerInset = () => autoHide() && !searchOpen() ? chrome.height : 0;
      const sidebarChanged = (width:number, restoring = false) => {
        if (item() !== f) return;
        if (!restoring) { setSidebar(width); return; }
        sidebar = width;
        const size = win.state()?.bounds.size;
        railBase = width && size ? {...size,width:Math.max(1,size.width - width)} : undefined;
        railWidth.set(width);
      };
      const ext = extension(f);
      const graph = f.graphviz?.summary;
      const sep = f.body !== undefined && !f.textPaging ? delimiter(f) : undefined;
      const svgMode = f.visualSource?.kind === "svg";
      const markdown = !svgMode && !sep && !f.textPaging && isMarkdown(f);
      const childKind = f.childWindow;
      let openingChild = false;
      const openChild = async (target:ChildTarget) => {
        const current = () => item() === f && !dismissing();
        if (openingChild || !current()) return;
        openingChild = true;
        childHandoff = f;
        const before = focusDepartures;
        // Retain scroll position, not the row's Space-to-click binding, on return.
        rootView?.focus();
        try {
          const pid = await (await import("./ui/child-window")).openChildWindow(f.request,target,current);
          if (pid && current() && process.env.FLASHPEEK_FOCUS_RELAY === "1" &&
              /^(windows|cli)\//.test(f.request.replace(/\\/g, "/").slice(requestPrefix.length))) {
            await process.run("FlashPeekFocus.exe", [before === focusDepartures ? "--enter" : "--link", String(pid)], {timeoutMs:350});
          }
        }
        catch { if (current()) showFeedback(f.zh ? "无法在新窗口预览此项" : "Couldn’t preview this item in a new window"); }
        finally { openingChild = false; if (childHandoff === f) childHandoff = undefined; }
      };
      const outline = markdown && !isOfficeMarkdown(f) ? signal<OutlineAction | null>(null) : undefined;
      const svg = f.svgPreview;
      const parsedTable = tableRevision;
      const grid = () => parsedTable?.(viewBody());
      const ordinaryEditor = () => !svgMode && !markdown && !grid();
      const textMode = () => ordinaryEditor() || sourceMode();
      const formattedSearch = () => !f.overview && searchOpen() && !textMode() && f.body !== undefined;
      const officeSearchBody = f.officeParts ? signal(f.body ?? "") : undefined;
      function plainSearchText() {
        const body = officeSearchBody ? officeSearchBody() : viewBody();
        let text = body;
        try {
          if (markdown && canParseMarkdownForSearch(body)) text = TextView.plainText(parseMarkdownTables(body,
            isOfficeMarkdown(f) ? {...markdownOptions,links:false,math:false} : markdownOptions)) || body;
        } catch { /* Keep the staged source searchable if formatting fails. */ }
        return text;
      }
      const plainSource = computed(() => f.body !== undefined && skipHighlighting(viewBody()));
      const highlight = () => (ext ? ext !== "txt" && ext !== "log" : /^(?:dockerfile|makefile)$/i.test(f.name)) && !plainSource();
      const paging = f.page !== undefined && (f.pageCount ?? 0) > 1;
      const restore = reloadPosition;
      let editorRestored = false;
      let restoreSearchFocus = restore?.searchFocused;
      const notice = () => {
        const status = saveStatus();
        if (f.editable && status === "conflict" || sourceUnavailable() || sourceReloadFailed() || sourceReloading() === "manual")
          return <SourceChangeNotice zh={f.zh} draft={f.editable === true && status === "conflict" && conflictHasDraft()}
            kept={keepingDraft()} unavailable={sourceUnavailable()} failed={sourceReloadFailed()} loading={!!sourceReloading()}
            onKeep={keepDraft}
            onReload={() => void reloadFile().catch(() => {})} onCopy={() => void copyDraft()} onActionFocus={actionFocused.set}/>;
        if (f.editable && (status !== "editable" && (status !== "saved" || showSaved()) ||
            status === "editable" && f.saveMode === "manual" && editing())) {
          const warning = status === "limit" || status === "invalid" || status === "error";
          return <PreviewNotice warning={warning} label={saveLabel(status, f.zh, f.saveMode === "manual")}/>;
        }
        const info = [
          f.readOnlyReason ? readOnlyLabel(f.readOnlyReason, f.zh, f.encoding) : null,
          f.poster === true ? (f.zh ? "视频封面" : "Video poster") : null,
          f.pageCount === undefined || paging ? null : f.pageCount === 1 ? "PDF" :
            (f.zh ? `PDF · 第 1/${f.pageCount} 页` : `PDF · Page 1 of ${f.pageCount}`),
          f.truncated && !f.textPaging && f.readOnlyReason !== "truncated" ? (f.zh ? (isOfficeMarkdown(f) ? "部分预览" : "仅预览开头") : "Partial preview") : null,
          (textMode() ? plainSource() : plainMarkdown()) ? (f.zh ? "纯文本" : "Plain text") : null,
          sep && !grid() ? (f.zh ? "无法显示表格，已显示源码" : "Table unavailable; showing source") : null,
        ].filter(Boolean).join(" · ");
        if (!info) return null;
        if (f.readOnlyReason) return !readOnlyDismissed() && !feedback() ?
          <PreviewNotice label={info} dismissLabel={f.zh ? "收起只读提示" : "Dismiss read-only notice"}
            onActionFocus={actionFocused.set} onDismiss={() => { actionFocused.set(false); readOnlyDismissed.set(true); }}/> : null;
        return <PreviewNotice label={info}/>;
      };
      function reportSearch({result}: {result: {count:number;current?:number | null}}) {
        if (item() === f && searchOpen()) search.report(result.count, result.current == null ? 0 : result.current + 1);
      }
      const textEditor = (searchOnly = false) => <View style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",paddingHorizontal:scaled(space.sm)}}>
        <Editor style={{flex:1,backgroundColor:palette.canvas}}
          fontSize={scaled(13)} lineHeight={scaled(20)}
          ref={ref => {
            if (item() !== f) return;
            if (!searchOnly) sourceEditor = ref;
            if (searchOnly || textMode()) searchEditor = ref;
          }}
          onFocus={() => { if (item() === f) editorFocused.set(true); }}
          onBlur={() => { if (item() === f) editorFocused.set(false); }}
          defaultValue={!searchOnly && f.editable ? draft?.value ?? f.body ?? "" : undefined}
          value={searchOnly ? plainSearchText() : f.editable ? undefined : viewBody()}
          language={!searchOnly && !graph && highlight() ? ext || f.name : undefined}
          highlighting={!searchOnly && !graph && highlight()}
          decorations={!searchOnly ? f.graphviz?.decorations : undefined}
          onChange={!searchOnly && f.editable ? event => {
            changed(f,event.value);
            if (draft?.status === "conflict") conflictHasDraft.set(hasUnsavedDraft(draft));
            reconsiderSource(f);
          } : undefined}
          onLayout={restore || !searchOnly ? ({bounds}) => {
            if (bounds.size.width <= 0 || bounds.size.height <= 0) return;
            if (!searchOnly && textMode()) void painted(f);
            if (!restore || editorRestored || searchOnly !== formattedSearch()) return;
            editorRestored = true;
            afterContentFrame(() => {
              if (item() !== f || searchOnly !== formattedSearch()) return;
              const ref = searchOnly ? searchEditor : sourceEditor;
              if (!ref) return;
              if (restore.editorFocused && win.state()?.focused) ref.focus();
              if (restore.selections?.length) ref.setSelections(restore.selections);
              if (restore.scroll) ref.setScrollOffset(restore.scroll);
            });
          } : undefined}
          search={searchOpen() && (searchOnly || textMode()) ? {query:searchQuery()} : null}
          onSearchChange={reportSearch}
          readOnly={searchOnly || !f.editable} autoClose={searchOnly || !f.editable}
          folding={!searchOnly && editorHasLineNumbers(ext)} indentGuides={!searchOnly && editorHasLineNumbers(ext)}
          activeLine={false} scrollBeyondLastLine={false}
          lineNumbers={!searchOnly && editorHasLineNumbers(ext)} softWrap/>
      </View>;
      const visual = () => f.image ? {
        src:pathToFileURL(join(dirname(dirname(f.request)), f.image)).href,
        width:f.width!,height:f.height!,pixelWidth:f.imageWidth ?? f.width!,pixelHeight:f.imageHeight ?? f.height!,
        animated:f.visualSource && f.visualSource.kind !== "svg"
          ? pathToFileURL(join(dirname(f.request), f.visualSource.asset)).href : undefined,
      } : svg;
      const imageView = () => <ImagePreview {...visual()!} zh={f.zh} keyboard={() => !searchOpen()}
        font={f.font} scale={scale()}
        initialPosition={restore?.image} onPosition={read => { if (item() === f) readImagePosition = read; }}
        onReady={() => painted(f)} onError={() => f.image ? failed(f) : painted(f)}
        onFeedback={showFeedback} onActionFocus={actionFocused.set} onZoomChange={imageZoomed.set}/>;
      const switchable = () => svgMode || !!sep && (Boolean(grid()) || Boolean(f.editable)) || markdown && Boolean(f.editable);
      return <View style={{width:"100%",height:"100%",flexDirection:"column",position:"relative"}}
        onLayout={({bounds}) => {
            if (bounds.size.width > 0 && bounds.size.height > 0 && (f.notice || f.notebookContent || f.sqlite || f.overview ||
                f.media && !f.media.cover || svgMode && !f.svgPreview ||
                !f.image && !f.svgPreview && !markdown && !textMode())) {
              void painted(f);
            }
          }}>
        <View style={{position:autoHide() ? "absolute" : "relative",top:0,left:0,width:"100%",
          height:chrome.height,flexShrink:0,zIndex:2,pointerEvents:"box-none"}}>
        <PreviewChrome name={f.name} size={f.overview?.kind === "folder" ? "" : sizeLabel(f.size)} zh={f.zh}
          image={Boolean(f.image || svgMode && !sourceMode() || f.media?.kind === "video")}
          openable={f.openable} locatable={f.locatable} folder={f.overview?.kind === "folder"} visible={chromeVisible()}
          autoHide={autoHide()} switchable={switchable()} source={sourceMode()}
          outline={outline && !sourceMode() && !formattedSearch() ? outline() : null}
          explorerSelection={f.explorerSelection} onNavigate={direction => { if (item() === f) navigate(direction, true); }}
          sourceLabel={svgMode || sep ? (f.zh ? "源码" : "Source") : undefined}
          pinned={pinned()} update={update()} onUpdate={() => void offerUpdate().catch(() => {})}
          onActionFocus={actionFocused.set} onPin={togglePin} onLocate={locateFile}
          onToggleAutoHide={toggleAutoHide} onToggleSource={toggleSourceMode}
          fullScreen={fullScreen()} onToggleFullScreen={toggleFullScreen}
          onFileAction={openFile} onClose={() => { void dismiss().catch(() => {}); }}/>
        </View>
        {searchOpen() ? <View style={{width:"100%",flexDirection:"column",paddingTop:autoHide() ? chrome.height : 0}}>
          <SearchBar zh={f.zh} query={searchQuery()} current={searchCount().current} count={searchCount().count}
            onQuery={value => { if (value !== searchQuery()) batch(() => {
              searchCount.set({count:0,current:0}); searchQuery.set(value);
            }); }}
            onMove={searchMove} onClose={closeSearch} onInputFocus={searchInputFocused.set}
            autoFocus={restoreSearchFocus ?? true}
            onFocusHandle={focus => {
              searchFocus = focus;
              if (!focus) restoreSearchFocus = undefined;
            }}/>
        </View> : null}
        <If when={chunk()}>{page => <View role="toolbar" onFocusIn={() => actionFocused.set(true)} onFocusOut={() => actionFocused.set(false)}
          style={{paddingTop:headerInset(),flexDirection:"row",flexWrap:"wrap",alignItems:"center",
            paddingHorizontal:space.lg,borderBottomWidth:1,borderColor:palette.line}}>
          <Text accessibilityLiveRegion="polite" style={{color:palette.fg,fontSize:scaled(type.chrome),flexGrow:1}}>
            {f.zh ? "字节 " : "Bytes "}{page().chunkStart.toLocaleString()}–{page().chunkEnd.toLocaleString()} / {page().totalBytes.toLocaleString()}
          </Text>
          <ChromeTextButton label={f.zh ? "头部" : "Head"} disabled={chunkBusy() || chunkChanged() || page().mode === "head"} onPress={() => void changeChunk("head")}/>
          <ChromeTextButton label={f.zh ? "上一段" : "Previous"} disabled={chunkBusy() || chunkChanged() || !page().hasPrevious} onPress={() => void changeChunk("prev")}/>
          <ChromeTextButton label={f.zh ? "下一段" : "Next"} disabled={chunkBusy() || chunkChanged() || !page().hasNext} onPress={() => void changeChunk("next")}/>
          <ChromeTextButton label={f.zh ? "尾部" : "Tail"} disabled={chunkBusy() || chunkChanged()} onPress={() => void changeChunk("tail")}/>
        </View>}</If>
        <View style={{flex:1,minWidth:0,minHeight:0,width:"100%",flexDirection:"column",overflow:"hidden"}}>
        {f.notice ? <PreviewStatus name={f.name} size={sizeLabel(f.size)} reason={noticeReason(f.notice, f.zh)} detail={f.noticeDetail}/> :
          f.notebookContent ? <NotebookPreview book={f.notebookContent} zh={f.zh} scale={scale()} headerInset={headerInset()}/> :
          f.sqlite ? <SqlitePreview content={f.sqlite} request={f.request} zh={f.zh} scale={scale()} headerInset={headerInset()}
            openingSize={openingSize} onActionFocus={actionFocused.set}/> :
          f.overview ? <OverviewPreview headerInset={headerInset()} railWidth={railWidth()} onSidebar={sidebarChanged}
            onEntry={entry => {
              if (item() !== f) return;
              if (entry?.image) runnerBudget.account("nested-media",entry.ext === "svg" ? f.request + ":" + entry.name :
                entry.image.src,entry.image.width,entry.image.height);
              if (entry?.nested) {
                const n = entry.nested, raster = n.media ?? n;
                if (n.page === undefined) runnerBudget.account("nested-media",n.request,
                  n.imageWidth ?? raster.width ?? 0,n.imageHeight ?? raster.height ?? 0);
              }
              nestedArrowKeys.set(entry?.nested?.media?.kind === "video" || entry?.ext === "pptx" && !!entry.nested?.officeSlides?.length);
              const display = win.state()?.display;
              const work = display?.visibleBounds.size;
              const screen = display?.bounds.size;
              const content = entry?.nested ? openingContent(entry.nested,true) : entry?.image ??
                (entry?.body !== undefined ? {body:entry.body,markdown:false,lineNumbers:false} : {notice:true as const});
              const toolbar = chrome.control + 1;
              const header = entry?.image ? chrome.height : 0;
              const extra = toolbar + header;
              const cap = windowCap(screen,work);
              const base = previewWindowSize(content,screen,{...cap,height:Math.max(1,cap.height - extra)});
              windowBase = entry ? {width:base.width,height:base.height + extra} : rootBase;
              setSidebar(0,true);
              return windowBase;
            }}
            overview={f.overview} zh={f.zh} request={f.request} folderPages={f.folderPages}
            onFolderEntry={childKind === "folder" && f.overview.kind === "folder" ?
              (index,name) => void openChild({index,name}) : undefined}
            archiveEntry={f.archiveEntry} archiveFormat={f.archiveFormat} archivePages={f.sessionParts?.kind === "archive"}
            search={search} searchOpen={searchOpen()}
            sort={overviewSort()} onSort={changeOverviewSort}
            scale={scale()} openingSize={openingSize}
            onSpace={toggle => { if (item() === f) mediaSpace = toggle; }}
            onActionFocus={actionFocused.set} onFeedback={showFeedback} onZoomChange={imageZoomed.set}/> :
          f.media ? <MediaPreview headerInset={headerInset()} media={f.media} name={f.name} size={f.size} zh={f.zh}
            request={f.request} frameEnabled={f.videoFrame} scale={scale()}
            initialPosition={restore?.media} onPosition={read => { if (item() === f) readMediaPosition = read; }}
            keyboard={() => !searchOpen()} onFeedback={showFeedback} onCoverReady={() => painted(f)}
            src={f.playbackPending ? undefined : pathToFileURL(join(dirname(f.request), f.media.asset)).href}
            playbackPending={f.playbackPending} onActionFocus={actionFocused.set}
            onSpace={toggle => { if (item() === f) mediaSpace = toggle; }}/> :
          f.page !== undefined ? <PdfPreview onSidebar={sidebarChanged} railWidth={railWidth()} headerInset={headerInset()} request={f.request} count={f.pageCount!}
            initialPosition={restore?.pdf} onPosition={read => { if (item() === f) readPdfPosition = read; }}
            textAvailable={!!(f.pdfText || f.pdfTextPage)} textByPage={f.pdfTextPage === true}
            first={{page:f.page!,image:f.image!,width:f.width!,height:f.height!,imageWidth:f.imageWidth,imageHeight:f.imageHeight}}
            zh={f.zh} onReady={() => painted(f)} onError={() => failed(f)} onActionFocus={actionFocused.set}
            onFeedback={showFeedback} scale={scale()}/> :
          f.image ? imageView() : <>
          {() => !sourceMode() && markdown ? <View accessibilityElementsHidden={formattedSearch()}
            style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",display:formattedSearch() ? "none" : "flex"}}>
            <MarkdownPreview onFileLink={childKind === "markdown" && !isOfficeMarkdown(f) ?
              href => void openChild({href}) : undefined} keyboard={() => ext === "pptx" && !searchOpen()} onSidebar={sidebarChanged} railWidth={railWidth()} headerInset={headerInset()} body={viewBody()} styles={markdownStyles()}
              takeOpening={() => {
                if (item() !== f) return;
                const opening = markdownOpening;
                markdownOpening = undefined;
                return opening;
              }}
              initialOutlineOpen={restore?.outlineOpen}
              onOutline={outline ? action => {
                if (item() === f) readOutlineOpen = action?.isOpen;
                outline.set(action);
              } : undefined}
              readingPosition={f.editable || f.sourceChanges && !isOfficeMarkdown(f) ? {line:markdownLine,register:(reader:MarkdownPositionReader) => {
                if (item() === f) readMarkdownLine = reader;
              }} : undefined}
              office={isOfficeMarkdown(f)} workbook={isOfficeMarkdown(f) && /\.xlsx?$/i.test(f.name)}
              worksheets={isOfficeMarkdown(f) && /\.xlsx?$/i.test(f.name) ? workbookIndex(f) : undefined}
              officeParts={f.officeParts} onOfficeBody={officeSearchBody?.set}
              openingSize={isOfficeMarkdown(f) ? openingSize : openingReadingSize} zh={f.zh} onActionFocus={actionFocused.set}
              request={f.request} officeImages={f.officeImages} officeSheets={f.officeSheets} officeSlides={f.officeSlides} scale={scale()}
              onReady={plain => {
                if (item() !== f || formattedSearch()) return;
                plainMarkdown.set(plain);
                return painted(f);
              }}/>
          </View> : null}
          {() => !sourceMode() && !formattedSearch() && svgMode ? svg ? imageView() :
            <PreviewStatus name={f.name} size={sizeLabel(f.size)}
              reason={f.zh ? "无法安全显示此 SVG，请查看源码。" : "This SVG can’t be rendered safely. View its source instead."}/> : null}
          {() => {
            if (sourceMode()) return null;
            const data = grid();
            return data ? <View accessibilityElementsHidden={formattedSearch()}
              style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",display:formattedSearch() ? "none" : "flex",
                paddingTop:headerInset() + space.xs,paddingHorizontal:space.sm}}>
              <PreviewGrid grid={{headers:data.headers,rowCount:data.rows.length,readRow:i => data.rows[i]}}
                label={f.zh ? "分隔文本表格" : "Delimited text table"} openingWidth={openingSize.width}
                openingHeight={openingSize.height - chrome.height} onActionFocus={actionFocused.set} scale={scale()}/>
            </View> : null;
          }}
          {() => (ordinaryEditor() || sourceEditorMounted()) && f.body !== undefined ?
            <View accessibilityElementsHidden={!textMode()}
              style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",display:textMode() ? "flex" : "none",paddingTop:searchOpen() || f.textPaging ? space.xs : headerInset() + space.xs}}>
            {graph ? <GraphvizSummary graph={graph} zh={f.zh} scale={scale()}/> : null}
            {primingShell() && f === emptyShell ? <Text style={{fontSize:13}}>Aa · 文件预览</Text> : textEditor()}
          </View> : null}
          {() => formattedSearch() ? textEditor(true) : null}
        </>}
        </View>
        {notice}
        {feedback() ? <PreviewNotice label={feedback()}/> : null}
      </View>;
    }}
  </View>;
}
mount(App);
