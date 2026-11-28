import { Image, Text, View, batch, effect, keymap, mount, signal } from "nsh";
import { AlertDialog, Button, Editor, Tab, Tabs } from "nsh/base";
import type { EditorRef } from "nsh/base";
import { Application, currentWindow } from "nsh/desktop";
import { readFile, rename, stat, writeFile } from "fs/promises";
import { dirname, join } from "path";
import process from "process";
import { pathToFileURL } from "url";
import { MarkdownPreview } from "./MarkdownPreview";
import { validConfig } from "./config-syntax.mjs";
import { ImageBudget, skipHighlighting, validPixels } from "./load-budget";

type Item = {
  request: string; name: string; size: number; openable: boolean; zh: boolean;
  image?: string; width?: number; height?: number; body?: string; ext?: string; truncated?: boolean;
  imageWidth?: number; imageHeight?: number; poster?: boolean;
  editable?: boolean; saveMode?: "manual";
};
type SaveStatus = "editable" | "dirty" | "saving" | "saved" | "conflict" | "limit" | "invalid" | "error";
type Draft = {
  item: Item; value: string; saved: string; revision: number; status: SaveStatus;
  timer?: ReturnType<typeof setTimeout>; pending?: Promise<boolean>;
};
const saveDelay = 450;
const textLimit = 160 * 1024;
const idleMs = 5000;
const dismissArg = "--dismiss-preview=";
const validRequest = /^(?:windows\/)?[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}\/request\.bcpreview$/;
const validImage = /^image-[0-9a-f]{64}\.(?:jpg|png)$/;
const requestRoot = process.dataDir ? join(process.dataDir, "requests") : "";
const requestPrefix = requestRoot && requestRoot.replace(/\\/g, "/").toLowerCase() + "/";
const palette = {
  toolbar: "#191c21", canvas: "#101216", line: "#373d45",
  fg: "#f3f4f6", secondary: "#bac1ca", accent: "#245e59", link: "#83d5cc",
  inlineCode: "#252a31", codeBlock: "#1b1f25",
};
const icons = {
  image: '<rect x="3" y="3" width="18" height="18" rx="3"/><circle cx="9" cy="9" r="1.5"/><path d="m3 17 5-4 4 3 4-5 5 5"/>',
  "file-text": '<path d="M6 3h8l4 4v14H6zM14 3v5h4M9 12h6m-6 4h6"/>',
  "external-link": '<path d="M14 4h6v6m0-6-9 9m0-8H4v15h15v-7"/>',
};
function Icon(props: { name: keyof typeof icons; size: number }) {
  const uri = (name: keyof typeof icons) => "data:image/svg+xml," + encodeURIComponent(
    `<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="${palette.fg}" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">${icons[name]}</svg>`);
  return <Image src={uri(props.name)} style={{width:props.size,height:props.size}}/>;
}

function requestPath(input: string) {
  if (typeof input !== "string" || !requestPrefix) return null;
  const candidate = input.replace(/\\/g, "/");
  if (candidate.slice(0, requestPrefix.length).toLowerCase() !== requestPrefix) return null;
  const relative = candidate.slice(requestPrefix.length);
  if (!validRequest.test(relative)) return null;
  return join(requestRoot, ...relative.split("/"));
}

function mark(request: string, kind: "presented" | "ready" | "failed" | "open" | "closed" | "recycle" | "blocked") {
  const dir = dirname(request);
  if (kind !== "ready") return writeFile(join(dir, kind), "").catch(() => {});
  const tmp = join(dir, "ready.tmp");
  return writeFile(tmp, "dismiss-v1").then(() => rename(tmp, join(dir, kind))).catch(() => {});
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
  return ["md", "markdown"].includes(extension(f)) || /\.(?:md|markdown)$/i.test(f.name);
}

const markdownStyles = {
  root:{fontSize:15,lineHeight:23,color:palette.fg},
  heading1:{fontSize:32,lineHeight:40},
  heading2:{fontSize:24,lineHeight:32},
  heading3:{fontSize:19,lineHeight:26},
  link:{color:palette.link},
  code:{backgroundColor:palette.inlineCode},
  codeBlock:{backgroundColor:palette.codeBlock,borderColor:palette.line},
};

