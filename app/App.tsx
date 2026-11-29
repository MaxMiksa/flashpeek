import { Image, View, batch, computed, effect, keymap, mount, signal } from "nsh";
import type { MouseEvent } from "nsh";
import { AlertDialog, Editor } from "nsh/base";
import type { EditorRef } from "nsh/base";
import { Application, currentWindow, displays } from "nsh/desktop";
import { lstat, readFile, rename, stat, unlink, writeFile } from "fs/promises";
import { dirname, join } from "path";
import process from "process";
import { pathToFileURL } from "url";
import { MarkdownPreview } from "./MarkdownPreview";
import { ImageBudget, skipHighlighting } from "./load-budget";
import { isOfficeMarkdown, isOverview, isPlayback, isRaster, validOfficeFields, whole, type Overview, type Playback } from "./preview-content";
import { minWindow, previewWindowSize } from "./preview-layout";
import { isNotice, isReadOnlyReason, noticeReason, readOnlyLabel, type Notice, type ReadOnlyReason } from "./preview-notice";
import { optionalStat, requestCancelled, waitForRequest } from "./request-files";
import { PreviewChrome, PreviewNotice, PreviewStatus } from "./ui/PreviewChrome";
import { MediaPreview } from "./ui/MediaPreview";
import { OverviewPreview } from "./ui/OverviewPreview";
import { PdfPreview } from "./ui/PdfPreview";
import { chrome, motion, palette, shortcuts, space, type } from "./ui/preview-theme";

type Item = {
  request: string; name: string; size: number; openable: boolean; zh: boolean;
  image?: string; width?: number; height?: number; body?: string; ext?: string; truncated?: boolean;
  bodyFormat?: "office-markdown";
  imageWidth?: number; imageHeight?: number; poster?: boolean; pageCount?: number; page?: number;
  pdfText?: true;
  overview?: Overview; media?: Playback;
  editable?: boolean; saveMode?: "manual"; notice?: Notice; readOnlyReason?: ReadOnlyReason;
};
type SaveStatus = "editable" | "dirty" | "saving" | "saved" | "conflict" | "limit" | "invalid" | "error";
type Draft = {
  item: Item; value: string; saved: string; revision: number; status: SaveStatus;
  timer?: ReturnType<typeof setTimeout>; pending?: Promise<boolean>;
};
const saveDelay = 450;
const textLimit = 160 * 1024;
const dismissArg = "--dismiss-preview=";
const validRequest = /^(?:(?:windows|cli)\/(?:v2\/(?:sessions\/)?)?)?[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}\/request\.previewreq$/;
const requestRoot = process.dataDir ? join(process.dataDir, "requests") : "";
const requestPrefix = requestRoot && requestRoot.replace(/\\/g, "/").toLowerCase() + "/";
const topBarPreference = process.dataDir ? join(process.dataDir, "top-bar.preference") : "";

function requestPath(input: string) {
  if (typeof input !== "string" || !requestPrefix) return null;
  const candidate = input.replace(/\\/g, "/");
  if (candidate.slice(0, requestPrefix.length).toLowerCase() !== requestPrefix) return null;
  const relative = candidate.slice(requestPrefix.length);
  if (!validRequest.test(relative)) return null;
  return join(requestRoot, ...relative.split("/"));
}

function mark(request: string, kind: "presented" | "ready" | "failed" | "open" | "closed" | "recycle" | "blocked",
    pid = "") {
  const dir = dirname(request);
  if (kind !== "ready" && kind !== "recycle") return writeFile(join(dir, kind), "").catch(() => {});
  const tmp = join(dir, kind + ".tmp");
  return writeFile(tmp, kind === "ready" ? "dismiss-v1" : pid)
    .then(() => rename(tmp, join(dir, kind))).catch(() => {});
}

async function readRunnerPid() {
  const launch = process.env.PREVIEW_LAUNCH ?? "";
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
  return typeof f.ext === "string" ? f.ext.toLowerCase() : "";
}

function isMarkdown(f: Item) {
  return f.body !== undefined && !f.notice && (isOfficeMarkdown(f) ||
    ["md", "markdown"].includes(extension(f)) || /\.(?:md|markdown)$/i.test(f.name));
}

function editorHasLineNumbers(ext: string) {
  return Boolean(ext && !["txt", "md", "markdown", "log"].includes(ext));
}

