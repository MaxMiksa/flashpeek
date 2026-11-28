import { Image, Text, View, batch, effect, keymap, reduceMotion, signal } from "nsh";
import { lstat, readFile, rename, unlink, writeFile } from "fs/promises";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { pageTarget, parsePageReply, type PdfCommand, type PdfFrame } from "../preview-content";
import { optionalStat } from "../request-files";
import { ChromeButton } from "./PreviewChrome";
import { motion, palette, space, type } from "./preview-theme";

export function PdfPreview(props: {
  request: string; first: PdfFrame; count: number; zh: boolean;
  onReady: () => void; onError: () => void; onActionFocus: (focused: boolean) => void;
}) {
  const frame = signal(props.first), busy = signal(false), error = signal(false);
  const surfaces = signal([props.first]);
  let candidate: PdfFrame | undefined, live = true, revision = 0;
  let decodeTimer: ReturnType<typeof setTimeout> | undefined;
  const dir = dirname(props.request), assets = dirname(dir);
  const commandPath = join(dir, "pdf-page.json"), temp = join(dir, "pdf-page.tmp");
  const response = join(dir, "pdf-page-result.json");
  const zh = props.zh;
  effect(() => () => { live = false; clearTimeout(decodeTimer); });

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

  effect(() => keymap.bind({left:() => { void turn(-1); }, pageup:() => { void turn(-1); },
    right:() => { void turn(1); }, pagedown:() => { void turn(1); }}, {when:"always", overFocused:true}));

  return <View style={{flex:1,minHeight:0,backgroundColor:palette.imageCanvas}}>
    <View style={{flex:1,minHeight:0}}>
      <Each of={surfaces()} key={entry => entry.image}>
        {entry => <Image src={pathToFileURL(join(assets, entry().image)).href}
          accessibilityElementsHidden={entry().image !== frame().image}
          accessibilityLabel={zh ? `PDF 第 ${entry().page} 页` : `PDF page ${entry().page}`}
          style={{position:"absolute",top:0,left:0,width:"100%",height:"100%",objectFit:"contain",
            opacity:entry().image === frame().image ? 1 : 0,transitionProperty:"opacity",
            transitionDuration:reduceMotion() ? 0 : motion.hide,transitionTimingFunction:motion.easeOut}}
          onLoad={() => {
            if (!live) return;
            if (candidate?.image === entry().image) finish(candidate);
            else if (entry().image === frame().image) props.onReady();
          }}
          onError={() => {
            if (!live) return;
            if (candidate?.image === entry().image) finish();
            else if (entry().image === frame().image && !candidate) props.onError();
          }}/>}
      </Each>
    </View>
    {error() ? <Text accessibilityLiveRegion="polite" style={{paddingHorizontal:space.md,paddingVertical:space.xs,
      textAlign:"center",color:palette.warning,fontSize:type.chrome}}>
      {zh ? "无法显示此页" : "This page couldn’t be displayed"}
    </Text> : null}
    <View role="toolbar" onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
      style={{height:44,justifyContent:"center",alignItems:"center",flexDirection:"row",gap:space.sm,
        borderTopWidth:1,borderColor:palette.line,backgroundColor:palette.canvas}}>
      <ChromeButton icon="previous" label={zh ? "上一页" : "Previous page"} shortcut="← / Page Up"
        disabled={busy() || pageTarget(frame().page, props.count, -1) === null} onPress={() => { void turn(-1); }}/>
      <Text accessibilityLiveRegion="polite" style={{minWidth:76,textAlign:"center",fontSize:type.body,
        fontVariant:["tabular-nums"],color:busy() ? palette.secondary : palette.fg}}>{`${frame().page} / ${props.count}`}</Text>
      <ChromeButton icon="next" label={zh ? "下一页" : "Next page"} shortcut="→ / Page Down"
        disabled={busy() || pageTarget(frame().page, props.count, 1) === null} onPress={() => { void turn(1); }}/>
    </View>
  </View>;
}
