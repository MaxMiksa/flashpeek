import { Image, Text, View, batch, effect, keymap, signal } from "nsh";
import { Editor } from "nsh/base";
import { lstat, readFile, rename, unlink, writeFile } from "fs/promises";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { pageTarget, parsePageReply, parsePdfTextReply, pdfTextReplyLimit, type PdfCommand, type PdfFrame } from "../preview-content";
import { optionalStat } from "../request-files";
import { ChromeButton } from "./PreviewChrome";
import { chrome, palette, radius, space, type } from "./preview-theme";

export function PdfPreview(props: {
  request: string; first: PdfFrame; count: number; zh: boolean; textAvailable: boolean;
  onReady: () => void; onError: () => void; onActionFocus: (focused: boolean) => void;
}) {
  const frame = signal(props.first), busy = signal(false), error = signal(false);
  const surfaces = signal([props.first]);
  const text = signal(""), textOpen = signal(false), textFocused = signal(false);
  const textStatus = signal<"idle" | "loading" | "ok" | "truncated" | "empty" | "failed" | "invalid" | "timeout">("idle");
  const textIntent = signal(false);
  let candidate: PdfFrame | undefined, live = true, revision = 0, firstReady = false;
  let textRevision = 0;
  let decodeTimer: ReturnType<typeof setTimeout> | undefined;
  let presentFrame: number | undefined;
  const dir = dirname(props.request), assets = dirname(dir);
  const commandPath = join(dir, "pdf-page.json"), temp = join(dir, "pdf-page.tmp");
  const response = join(dir, "pdf-page-result.json");
  const textCommand = join(dir, "pdf-text.json"), textTemp = join(dir, "pdf-text.tmp");
  const textResponse = join(dir, "pdf-text-result.json");
  const zh = props.zh;
  effect(() => () => {
    live = false;
    clearTimeout(decodeTimer);
    cancelAnimationFrame(presentFrame);
  });

  async function readText(explicit = false) {
    if (!props.textAvailable || !firstReady || !live || textStatus() === "loading" ||
        (!explicit && textStatus() !== "idle")) return;
    textStatus.set("loading");
    const next = ++textRevision;
    const pause = () => new Promise<void>(resolve => setTimeout(resolve, 50));
    let ownsTemp = false;
    try {
      // Don't replace a timed-out command that the host hasn't consumed yet.
      const sendDeadline = Date.now() + 2800;
      while (live && await optionalStat(textCommand)) {
        if (Date.now() >= sendDeadline) { textStatus.set("timeout"); return; }
        await pause();
      }
      if (!live) return;
      ownsTemp = true;
      await writeFile(textTemp, JSON.stringify({revision:next}));
      if (!live) return;
      await rename(textTemp, textCommand);
      ownsTemp = false;
      if (!live) { await unlink(textCommand).catch(() => {}); return; }
      const deadline = Date.now() + 2800;
      while (live && Date.now() < deadline) {
        const info = await optionalStat(textResponse);
        if (info) {
          if (!info.isFile() || info.size < 1 || info.size > pdfTextReplyLimit) throw Error();
          const reply = parsePdfTextReply(JSON.parse(await readFile(textResponse, "utf8")), next);
          if (!live) return;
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
        await pause();
      }
      if (live) textStatus.set("timeout");
    } catch {
      if (ownsTemp) {
        await unlink(textTemp).catch(() => {});
        ownsTemp = false;
      }
      if (live) textStatus.set("failed");
    } finally {
      if (ownsTemp) await unlink(textTemp).catch(() => {});
    }
  }

  function toggleText() {
    if (!props.textAvailable) return;
    if (text()) {
      if (textOpen()) textFocused.set(false);
      textOpen.update(value => !value);
    } else {
      textIntent.set(true);
      void readText(true);
    }
  }

  function finish(next?: PdfFrame) {
    candidate = undefined;
    clearTimeout(decodeTimer);
    batch(() => {
      if (next) frame.set(next);
      surfaces.set([frame()]);
      error.set(!next);
      busy.set(false);
    });
  }

  function present(next: PdfFrame) {
    clearTimeout(decodeTimer);
    // The candidate is decoded and painted behind the current page. Raise it
    // on the next frame, then release the old surface after that commit.
    presentFrame = requestAnimationFrame(() => {
      if (!live || candidate !== next) return;
      frame.set(next);
      presentFrame = requestAnimationFrame(() => { if (live && candidate === next) finish(next); });
    });
  }

  async function turn(step: -1 | 1) {
    const page = pageTarget(frame().page, props.count, step);
    if (!live || busy() || page === null) return;
    busy.set(true);
    error.set(false);
    const command: PdfCommand = {page, revision:++revision};
    try {
      if (await optionalStat(commandPath) || await optionalStat(temp) || !live) throw Error();
      await writeFile(temp, JSON.stringify(command));
      if (!live) { await unlink(temp).catch(() => {}); return; }
      await rename(temp, commandPath).catch(async error => {
        await unlink(temp).catch(() => {});
        throw error;
      });
      const deadline = Date.now() + 2800;
      while (live && Date.now() < deadline) {
        const info = await optionalStat(response);
        if (info?.isFile() && info.size > 0 && info.size <= 1024) {
          const next = parsePageReply(JSON.parse(await readFile(response, "utf8")), command, props.count);
          if (next === "failed") throw Error();
          if (next) {
            const image = await lstat(join(assets, next.image));
            if (!image.isFile() || image.size < 1 || image.size > 12 * 1024 * 1024) throw Error();
            if (!live) return;
            if (frame().image === next.image) { finish(next); return; }
            candidate = next;
            decodeTimer = setTimeout(() => { if (live && candidate === next) finish(); }, 3500);
            surfaces.set([frame(), next]); // Decode the new raster while the old page and counter stay visible.
            return;
          }
        }
        await new Promise<void>(resolve => setTimeout(resolve, 32));
      }
      if (live) throw Error();
    } catch {
      if (live) { error.set(true); busy.set(false); }
    }
  }

  effect(() => {
    if (props.count < 2 || textFocused()) return;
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
      default: return zh ? "PDF 文本" : "PDF text";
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

  return <View style={{flex:1,minHeight:0,backgroundColor:palette.imageCanvas}}>
    <View style={{flex:1,minHeight:0}} onMouseMove={props.textAvailable ? () => { void readText(); } : undefined}>
      <Each of={surfaces()} key={entry => entry.image}>
        {entry => <View accessibilityElementsHidden={entry().image !== frame().image}
          style={{position:"absolute",top:0,left:0,right:0,bottom:0,backgroundColor:palette.imageCanvas,
            zIndex:entry().image === frame().image ? 1 : 0}}>
          <Image src={pathToFileURL(join(assets, entry().image)).href} fadeDuration={0}
            accessibilityLabel={zh ? `PDF 第 ${entry().page} 页` : `PDF page ${entry().page}`}
            style={{width:"100%",height:"100%",objectFit:"contain"}}
            onLoad={() => {
              if (!live) return;
              if (candidate?.image === entry().image) present(candidate);
              else if (!firstReady && entry().image === frame().image) {
                firstReady = true;
                props.onReady();
                if (textIntent()) void readText(true);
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
        <View style={{position:"absolute",top:chrome.height + space.sm,right:space.sm,bottom:space.md,
          width:"54%",zIndex:2,padding:space.sm,borderRadius:radius.control,borderWidth:1,borderColor:palette.line,
          backgroundColor:palette.popup}}>
          {textStatus() === "truncated" ? <Text accessibilityLiveRegion="polite"
            style={{color:palette.warning,fontSize:type.body,paddingBottom:space.xs}}>
            {zh ? "文本过长，仅显示开头。" : "Text truncated to the beginning of the document."}
          </Text> : null}
          <Editor value={text()} style={{flex:1,minHeight:0,backgroundColor:palette.popup}}
            accessibilityLabel={zh ? "可复制的 PDF 文本" : "Selectable PDF text"}
            ref={editor => { requestAnimationFrame(() => { if (live && textOpen()) editor.focus(); }); }}
            onFocus={() => { textFocused.set(true); props.onActionFocus(true); }}
            onBlur={() => { textFocused.set(false); props.onActionFocus(false); }}
            readOnly softWrap highlighting={false} lineNumbers={false} folding={false} indentGuides={false}
            activeLine={false} scrollBeyondLastLine={false}/>
        </View>
      </If>
      {props.count === 1 && props.textAvailable ? <View style={{position:"absolute",left:space.md,bottom:space.md,zIndex:3}}
        onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}>{textButton()}</View> : null}
      {textFeedback() ? <View style={{position:"absolute",bottom:space.md,
        left:props.count === 1 ? space.md + chrome.control + space.sm : space.md,right:space.md,
        alignItems:"flex-start",zIndex:3,pointerEvents:"none"}}>
        <Text accessibilityLiveRegion="polite" style={{backgroundColor:palette.popup,color:palette.fg,
          borderRadius:radius.control,paddingHorizontal:space.sm,paddingVertical:space.xs,fontSize:type.body}}>
          {textFeedback()}
        </Text>
      </View> : null}
    </View>
    {error() ? <Text accessibilityLiveRegion="polite" style={{position:"absolute",zIndex:2,bottom:48,left:0,right:0,
      pointerEvents:"none",paddingHorizontal:space.md,paddingVertical:space.xs,
      textAlign:"center",color:palette.warning,fontSize:type.chrome}}>
      {zh ? "无法显示此页" : "This page couldn’t be displayed"}
    </Text> : null}
    {props.count > 1 ? <View role="toolbar" onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
      style={{height:44,justifyContent:"center",alignItems:"center",flexDirection:"row",gap:space.sm,
        borderTopWidth:1,borderColor:palette.line,backgroundColor:palette.canvas}}>
      {props.textAvailable ? <View style={{position:"absolute",left:space.md}}>{textButton()}</View> : null}
      <ChromeButton icon="previous" label={zh ? "上一页" : "Previous page"} shortcut="← / ↑ / Page Up"
        disabled={busy() || pageTarget(frame().page, props.count, -1) === null} onPress={() => { void turn(-1); }}/>
      <Text accessibilityLiveRegion="polite" style={{minWidth:76,textAlign:"center",fontSize:type.body,
        fontVariant:["tabular-nums"],color:busy() ? palette.secondary : palette.fg}}>{`${frame().page} / ${props.count}`}</Text>
      <ChromeButton icon="next" label={zh ? "下一页" : "Next page"} shortcut="→ / ↓ / Page Down"
        disabled={busy() || pageTarget(frame().page, props.count, 1) === null} onPress={() => { void turn(1); }}/>
    </View> : null}
  </View>;
}
