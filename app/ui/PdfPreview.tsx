import { Image, List, Text, View, batch, computed, cleanup, effect, keymap, signal } from "nsh";
import type { ListRef } from "nsh";
import { Button, Editor, Input } from "nsh/base";
import { lstat, readFile, rename, unlink, writeFile } from "fs/promises";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { pageTarget, parsePageReply, pdfTextReplyLimit, type PdfCommand, type PdfFrame } from "../preview-content";
import { hasSessionParts, requestSessionPart, cancelSessionPart, releaseSessionPart } from "../session-parts";
import { legacyPdfText, pdfPartFrame, pdfPartText } from "./pdf-part-reply";
import { optionalStat, requestChanges, requestOperation } from "../request-files";
import { runnerBudget } from "../load-budget";
import { visualCompensation, type VisualZoom } from "../preview-zoom";
import { ChromeButton } from "./PreviewChrome";
import { inlineInput } from "./SearchBar";
import { chrome, radius, space, type } from "./preview-theme";
import { palette } from "./preview-colors";
import { PdfThumbnailQueue, foregroundPage, nextThumbnail } from "./pdf-thumbnail-queue";
import { pdfResize } from "./pdf-resize";
import { pdfPan, pdfReloadPosition, pdfZoom, type PdfViewPosition } from "./pdf-reading-position";

const stack = {width:"100%",flexDirection:"column"} as const;