function MarkdownModeSwitch(props: { zh: boolean; source: boolean; onChange: (source: boolean) => void }) {
  const segment = (source: boolean, label: string) => <Tab selected={props.source === source}
    onPress={() => props.onChange(source)}
    style={{width:64,height:26,borderRadius:5,alignItems:"center",justifyContent:"center"}}
    hoverStyle={{backgroundColor:"#2a3038"}} selectedStyle={{backgroundColor:"#3a434d"}}>
    <Text style={{fontSize:13,fontWeight:"500",color:props.source === source ? palette.fg : palette.secondary}}>{label}</Text>
  </Tab>;
  return <Tabs orientation="horizontal" accessibilityLabel={props.zh ? "Markdown 显示模式" : "Markdown view mode"}
    style={{height:34,flexDirection:"row",alignItems:"center",paddingHorizontal:3,gap:2,
      borderRadius:7,borderWidth:1,borderColor:palette.line,backgroundColor:palette.canvas}}>
    {segment(false, props.zh ? "预览" : "Preview")}
    {segment(true, props.zh ? "编辑" : "Edit")}
  </Tabs>;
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
  const decoded = new ImageBudget();
  let serial = 0, lastRequest = "", timer: ReturnType<typeof setTimeout>;
  let queued: {request: string; ticket: number} | undefined;
  let reading = false;
  let recycle = "";
  let draft: Draft | undefined;
  let markdownEditor: EditorRef | undefined;
  const editorFocused = signal(false);
  const editing = () => markdownSource() || editorFocused();
  let paintedRequest = "";
  const dismissing = signal(false);
  function arm() {
    clearTimeout(timer);
    timer = setTimeout(() => Application.quit(), idleMs);
  }
  function hide(open = false) {
    ++serial;
    if (queued) void mark(queued.request, "closed");
    queued = undefined;
    const request = item()?.request;
    if (draft) clearTimeout(draft.timer);
    draft = undefined;
    markdownEditor = undefined;
    win.hide();
    batch(() => {
      item.set(null);
      editorFocused.set(false);
      markdownBody.set("");
      markdownSource.set(false);
      markdownEditorMounted.set(false);
      plainMarkdown.set(false);
    });
    arm();
    if (request) void mark(request, open ? "open" : "closed");
  }
  function setStatus(edit: Draft, status: SaveStatus) {
    edit.status = status;
    if (draft === edit) saveStatus.set(status);
  }
  function setMarkdownSource(source: boolean) {
    const edit = draft;
    if (dismissing() || !edit || !isMarkdown(edit.item) || markdownSource() === source) return;
    if (!source) {
      markdownEditor?.blur();
      batch(() => {
        markdownBody.set(edit.value);
        markdownSource.set(false);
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
    if (relative.startsWith("windows/") && !validConfig(extension(edit.item), body)) {
      setStatus(edit, "invalid");
      return Promise.resolve(false);
    }
    setStatus(edit, "saving");
    const task = send(edit, body).catch((): SaveStatus => "error").then(status => {
      edit.pending = undefined;
      if (status === "saved") edit.saved = body;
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
      hide(open);
    } finally {
      dismissing.set(false);
    }
  }
  function painted(f: Item) {
    if (item() !== f || paintedRequest === f.request) return;
    paintedRequest = f.request;
    void mark(f.request, "ready");
  }
  function failed(f: Item) {
    if (item()?.request !== f.request) return;
    item.set(null);
    win.hide();
    arm();
    void mark(f.request, "failed");
  }
  function receive(path: string) {
    const request = requestPath(path);
    if (!request || request === lastRequest) return;
    lastRequest = request;
    if (recycle) {
      void mark(request, "recycle");
      return;
    }
    if (queued) void mark(queued.request, "closed");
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
      void mark(request, recycle ? "recycle" : "closed");
      return true;
    };
    try {
      const status = await stat(request);
      if (stale()) return;
      if (!status.isFile() || status.size > 1024 * 1024) throw Error("Invalid request");
      const payload = await readFile(request, "utf8");
      if (stale()) return;
      const data = JSON.parse(payload);
      if (typeof data.name !== "string" || data.name.length > 255 ||
          !Number.isSafeInteger(data.size) || data.size < 0 ||
          (data.image !== undefined ? typeof data.image !== "string" || !validImage.test(data.image) ||
            !validPixels(data.width, data.height) ||
            ((data.imageWidth !== undefined || data.imageHeight !== undefined) &&
              (!validPixels(data.imageWidth, data.imageHeight) || data.imageWidth > data.width || data.imageHeight > data.height)) :
            typeof data.body !== "string" || data.body.length > textLimit)) throw Error("Invalid request");
      if (dismissing() || draft && (draft.pending || draft.value !== draft.saved)) {
        void mark(request, "blocked");
        return;
      }
      const manual = data.saveMode === "manual";
      const next: Item = { ...data, request, saveMode: manual ? "manual" : undefined,
        editable: (manual || data.editable === true) && !data.image && !data.truncated };
      const old = item()?.request;
      if (next.image && !decoded.reserve(join(dirname(dirname(request)), next.image),
        next.imageWidth ?? next.width!, next.imageHeight ?? next.height!)) {
        recycle = request;
        hide();
        Application.quit();
        return;
      }
      clearTimeout(timer);
      if (draft) clearTimeout(draft.timer);
      draft = next.editable
        ? {item:next, value:next.body!, saved:next.body!, revision:0, status:"editable"}
        : undefined;
      markdownEditor = undefined;
      batch(() => {
        item.set(next);
        editorFocused.set(false);
        saveStatus.set("editable");
        markdownSource.set(false);
        markdownEditorMounted.set(false);
        plainMarkdown.set(false);
        markdownBody.set(!next.image && isMarkdown(next) ? next.body ?? "" : "");
      });
      if (old && old !== request) void mark(old, "closed");
      win.set({ title: next.name + " — Better Codex Preview" });
      win.center();
      win.show();
      requestAnimationFrame(() => {
        if (item() !== next) return;
        // The shared native launcher owns the foreground handoff for this request.
        void mark(request, "presented");
        if (!next.image && !isMarkdown(next)) painted(next);
      });
    } catch {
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
    if (request && request === item()?.request && (args[1] !== "--space" || !editing())) {
      void dismiss().catch(() => {});
    }
  });
  Application.on("quit", () => {
    if (recycle) return mark(recycle, "recycle");
    const request = item()?.request;
    if (request) return mark(request, "closed");
  });
  win.set({ closeOnPress: false, activate: false });
  win.on("closePress", () => { void dismiss().catch(() => {}); });
  effect(() => {
    if (!item() || dismissing()) return;
    return keymap.bind("escape", () => { void dismiss().catch(() => {}); },
      { when: "always", overFocused: true });
  });
  effect(() => {
    if (!item() || editing() || dismissing()) return;
    // Read-only editors and focused buttons are still in preview mode.
    return keymap.bind("space", () => { if (item() && !editing()) void dismiss().catch(() => {}); },
      { when: "always", forFocus: true, overFocused: true });
  });
  keymap.bind("mod+s", () => { if (draft && !dismissing()) void save(draft); }, { when: "always", overFocused: true });
  keymap.bind("mod+e", () => setMarkdownSource(!markdownSource()), { when: "always", overFocused: true });
  arm();

  return <View style={{flex:1,backgroundColor:palette.canvas}}>
    {() => {
      const f = item();
      if (!f) return null;
      const ext = extension(f);
      const markdown = isMarkdown(f);
      const plainSource = !f.image && skipHighlighting(f.body ?? "");
      const place = f.openable ? (f.zh ? "打开" : "Open") : (f.zh ? "定位" : "Show file");
      const metadata = () => [
        f.image ? `${f.width} × ${f.height}` : ext.toUpperCase(),
        sizeLabel(f.size),
        f.poster === true ? (f.zh ? "视频封面" : "Video poster") : null,
        f.truncated ? (f.zh ? "仅预览开头" : "Partial preview") : null,
        (!markdown ? plainSource : markdownSource() ? plainSource : plainMarkdown()) ?
          (f.zh ? "纯文本" : "Plain text") : null,
        f.editable && (!markdown || markdownSource() || saveStatus() !== "editable") ? saveLabel(saveStatus(), f.zh, f.saveMode === "manual") : null,
      ].filter(Boolean).join(" · ");
      const textEditor = () => <Editor style={{flex:1,backgroundColor:palette.canvas}}
        ref={markdown ? ref => { if (item() === f) markdownEditor = ref; } : undefined}
        onFocus={f.editable && !markdown ? () => { if (item() === f) editorFocused.set(true); } : undefined}
        onBlur={f.editable && !markdown ? () => { if (item() === f) editorFocused.set(false); } : undefined}
        defaultValue={f.editable ? f.body ?? "" : undefined}
        value={f.editable ? undefined : f.body ?? ""} language={plainSource ? undefined : ext || f.name}
        onChange={f.editable ? event => changed(f, event.value) : undefined}
        readOnly={!f.editable} autoClose={!f.editable} activeLine={false} scrollBeyondLastLine={false}
        lineNumbers={Boolean(ext && !["txt","md","markdown","log"].includes(ext))} softWrap/>;
      return <View style={{flex:1}}>
        <View style={{height:57,flexDirection:"row",alignItems:"center",backgroundColor:palette.toolbar,
          paddingLeft:15,paddingRight:57,gap:9,borderBottomWidth:1,borderColor:palette.line}}>
          <View desktop={{windowDrag:true}} style={{flex:1,minWidth:0,height:"100%",gap:12,flexDirection:"row",alignItems:"center"}}>
            <View style={{width:34,height:34,borderRadius:8,backgroundColor:palette.accent,alignItems:"center",justifyContent:"center"}}>
              <Icon name={f.image ? "image" : "file-text"} size={19}/>
            </View>
            <View style={{flex:1,minWidth:0,gap:2}}>
              <Text style={{fontSize:15,fontWeight:"600",color:palette.fg,numberOfLines:1,textOverflow:"ellipsis-middle"}}>{f.name}</Text>
              <Text style={{fontSize:12,color:palette.secondary,numberOfLines:1}}>{() => metadata()}</Text>
            </View>
          </View>
          {markdown && f.editable && <MarkdownModeSwitch zh={f.zh} source={markdownSource()} onChange={setMarkdownSource}/>}
          <Button accessibilityLabel={place} onPress={() => { void dismiss(true).catch(() => {}); }}
            style={{height:34,flexDirection:"row",alignItems:"center",gap:7,paddingHorizontal:11,borderRadius:7,borderWidth:1,borderColor:"#656b74"}}
            hoverStyle={{backgroundColor:"#2a3038"}}>
            <Icon name="external-link" size={15}/>
            <Text style={{fontSize:13,fontWeight:"500",color:palette.fg}}>{place}</Text>
          </Button>
        </View>
        {f.image ? <View style={{flex:1,padding:20}}>
          <Image src={pathToFileURL(join(dirname(dirname(f.request)),f.image)).href}
            style={{width:"100%",height:"100%",objectFit:"contain"}}
            onLoad={() => painted(f)} onError={() => failed(f)}/>
        </View> : markdown ? <>
          {() => !markdownSource() ? <MarkdownPreview body={markdownBody()} styles={markdownStyles}
            onReady={plain => { if (item() === f) plainMarkdown.set(plain); painted(f); }}/> : null}
          {() => markdownEditorMounted() ? <View accessibilityElementsHidden={!markdownSource()}
            style={{flex:1,display:markdownSource() ? "flex" : "none"}}>
            {textEditor()}
          </View> : null}
        </> : textEditor()}
      </View>;
    }}
  </View>;
}
mount(App);