const markdownStyles = {
  root:{fontSize:type.body,lineHeight:24,color:palette.fg},
  heading1:{fontSize:type.h1,lineHeight:40},
  heading2:{fontSize:type.h2,lineHeight:32},
  heading3:{fontSize:type.h3,lineHeight:26},
  link:{color:palette.link},
  code:{backgroundColor:palette.inlineCode},
  codeBlock:{backgroundColor:palette.codeBlock,borderColor:palette.line},
};

async function readAutoHide() {
  if (!topBarPreference) return true;
  try {
    const stored = await stat(topBarPreference);
    return !stored.isFile() || stored.size !== 1 || (await readFile(topBarPreference, "utf8")) !== "0";
  } catch {
    return true;
  }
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
  const item = signal<Item | null>(null);
  const saveStatus = signal<SaveStatus>("editable");
  const markdownBody = signal("");
  const markdownSource = signal(false);
  const markdownEditorMounted = signal(false);
  const plainMarkdown = signal(false);
  const autoHide = signal(true);
  const hoverTop = signal(false);
  const actionFocused = signal(false);
  const showSaved = signal(false);
  const chromeVisible = computed(() => !autoHide() || hoverTop());
  const preferenceReady = readAutoHide().then(value => autoHide.set(value));
  let preferenceWrite = Promise.resolve();
  let leaveTimer: ReturnType<typeof setTimeout> | undefined;
  let savedTimer: ReturnType<typeof setTimeout> | undefined;
  let viewportHeight = 0;
  let openingSize = minWindow;
  const decoded = new ImageBudget();
  let serial = 0, lastRequest = "", timer: ReturnType<typeof setTimeout>;
  let queued: {request: string; ticket: number} | undefined;
  let reading = false;
  let recycle = "";
  const runnerPid = readRunnerPid();
  const recycleMarks = new Map<string, Promise<void>>();
  function markRecycle(request: string) {
    const sent = recycleMarks.get(request) ?? runnerPid.then(pid => mark(request, "recycle", pid));
    recycleMarks.set(request, sent);
    return sent;
  }
  let draft: Draft | undefined;
  let markdownEditor: EditorRef | undefined;
  const editorFocused = signal(false);
  const editing = () => markdownSource() || editorFocused();
  let paintedRequest = "";
  const dismissing = signal(false);
  function toggleAutoHide() {
    if (!item() || dismissing()) return;
    const enabled = !autoHide();
    batch(() => {
      autoHide.set(enabled);
      if (!enabled) clearHover();
    });
    if (!topBarPreference) return;
    const temp = topBarPreference + ".tmp";
    preferenceWrite = preferenceWrite.then(async () => {
      await writeFile(temp, enabled ? "1" : "0");
      await rename(temp, topBarPreference);
    }).catch(() => {});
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
  }
  function arm(delay = 500) {
    clearTimeout(timer);
    timer = setTimeout(() => Application.quit(), delay);
  }
  async function hide(open = false) {
    const closing = ++serial;
    clearTimeout(timer);
    if (queued) void mark(queued.request, "closed");
    queued = undefined;
    const request = item()?.request;
    if (draft) clearTimeout(draft.timer);
    draft = undefined;
    markdownEditor = undefined;
    win.hide();
    batch(() => {
      resetChrome();
      item.set(null);
      editorFocused.set(false);
      markdownBody.set("");
      markdownSource.set(false);
      markdownEditorMounted.set(false);
      plainMarkdown.set(false);
    });
    if (request) await mark(request, open ? "open" : "closed");
    if (!recycle && closing === serial) arm(0);
  }
  function setStatus(edit: Draft, status: SaveStatus) {
    edit.status = status;
    if (draft !== edit) return;
    clearTimeout(savedTimer);
    batch(() => {
      showSaved.set(status === "saved");
      saveStatus.set(status);
    });
    if (status === "saved") savedTimer = setTimeout(() => showSaved.set(false), 1600);
  }
  function setMarkdownSource(source: boolean) {
    const edit = draft;
    if (dismissing() || !edit || !isMarkdown(edit.item) || markdownSource() === source) return;
    if (!source) {
      markdownEditor?.blur();
      batch(() => {
        markdownBody.set(edit.value);
        markdownSource.set(false);
        if (!edit.pending && edit.value === edit.saved) markdownEditorMounted.set(false);
      });
    } else {
      batch(() => {
        markdownEditorMounted.set(true);
        markdownSource.set(true);
      });
      requestAnimationFrame(() => {
        if (draft === edit && markdownSource()) markdownEditor?.focus();
      });
    }
  }
  function toggleMarkdownSource() {
    setMarkdownSource(!markdownSource());
  }
  function openFile() {
    if (item()) void dismiss(true).catch(() => {});
  }
  function schedule(edit: Draft) {
    clearTimeout(edit.timer);
    if (edit.item.saveMode !== "manual" && edit.status !== "conflict" && edit.value !== edit.saved)
      edit.timer = setTimeout(() => void save(edit), saveDelay);
  }
  function changed(f: Item, value: string) {
    const edit = draft;
    if (!edit || edit.item !== f || edit.value === value) return;
    edit.value = value;
    if (!edit.pending && edit.status !== "conflict")
      setStatus(edit, value === edit.saved ? "saved" : edit.item.saveMode === "manual" ? "dirty" : "saving");
    if (!edit.pending && !dismissing()) schedule(edit);
  }
  async function send(edit: Draft, body: string): Promise<SaveStatus> {
    const revision = ++edit.revision;
    const dir = dirname(edit.item.request), result = join(dir, "save-result.json");
    const tmp = join(dir, "save.tmp");
    await writeFile(tmp, JSON.stringify({revision, body}));
    await rename(tmp, join(dir, "save.json"));
    for (let i = 0; i < 50 && draft === edit; i++) {
      await new Promise<void>(resolve => setTimeout(resolve, 100));
      try {
        const info = await stat(result);
        if (!info.isFile() || info.size > 256) return "error";
        const response = JSON.parse(await readFile(result, "utf8"));
        if (response.revision !== revision) continue;
        if (response.status === "saved" || response.status === "conflict" ||
            response.status === "limit" || response.status === "invalid")
          return response.status;
        return "error";
      } catch { /* Host has not yet published the reply. */ }
    }
    return "error";
  }
  function save(edit: Draft): Promise<boolean> {
    clearTimeout(edit.timer);
    if (edit.pending) return edit.pending;
    if (edit.value === edit.saved) return Promise.resolve(true);
    if (edit.status === "conflict") return Promise.resolve(false);
    const body = edit.value;
    if (body.length > textLimit) {
      setStatus(edit, "limit");
      return Promise.resolve(false);
    }
    // Shell requests are validated here before writing the payload. Other hosts own their validation.
    const relative = edit.item.request.replace(/\\/g, "/").slice(requestPrefix.length);
    setStatus(edit, "saving");
    const submit = async (): Promise<SaveStatus> => {
      if (relative.startsWith("windows/")) {
        const ext = extension(edit.item);
        if (ext === "json") {
          try { JSON.parse(body); } catch { return "invalid"; }
        } else if (ext === "jsonc" || ext === "yaml" || ext === "yml" || ext === "toml" || ext === "ini") {
          const { validConfig } = await import("./config-syntax.mjs");
          if (!validConfig(ext, body)) return "invalid";
        }
      }
      return draft === edit ? send(edit, body) : "error";
    };
    const task = submit().catch((): SaveStatus => "error").then(status => {
      edit.pending = undefined;
      if (status === "saved") edit.saved = body;
      if (draft === edit && !markdownSource() && edit.value === edit.saved) markdownEditorMounted.set(false);
      const newer = edit.value !== body;
      setStatus(edit, status === "conflict" || !newer ? status : edit.value === edit.saved
        ? "saved" : edit.item.saveMode === "manual" ? "dirty" : "saving");
      if (!dismissing() && draft === edit && newer) schedule(edit);
      return status === "saved";
    });
    edit.pending = task;
    return task;
  }
  async function dismiss(open = false) {
    if (dismissing()) return;
    dismissing.set(true);
    try {
      const edit = draft;
      if (edit) {
        const manual = edit.item.saveMode === "manual";
        if (edit.pending) await edit.pending;
        while (edit.value !== edit.saved) {
          if (!manual && (await save(edit) || edit.value === edit.saved)) continue;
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
      await hide(open);
    } finally {
      dismissing.set(false);
    }
  }
  function painted(f: Item) {
    if (item() !== f || paintedRequest === f.request) return;
    paintedRequest = f.request;
    // Activate only once rendered; a failed image should not steal focus from its host.
    void mark(f.request, "presented").then(() => { if (item() === f) return mark(f.request, "ready"); });
  }
  function failed(f: Item) {
    if (item()?.request !== f.request) return;
    batch(() => {
      resetChrome();
      item.set(null);
    });
    win.hide();
    arm();
    void mark(f.request, "failed");
  }
  function receive(path: string) {
    const request = requestPath(path);
    if (!request || request === lastRequest) return;
    lastRequest = request;
    if (recycle) {
      void markRecycle(request);
      return;
    }
    if (queued) void mark(queued.request, "closed");
    clearTimeout(timer);
    queued = {request, ticket:++serial};
    if (!reading) void readLatest();
  }
  async function readLatest() {
    reading = true;
    try {
      while (queued) {
        const {request, ticket} = queued;
        queued = undefined;
        await load(request, ticket);
      }
    } finally {
      reading = false;
    }
  }
  async function load(request: string, ticket: number) {
    const stale = () => {
      if (ticket === serial && !recycle) return false;
      if (recycle) void markRecycle(request);
      else void mark(request, "closed");
      return true;
    };
    const abandon = () => { if (!stale() && !item()) Application.quit(); };
    try {
      const status = await waitForRequest(request, () => ticket === serial && !recycle);
      if (stale()) return;
      if (!status) { abandon(); return; }
      if (!status.isFile() || !status.size || status.size > 1024 * 1024) throw Error("Invalid request");
      const payload = await readFile(request, "utf8");
      if (stale()) return;
      const data = JSON.parse(payload);
      const has = (key: string) => data[key] !== undefined;
      if (typeof data.name !== "string" || data.name.length > 255 ||
          !validOfficeFields(data) ||
          !Number.isSafeInteger(data.size) || data.size < 0 ||
          Number(has("notice")) + Number(has("image")) + Number(has("body")) + Number(has("overview")) + Number(has("media")) !== 1 ||
          (has("readOnlyReason") && (!isReadOnlyReason(data.readOnlyReason) || has("notice"))) ||
          (has("pageCount") && (!has("image") || data.poster === true || !whole(data.pageCount, 1, 0x7fffffff))) ||
          (has("page") && (!has("pageCount") || !whole(data.page, 1, data.pageCount))) ||
          (has("pdfText") && (data.pdfText !== true || !has("page"))) ||
          (has("notice") ? !isNotice(data.notice) : has("image") ? !isRaster(data) :
            has("overview") ? !isOverview(data.overview) : has("media") ? !isPlayback(data.media, data.size) :
              typeof data.body !== "string" || data.body.length > textLimit)) throw Error("Invalid request");
      await preferenceReady;
      const canEdit = !isOfficeMarkdown(data) && !has("readOnlyReason") && typeof data.body === "string" && !data.truncated;
      const manual = canEdit && data.saveMode === "manual";
      const next: Item = { ...data, request, saveMode: manual ? "manual" : undefined,
        editable: canEdit && (manual || data.editable === true) };
      if (next.image) {
        const info = await lstat(join(dirname(dirname(request)), next.image));
        if (!info.isFile() || info.size < 1 || info.size > 12 * 1024 * 1024) throw Error("Invalid staged image");
      }
      if (next.media) {
        const info = await lstat(join(dirname(request), next.media.asset));
        if (!info.isFile() || info.size !== next.size) throw Error("Invalid staged media");
      }
      const [stopped, present] = await Promise.all([requestCancelled(request), optionalStat(request)]);
      if (stopped || !present) { abandon(); return; }
      if (stale()) return;
      if (dismissing() || draft && (draft.pending || draft.value !== draft.saved)) {
        void mark(request, "blocked");
        return;
      }
      const old = item()?.request;
      if (next.image && !decoded.reserve(join(dirname(dirname(request)), next.image),
        next.imageWidth ?? next.width!, next.imageHeight ?? next.height!)) {
        recycle = request;
        await Promise.all([hide(), markRecycle(request)]);
        Application.quit();
        return;
      }
      clearTimeout(timer);
      if (draft) clearTimeout(draft.timer);
      draft = next.editable
        ? {item:next, value:next.body!, saved:next.body!, revision:0, status:"editable"}
        : undefined;
      markdownEditor = undefined;
      const state = win.state();
      const screens = displays();
      const display = state?.display ?? screens.find(screen => screen.primary) ?? screens[0];
      const content = next.notice ? {notice:true as const} : next.overview
        ? {panel:{width:630,height:Math.min(520, 160 + next.overview.entries.length * 32)}} : next.media
        ? {panel:next.media.kind === "audio" ? {width:460,height:300} : {width:Math.max(460, Math.min(800, next.media.width)),
          height:Math.max(300, Math.min(600, next.media.height + 110))}} : next.image
        ? {width:next.width!,height:next.height!,footer:next.page && next.pageCount! > 1 ? 44 : undefined} :
        {body:next.body!,markdown:isMarkdown(next),lineNumbers:editorHasLineNumbers(extension(next))};
      const size = previewWindowSize(content, display?.bounds.size, display?.visibleBounds.size);
      openingSize = size;
      batch(() => {
        resetChrome();
        item.set(next);
        editorFocused.set(false);
        saveStatus.set("editable");
        markdownSource.set(false);
        markdownEditorMounted.set(false);
        plainMarkdown.set(false);
        markdownBody.set(!next.image && isMarkdown(next) ? next.body ?? "" : "");
      });
      if (old && old !== request) void mark(old, "closed");
      win.set({ title: next.name + " — Preview",
        minSize:{width:Math.min(size.width, minWindow.width),height:Math.min(size.height, minWindow.height)} });
      win.setBounds({ size });
      win.center(display ? {display:display.id} : undefined);
      win.show();
      requestAnimationFrame(() => {
        if (item() !== next) return;
        if (!next.image && !isMarkdown(next)) painted(next);
      });
    } catch {
      if (stale()) return;
      if (await requestCancelled(request).catch(() => false) ||
          await optionalStat(request).then(info => !info, () => false)) { abandon(); return; }
      if (stale()) return;
      if (!item()) arm();
      void mark(request, "failed");
    }
  }
  Application.on("openFiles", ({ paths }) => { if (paths[0]) void receive(paths[0]); });
  Application.on("secondInstance", ({ args }) => {
    const arg = args[0];
    if (!arg) return;
    if (!arg.startsWith(dismissArg)) {
      void receive(arg);
      return;
    }
    const request = requestPath(arg.slice(dismissArg.length));
    if (!request || request !== item()?.request) return;
    if (args[1] !== "--space" || !editing()) void dismiss().catch(() => {});
  });
  Application.on("quit", async () => {
    const request = item()?.request;
    if (item()?.media) item.set(null); // Release the native player before the host removes the asset.
    await Promise.all([preferenceWrite, ...recycleMarks.values(), request ? mark(request, "closed") : undefined]);
  });
  win.set({ closeOnPress: false, activate: false, minSize:minWindow });
  win.on("closePress", () => { void dismiss().catch(() => {}); });
  win.on("focusChange", ({focused}) => { if (!focused) clearHover(); });
  effect(() => {
    if (!item() || dismissing()) return;
    return keymap.bind("escape", () => { void dismiss().catch(() => {}); },
      { when: "always", overFocused: true });
  });
  effect(() => {
    if (!item() || editing() || dismissing() || actionFocused()) return;
    return keymap.bind("space", () => { if (item() && !editing() && !actionFocused())
      void dismiss().catch(() => {}); },
      { when: "always", forFocus: true, overFocused: true });
  });
  keymap.bind("mod+s", () => { if (draft && !dismissing()) void save(draft); }, { when: "always", overFocused: true });
  effect(() => {
    if (!item() || dismissing()) return;
    return keymap.bind({
      [shortcuts.edit.key]: toggleMarkdownSource,
      [shortcuts.file.key]: openFile,
      [shortcuts.autoHide.key]: toggleAutoHide,
    }, { when: "always", overFocused: true });
  });
  if (!reading) arm();

  return <View style={{flex:1,overflow:"hidden",backgroundColor:palette.canvas}}
    onLayout={({bounds}) => { viewportHeight = bounds.size.height; }}
    onMouseMove={autoHide() ? trackPointer : undefined} onMouseLeave={autoHide() ? leaveTop : undefined}>
    {() => {
      const f = item();
      if (!f) return null;
      const ext = extension(f);
      const markdown = isMarkdown(f);
      let needsPlainSource: boolean | undefined;
      const plainSource = () => needsPlainSource ??= f.body !== undefined && skipHighlighting(f.body);
      const paging = f.page !== undefined && (f.pageCount ?? 0) > 1;
      const notice = () => {
        const status = saveStatus();
        if (f.editable && (status !== "editable" && (status !== "saved" || showSaved()) ||
            status === "editable" && f.saveMode === "manual" && editing())) {
          const warning = status === "conflict" || status === "limit" || status === "invalid" || status === "error";
          return <PreviewNotice warning={warning} label={saveLabel(status, f.zh, f.saveMode === "manual")}/>;
        }
        const info = [
          f.readOnlyReason ? readOnlyLabel(f.readOnlyReason, f.zh) : null,
          f.poster === true ? (f.zh ? "视频封面" : "Video poster") : null,
          f.pageCount === undefined || paging ? null : f.pageCount === 1 ? "PDF" :
            (f.zh ? `PDF · 第 1/${f.pageCount} 页` : `PDF · Page 1 of ${f.pageCount}`),
          f.truncated ? (f.zh ? (isOfficeMarkdown(f) ? "部分预览" : "仅预览开头") : "Partial preview") : null,
          (!markdown || markdownSource() ? plainSource() : plainMarkdown()) ? (f.zh ? "纯文本" : "Plain text") : null,
        ].filter(Boolean).join(" · ");
        return info ? <PreviewNotice label={info} docked={Boolean(f.readOnlyReason)}/> : null;
      };
      const textEditor = () => <View style={{flex:1,minHeight:0,paddingTop:chrome.height + space.xs,
        paddingHorizontal:space.sm}}>
        <Editor style={{flex:1,backgroundColor:palette.canvas}}
        ref={markdown ? ref => { if (item() === f) markdownEditor = ref; } : undefined}
        onFocus={f.editable && !markdown ? () => { if (item() === f) editorFocused.set(true); } : undefined}
        onBlur={f.editable && !markdown ? () => { if (item() === f) editorFocused.set(false); } : undefined}
        defaultValue={f.editable ? draft?.value ?? f.body ?? "" : undefined}
        value={f.editable ? undefined : f.body ?? ""} language={plainSource() ? undefined : ext || f.name}
        onChange={f.editable ? event => changed(f, event.value) : undefined}
        readOnly={!f.editable} autoClose={!f.editable} activeLine={false} scrollBeyondLastLine={false}
        lineNumbers={editorHasLineNumbers(ext)} softWrap/>
      </View>;
      return <View style={{flex:1,minHeight:0}}>
        <PreviewChrome name={f.name} size={f.overview?.kind === "folder" ? "" : sizeLabel(f.size)} zh={f.zh} image={Boolean(f.image)}
          openable={f.openable} folder={f.overview?.kind === "folder"} visible={chromeVisible()}
          autoHide={autoHide()} markdownEditable={markdown && Boolean(f.editable)} source={markdownSource()}
          onActionFocus={actionFocused.set}
          onToggleAutoHide={toggleAutoHide} onToggleSource={toggleMarkdownSource}
          onFileAction={openFile} onClose={() => { void dismiss().catch(() => {}); }}/>
        {f.notice ? <PreviewStatus name={f.name} size={sizeLabel(f.size)} reason={noticeReason(f.notice, f.zh)}/> :
          f.overview ? <OverviewPreview overview={f.overview} zh={f.zh}/> :
          f.media ? <MediaPreview media={f.media} name={f.name} size={f.size} zh={f.zh}
            src={pathToFileURL(join(dirname(f.request), f.media.asset)).href} onActionFocus={actionFocused.set}/> :
          f.page !== undefined ? <PdfPreview request={f.request} count={f.pageCount!} textAvailable={f.pdfText === true}
            first={{page:f.page!,image:f.image!,width:f.width!,height:f.height!,imageWidth:f.imageWidth,imageHeight:f.imageHeight}}
            zh={f.zh} onReady={() => painted(f)} onError={() => failed(f)} onActionFocus={actionFocused.set}/> :
          f.image ? <View style={{flex:1,minHeight:0,backgroundColor:palette.imageCanvas}}>
          <Image src={pathToFileURL(join(dirname(dirname(f.request)),f.image)).href}
            style={{width:"100%",height:"100%",objectFit:"contain"}}
            onLoad={() => painted(f)} onError={() => failed(f)}/>
        </View> : markdown ? <>
          {() => !markdownSource() ? <MarkdownPreview body={markdownBody()} styles={markdownStyles}
            office={isOfficeMarkdown(f)} workbook={isOfficeMarkdown(f) && /\.xlsx$/i.test(f.name)}
            openingSize={openingSize} zh={f.zh} onActionFocus={actionFocused.set}
            onReady={plain => { if (item() === f) plainMarkdown.set(plain); painted(f); }}/> : null}
          {() => markdownEditorMounted() ? <View accessibilityElementsHidden={!markdownSource()}
            style={{flex:1,display:markdownSource() ? "flex" : "none"}}>
            {textEditor()}
          </View> : null}
        </> : textEditor()}
        {!f.notice && notice}
      </View>;
    }}
  </View>;
}
mount(App);