export function PdfPreview(props: {
  onSidebar?:(width:number) => void; railWidth?:number; headerInset?:number;
  request: string; first: PdfFrame; count: number; zh: boolean; textAvailable: boolean; textByPage: boolean;
  onReady: () => void; onError: () => void; onActionFocus: (focused: boolean) => void;
  onFeedback: (label:string) => void; scale:number; visualZoom:VisualZoom;
  initialPosition?:PdfViewPosition; onPosition?:(read:() => PdfViewPosition) => void;
}) {
  const request = props.request, parts = hasSessionParts(request);
  const frame = signal(props.first), busy = signal(false), error = signal(false);
  const surfaces = signal([props.first]);
  const rail = signal(false), loaded = signal(false), railStart = signal(1);
  const thumbnails = signal<Map<number,string> | undefined>(undefined);
  let failures: Set<number> | undefined;
  const bank = 256;
  const pages = computed(() => Array.from({length:Math.min(bank, props.count - railStart() + 1)}, (_, i) => railStart() + i));
  let visible:number[] = [], thumbRequest:{page:number;reply:Promise<PdfFrame>} | undefined;
  // Only remember staged names, never retain decoded page surfaces. External
  // hosts may already have released older assets; revalidate before reuse.
  const rendered = new Map<number,PdfFrame>();
  const queue = new PdfThumbnailQueue(() => !live || !loaded() || !rail() || busy() ? undefined :
    nextThumbnail(visible, p => !thumbnails()?.has(p) && !failures?.has(p), p => !parts && rendered.has(p)), renderThumbnail,
    parts ? () => cancelSessionPart(request,"pdf-thumbnail") : undefined);
  function remember(page:PdfFrame) {
    runnerBudget.account("pdf-body",join(assets,page.image),page.imageWidth ?? page.width,page.imageHeight ?? page.height);
    if (parts) return; // The broker, not this v1 fallback, owns leased assets.
    rendered.delete(page.page);
    rendered.set(page.page,page);
    if (rendered.size > 16) rendered.delete(rendered.keys().next().value!);
  }
  function resumeRail() { if (live && loaded() && rail() && !busy()) queue.immediate(); }
  let thumbnailsList:ListRef | undefined;
  const text = signal(""), textOpen = signal(false), textFocused = signal(false);
  const textStatus = signal<"idle" | "loading" | "ok" | "truncated" | "empty" | "failed" | "invalid" | "timeout">("idle");
  const textIntent = signal(false);
  const zoom = signal(1), viewSize = signal({width:0,height:0}), offset = signal({x:0,y:0});
  const restore = pdfReloadPosition(props.initialPosition,props.count);
  const compensation = () => visualCompensation(viewSize(),frame(),props.visualZoom);
  const totalZoom = () => zoom() * compensation();
  const renderOffset = () => pdfPan(viewSize(),frame(),totalZoom(),offset());
  props.onPosition?.(() => restore.pending ?? {page:frame().page,zoom:zoom(),pan:renderOffset()});

  // Layout and decode can arrive in either order. Never clamp the bookmark
  // against a zero-size viewport or the temporary opening page.
  function applyRestore() {
    if (!restore.pending) return;
    const position = restore.take(frame(),viewSize(),compensation());
    if (!position) return;
    zoom.set(position.zoom);
    offset.set(position.pan);
  }
  const resize = pdfResize(size => batch(() => { viewSize.set(size); applyRestore(); }));
  const pageInput = signal(String(props.first.page)), inputFocused = signal(false);
  let candidate: PdfFrame | undefined, live = true, revision = 0, firstReady = false;
  let textRevision = 0, turnRevision = 0, targetPage = frame().page;
  let textTask: Promise<void> | undefined;
  let focusText = false;
  let wheelDelta = 0, lastWheel = 0;
  let decodeTimer: ReturnType<typeof setTimeout> | undefined;
  let presentFrame: number | undefined;
  const dir = dirname(props.request), assets = dirname(dir);
  const textCommand = join(dir, "pdf-text.json"), textTemp = join(dir, "pdf-text.tmp");
  const textResponse = join(dir, "pdf-text-result.json");
  const zh = props.zh;
  cleanup(() => {
    live = false;
    resize.cancel();
    queue.cancel();
    if (parts) for (const op of ["pdf-page","pdf-thumbnail","pdf-text"]) cancelSessionPart(request,op);
    if (parts) releaseSessionPart(request,"pdf-thumbnail");
    rendered.clear();
    clearTimeout(decodeTimer);
    cancelAnimationFrame(presentFrame);
  });

  function requestText() {
    if (textTask || !firstReady || !live || busy()) return;
    textTask = readText().finally(() => {
      textTask = undefined;
      if (textStatus() === "idle" && textIntent()) requestText();
    });
  }

  async function readText() {
    if (!props.textAvailable || !firstReady || !live || busy() || textStatus() === "loading") return;
    textStatus.set("loading");
    const next = ++textRevision;
    const page = frame().page;
    const current = () => live && (!props.textByPage || frame().page === page && next === textRevision);
    if (parts) {
      try {
        const reply = pdfPartText(await requestSessionPart(request,"pdf-text",page));
        if (!current()) return;
        batch(() => {
          textStatus.set(reply.status);
          if ("text" in reply) { text.set(reply.text); textOpen.set(textIntent()); }
        });
      } catch { if (current()) textStatus.set("failed"); }
      return;
    }
    const changes = requestChanges();
    let ownsTemp = false;
    try {
      // Don't replace a timed-out command that the host hasn't consumed yet.
      const sendDeadline = Date.now() + 2800;
      while (current() && await optionalStat(textCommand)) {
        if (!current()) return;
        if (Date.now() >= sendDeadline) { textStatus.set("timeout"); return; }
        await changes.wait(sendDeadline);
      }
      if (!current()) return;
      ownsTemp = true;
      await writeFile(textTemp, JSON.stringify(props.textByPage ? {revision:next,page} : {revision:next}));
      if (!current()) return;
      await rename(textTemp, textCommand);
      ownsTemp = false;
      if (!live) { await unlink(textCommand).catch(() => {}); return; }
      const deadline = Date.now() + 2800;
      while (current() && Date.now() < deadline) {
        const info = await optionalStat(textResponse);
        if (info) {
          if (!info.isFile() || info.size < 1 || info.size > pdfTextReplyLimit) throw Error();
          const raw = await readFile(textResponse, "utf8");
          if (!current()) return;
          if (raw.length > pdfTextReplyLimit) throw Error("Oversized PDF text");
          const reply = legacyPdfText(JSON.parse(raw), next, props.textByPage ? page : undefined);
          if (!current()) return;
          if (reply) {
            batch(() => {
              textStatus.set(reply.status);
              if ("text" in reply) {
                text.set(reply.text);
                textOpen.set(textIntent());
              }
            });
            return;
          }
        }
        await changes.wait(deadline);
      }
      if (current()) textStatus.set("timeout");
    } catch {
      if (ownsTemp) {
        await unlink(textTemp).catch(() => {});
        ownsTemp = false;
      }
      if (current()) textStatus.set("failed");
    } finally {
      changes.close();
      if (ownsTemp) await unlink(textTemp).catch(() => {});
    }
  }

  function toggleText() {
    if (!props.textAvailable || busy()) return;
    if (text()) {
      if (textOpen()) { textFocused.set(false); props.onActionFocus(false); }
      focusText = !textOpen();
      textIntent.set(!textOpen());
      textOpen.update(value => !value);
    } else {
      focusText = true;
      textIntent.set(true);
      requestText();
    }
  }

  function showPage(next:PdfFrame) {
    if (frame() === next) return;
    batch(() => {
      frame.set(next);
      offset.set({x:0,y:0});
      applyRestore();
    });
  }

  function finish(next?: PdfFrame) {
    candidate = undefined;
    clearTimeout(decodeTimer);
    batch(() => {
      if (next) {
        remember(next);
        showPage(next);
      } else restore.cancel();
      targetPage = frame().page;
      pageInput.set(String(targetPage));
      surfaces.set([frame()]);
      error.set(!next);
      busy.set(false);
    });
    if (next && (next.page < railStart() || next.page >= railStart() + bank)) setBank(next.page);
    else if (next && rail() && !visible.includes(next.page))
      thumbnailsList?.scrollToIndex({index:next.page - railStart(),viewPosition:0.5,animated:false});
    if (props.textByPage && textIntent()) requestText();
    resumeRail();
  }

  function present(next: PdfFrame) {
    clearTimeout(decodeTimer);
    // The candidate is decoded and painted behind the current page. Raise it
    // on the next frame, then release the old surface after that commit.
    presentFrame = requestAnimationFrame(() => {
      if (!live || candidate !== next) return;
      showPage(next);
      presentFrame = requestAnimationFrame(() => { if (live && candidate === next) finish(next); });
    });
  }

  async function turn(step: -1 | 1) {
    const page = pageTarget(parts ? targetPage : frame().page, props.count, step);
    if (page !== null) await jump(page);
  }

  async function jump(page: number, restoring = false) {
    if (!live || (!parts && busy()) || page === targetPage || !Number.isSafeInteger(page) || page < 1 || page > props.count) return;
    const ticket = ++turnRevision;
    if (!restoring) restore.cancel();
    targetPage = page;
    queue.cancel();
    if (parts && busy()) {
      cancelSessionPart(request,"pdf-page");
      cancelAnimationFrame(presentFrame);
      clearTimeout(decodeTimer);
      candidate = undefined;
      surfaces.set([frame()]);
    }
    busy.set(true);
    error.set(false);
    if (props.textByPage) batch(() => {
      textRevision++;
      focusText = false;
      textOpen.set(false);
      if (textFocused()) props.onActionFocus(false);
      textFocused.set(false);
      text.set("");
      textStatus.set("idle");
    });
    try {
      // Wait only for the broker; drawing a thumbnail should not block a page jump.
      const next = parts ? await fetchPage(page) : await foregroundPage(page,thumbRequest,() => live,fetchPage);
      if (!next || !live || ticket !== turnRevision) return;
      if (frame().image === next.image) { finish(next); return; }
      candidate = next;
      decodeTimer = setTimeout(() => { if (live && candidate === next) finish(); }, 3500);
      surfaces.set([frame(), next]); // Decode while the old page and counter stay visible.
    } catch { if (live && ticket === turnRevision) finish(); }
  }

  function clearThumbnails() {
    thumbnails.set(undefined);
    if (parts) releaseSessionPart(request,"pdf-thumbnail");
  }

  function setBank(page:number) {
    const start = Math.floor((page - 1) / bank) * bank + 1;
    if (railStart() !== start) {
      queue.cancel();
      visible = [];
      clearThumbnails();
      railStart.set(start);
    }
  }

  async function fetchPage(page:number) {
    const command:PdfCommand = {page,revision:++revision};
    const next = parts ? pdfPartFrame(await requestSessionPart(request,"pdf-page",page),page,props.count,false) :
      await requestOperation(props.request, "pdf-page", command,
      reply => parsePageReply(reply, command, props.count), () => live);
    if (next === "failed") throw Error("PDF page unavailable");
    const image = await lstat(join(assets,next.image));
    if (!image.isFile() || image.size < 1 || image.size > 12 * 1024 * 1024) throw Error("Invalid staged raster");
    return next;
  }

  async function renderThumbnail(page:number, current:() => boolean) {
    try {
      if (parts) {
        const next = pdfPartFrame(await requestSessionPart(request,"pdf-thumbnail",page),page,props.count,true);
        if (!current()) return;
        if (next === "failed") throw Error("Invalid thumbnail");
        const path = join(assets,next.image), stat = await lstat(path);
        if (!stat.isFile() || stat.size < 1 || stat.size > 256 * 1024) throw Error("Invalid thumbnail asset");
        if (!current()) return;
        runnerBudget.account("pdf-thumbnail",path,next.imageWidth!,next.imageHeight!);
        thumbnails.set(new Map(thumbnails()).set(page,pathToFileURL(path).href));
        return;
      }
      const {pdfThumbnail} = await import("./pdf-thumbnail");
      if (!current()) return;
      const raster = (p:PdfFrame) => {
        runnerBudget.account(rendered.get(page)?.image === p.image ? "pdf-body" : "pdf-thumbnail",
          join(assets,p.image),p.imageWidth ?? p.width,p.imageHeight ?? p.height);
        return pdfThumbnail(pathToFileURL(join(assets,p.image)).href,p,current);
      };
      let src:string | undefined;
      const cached = rendered.get(page);
      if (cached) {
        try {
          const info = await optionalStat(join(assets,cached.image));
          if (info?.isFile() && info.size > 0 && info.size <= 12 * 1024 * 1024 && current())
            src = await raster(cached);
        } catch { /* A host may retire a previously rendered page. */ }
        if (!current()) return;
        if (!src) rendered.delete(page);
      }
      if (!src) {
        thumbRequest = {page,reply:fetchPage(page)};
        const next = await thumbRequest.reply.finally(() => { thumbRequest = undefined; });
        if (!current()) return;
        src = await raster(next);
      }
      if (!src || !current()) return;
      const cache = new Map(thumbnails());
      runnerBudget.account("pdf-thumbnail",props.request + ":" + page,176,208,src.length * 2);
      cache.set(page,src);
      if (cache.size > 32) {
        const evict = [...cache.keys()].find(key => !visible.includes(key));
        if (evict !== undefined) cache.delete(evict);
      }
      thumbnails.set(cache);
    } catch {
      if (!current()) return;
      failures ??= new Set();
      if (failures.size >= 128) failures.delete(failures.values().next().value!);
      failures.add(page);
    }
  }

  effect(() => {
    if (props.count < 2 || textFocused() || inputFocused()) return;
    const back = () => { void turn(-1); }, forward = () => { void turn(1); };
    return keymap.bind({left:back, up:back, pageup:back, right:forward, down:forward, pagedown:forward},
      {when:"always", overFocused:true});
  });
  effect(() => props.textAvailable ? keymap.bind("mod+shift+c", toggleText, {when:"always", overFocused:true}) : undefined);

  const textLabel = () => {
    switch (textStatus()) {
      case "empty":
      case "failed":
      case "invalid":
      case "timeout": return zh ? "重试提取 PDF 文本" : "Retry PDF text extraction";
      default: return props.textByPage ? (zh ? "提取当前页文本" : "Extract page text") : (zh ? "提取文本" : "Extract text");
    }
  };
  const textButton = () => <ChromeButton icon="text" label={textLabel()} shortcut="Ctrl+Shift+C"
    scrim primary={textOpen()} onPress={toggleText}/>;
  const textFeedback = () => {
    if (!textIntent() || textOpen()) return null;
    switch (textStatus()) {
      case "loading": return zh ? "正在提取文本…" : "Extracting text…";
      case "empty": return zh ? "此 PDF 没有可选文本。" : "This PDF has no selectable text.";
      case "timeout": return zh ? "文本提取超时，可重试。" : "Text extraction timed out. Try again.";
      case "failed":
      case "invalid": return zh ? "无法提取文本，可重试。" : "Text extraction failed. Try again.";
      default: return null;
    }
  };
  function zoomBy(factor: number) {
    restore.cancel();
    const next = pdfZoom(zoom() * factor);
    zoom.set(next);
    if (next === 1) offset.set({x:0,y:0});
  }

  return <View style={{...stack,flex:1,minHeight:0,backgroundColor:palette.imageCanvas}}>
    <View style={{width:"100%",flex:1,minHeight:0,flexDirection:"row"}}>
      <If when={rail() || (props.railWidth ?? 0) > 0}>
        <View style={{flexDirection:"column",overflow:"hidden",width:(props.railWidth ?? 108) * props.scale,maxWidth:"35%",paddingTop:(props.headerInset ?? chrome.height) + space.sm,
          borderRightWidth:1,borderColor:palette.line,backgroundColor:palette.canvas}}
          onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}>
          <Each of={[railStart()]} key={value => value}>{start => <List each={pages()} estimatedItemSize={110 * props.scale}
            ref={ref => { thumbnailsList = ref; }}
            initialScrollIndex={Math.max(0,Math.min(pages().length - 1,frame().page - start()))}
            style={{...stack,flex:1,minHeight:0}} accessibilityLabel={zh ? "PDF 页面缩略图" : "PDF page thumbnails"}
            onViewableItemsChange={({viewableItems}) => {
              if (start() !== railStart()) return;
              const next = viewableItems.filter(item => item.isViewable).slice(0,16).map(item => item.item);
              if (next.length === visible.length && next.every((p,i) => p === visible[i])) return;
              const first = !visible.length;
              const old = visible;
              visible = next;
              if (parts) {
                if (thumbnails()) thumbnails.set(new Map([...thumbnails()!].filter(([p]) => visible.includes(p))));
                for (const p of old) if (!visible.includes(p)) releaseSessionPart(request,"pdf-thumbnail",p);
              }
              if (!next.length) queue.cancel();
              else if (loaded() && !busy() && rail()) queue.viewport(first);
            }}>
            {page => <Button accessibilityLabel={zh ? `跳到第 ${page()} 页` : `Go to page ${page()}`}
              onPress={() => void jump(page())} selected={page() === frame().page}
              style={{...stack,height:110 * props.scale,alignItems:"center",justifyContent:"center",padding:space.xs,
                gap:space.xs,backgroundColor:page() === frame().page ? palette.selected : palette.canvas}}
              hoverStyle={{backgroundColor:page() === frame().page ? palette.selected : palette.hover}}
              focusVisibleStyle={{outlineWidth:2,outlineStyle:"solid",outlineColor:palette.focus,outlineOffset:-2}}>
              <View style={{height:82 * props.scale,width:"100%",backgroundColor:palette.codeBlock}}>
                <If when={thumbnails()?.get(page())}>{src => <Image src={src()} fadeDuration={0} accessibilityElementsHidden
                  style={{width:"100%",height:"100%",objectFit:"contain"}}/>}</If>
              </View>
              <Text style={{color:palette.fg,fontSize:type.small * props.scale,fontWeight:page() === frame().page ? "600" : "400"}}>{page()}</Text>
            </Button>}
          </List>}</Each>
          {props.count > bank ? <View style={{flexDirection:"row",justifyContent:"center"}}>
            <ChromeButton icon="previous" label={zh ? "上一组页面" : "Previous page group"} disabled={railStart() === 1}
              onPress={() => setBank(railStart() - bank)}/>
            <ChromeButton icon="next" label={zh ? "下一组页面" : "Next page group"} disabled={railStart() + bank > props.count}
              onPress={() => setBank(railStart() + bank)}/>
          </View> : null}
        </View>
      </If>
    <View style={{flexDirection:"column",flex:1,minWidth:0,minHeight:0,overflow:"hidden"}}
      onLayout={({bounds}) => { if (live) resize.layout(bounds.size); }}
      onWheel={event => {
        if (textOpen() || !event.delta.y && !event.delta.x) return;
        const {delta, deltaMode} = event, unit = deltaMode === "lines" ? 24 : 1;
        if (event.modifiers.control) {
          if (delta.y) zoomBy(delta.y > 0 ? 0.8 : 1.25);
        } else if (totalZoom() > 1) {
          restore.cancel();
          const p = renderOffset();
          offset.set({x:p.x - (event.modifiers.shift ? delta.y : delta.x) * unit,
            y:p.y - (event.modifiers.shift ? 0 : delta.y) * unit});
        } else if (delta.y && Math.abs(delta.y) >= Math.abs(delta.x)) {
          const now = Date.now();
          if (now - lastWheel > 220) wheelDelta = 0;
          lastWheel = now;
          wheelDelta += delta.y * unit;
          if (Math.abs(wheelDelta) >= 14) {
            void turn(wheelDelta < 0 ? -1 : 1);
            wheelDelta = 0;
          }
        }
      }}>
      <Each of={surfaces()} key={entry => entry.image}>
        {entry => <View accessibilityElementsHidden={entry().image !== frame().image}
          style={{position:"absolute",top:0,left:0,right:0,bottom:0,backgroundColor:palette.imageCanvas,
            flexDirection:"column",alignItems:"center",justifyContent:"center",
            zIndex:entry().image === frame().image ? 1 : 0}}>
          {/* Keep the decoded page at its last size during the drag; only the clip moves until settle. */}
          <Image src={pathToFileURL(join(assets, entry().image)).href} fadeDuration={0}
            accessibilityLabel={zh ? `PDF 第 ${entry().page} 页` : `PDF page ${entry().page}`}
            style={{width:viewSize().width || "100%",height:viewSize().height || "100%",flexShrink:0,
              objectFit:"contain",scale:totalZoom(),translate:[renderOffset().x,renderOffset().y]}}
            onLoad={() => {
              if (!live) return;
              if (candidate?.image === entry().image) present(candidate);
              else if (!firstReady && entry().image === frame().image) {
                firstReady = true;
                props.onReady();
                remember(frame());
                loaded.set(true);
                if (restore.pending && restore.pending.page !== frame().page) void jump(restore.pending.page,true);
                resumeRail();
                if (textIntent()) requestText();
              }
            }}
            onError={() => {
              if (!live) return;
              if (candidate?.image === entry().image) finish();
              else if (entry().image === frame().image && !firstReady) props.onError();
            }}/>
        </View>}
      </Each>
      <If when={textOpen()}>
        <View style={{position:"absolute",flexDirection:"column",top:(props.headerInset ?? chrome.height) + space.sm,right:space.sm,bottom:space.md,
          width:"54%",zIndex:2,padding:space.sm,borderRadius:radius.control,borderWidth:1,borderColor:palette.line,
          backgroundColor:palette.popup}}>
          {textStatus() === "truncated" ? <Text accessibilityLiveRegion="polite"
            style={{color:palette.warning,fontSize:type.body * props.scale,paddingBottom:space.xs}}>
            {props.textByPage ? (zh ? "本页文本过长，仅显示开头。" : "Only the beginning of this page’s text is shown.") :
              (zh ? "文本过长，仅显示文档开头。" : "Only the beginning of the document’s text is shown.")}
          </Text> : null}
          <Editor value={text()} fontSize={13 * props.scale} lineHeight={20 * props.scale} style={{flex:1,minHeight:0,backgroundColor:palette.popup}}
            accessibilityLabel={zh ? "可复制的 PDF 文本" : "Selectable PDF text"}
            ref={editor => { requestAnimationFrame(() => {
              if (live && textOpen() && focusText) { focusText = false; editor.focus(); }
            }); }}
            onFocus={() => { textFocused.set(true); props.onActionFocus(true); }}
            onBlur={() => { textFocused.set(false); props.onActionFocus(false); }}
            readOnly softWrap highlighting={false} lineNumbers={false} folding={false} indentGuides={false}
            activeLine={false} scrollBeyondLastLine={false}/>
        </View>
      </If>
      {textFeedback() ? <View style={{position:"absolute",bottom:space.md,
        left:space.md,right:space.md,
        alignItems:"flex-start",zIndex:3,pointerEvents:"none"}}>
        <Text accessibilityLiveRegion="polite" style={{backgroundColor:palette.popup,color:palette.fg,
          borderRadius:radius.control,paddingHorizontal:space.sm,paddingVertical:space.xs,fontSize:type.body}}>
          {textFeedback()}
        </Text>
      </View> : null}
    </View>
    </View>
    {error() ? <Text accessibilityLiveRegion="polite" style={{position:"absolute",zIndex:2,bottom:48,left:0,right:0,
      pointerEvents:"none",paddingHorizontal:space.md,paddingVertical:space.xs,
      textAlign:"center",color:palette.warning,fontSize:type.chrome}}>
      {zh ? "无法显示此页" : "This page couldn’t be displayed"}
    </Text> : null}
    <View role="toolbar" onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
      style={{minHeight:44,alignContent:"center",paddingVertical:space.xs,justifyContent:"center",alignItems:"center",flexDirection:"row",flexWrap:"wrap",gap:space.xs,
        borderTopWidth:1,borderColor:palette.line,backgroundColor:palette.canvas}}>
      {props.textAvailable ? textButton() : null}
      <ChromeButton icon="zoomOut" label={zh ? "缩小" : "Zoom out"} disabled={zoom() <= 1} onPress={() => zoomBy(0.8)}/>
      <ChromeButton icon="zoomIn" label={zh ? "放大" : "Zoom in"} disabled={zoom() >= 5} onPress={() => zoomBy(1.25)}/>
      {zoom() > 1 ? <ChromeButton icon="fit" label={zh ? "适应页面" : "Fit page"} onPress={() => zoomBy(0)}/> : null}
      {props.count > 1 ? <>
      <ChromeButton icon="outline" label={rail() ? (zh ? "收起缩略图" : "Hide thumbnails") : (zh ? "展开缩略图" : "Show thumbnails")}
        selected={rail()} onPress={() => {
          queue.cancel();
          if (!rail()) setBank(frame().page);
          else { visible = []; failures = undefined; clearThumbnails(); }
          rail.update(open => !open);
          resumeRail();
          props.onSidebar?.(rail() ? 108 : 0);
        }}/>
      <ChromeButton icon="previous" label={zh ? "上一页" : "Previous page"} shortcut="← / ↑ / Page Up"
        disabled={pageTarget(frame().page, props.count, -1) === null} onPress={() => { void turn(-1); }}/>
      <Input accessibilityLabel={zh ? "跳转页码" : "Go to page"} value={pageInput()} keyboardType="number-pad"
        style={{...inlineInput(),width:48,textAlign:"center",paddingHorizontal:space.xs}} submitBehavior="submit"
        maxLength={10} onChange={event => pageInput.set(event.value)}
        onFocus={() => inputFocused.set(true)} onBlur={() => { inputFocused.set(false); pageInput.set(String(frame().page)); }}
        onSubmit={({text}) => {
          const next = /^\d+$/.test(text.trim()) ? Number(text) : 0;
          if (next < 1 || next > props.count) {
            props.onFeedback(zh ? "页码超出范围" : "Page number out of range");
            pageInput.set(String(frame().page));
          } else void jump(next);
        }}/>
      <Text accessibilityLiveRegion="polite" style={{minWidth:24,textAlign:"center",fontSize:type.chrome * props.scale,
        fontVariant:["tabular-nums"],color:palette.secondary}}>{"/ " + props.count}</Text>
      <ChromeButton icon="next" label={zh ? "下一页" : "Next page"} shortcut="→ / ↓ / Page Down"
        disabled={pageTarget(frame().page, props.count, 1) === null} onPress={() => { void turn(1); }}/>
      </> : null}
    </View>
  </View>;
}
