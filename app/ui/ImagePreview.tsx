import { Clipboard, Image, OffscreenCanvas, Text, View, reduceMotion, batch, cleanup, effect, keymap, signal } from "nsh";
import { currentWindow } from "nsh/desktop";
import { readFile } from "fs/promises";
import { Buffer } from "buffer";
import { fileURLToPath } from "url";
import { ChromeButton, PreviewStatus } from "./PreviewChrome";
import { motion, space, type } from "./preview-theme";
import { palette } from "./preview-colors";
import type { FontSpecimen } from "../preview-content";
import { fontFooterHeight } from "../preview-layout";
import { visualCompensation, type VisualZoom } from "../preview-zoom";
import { animationAvailable, imagePhase, type ImagePhase } from "./image-presentation";

export type ImageViewPosition = {zoom:number; quarter:number; pan:{x:number;y:number}; actual:boolean};

export function ImagePreview(props: {src:string; animated?:string; width:number; height:number;
  pixelWidth?:number; pixelHeight?:number; keyboard:() => boolean; zh:boolean;
  visualZoom?:VisualZoom; scale?:number; font?:FontSpecimen;
  initialPosition?:ImageViewPosition; onPosition?:(read:() => ImageViewPosition) => void;
  onReady:() => void; onError:() => void; onActionFocus:(focus:boolean) => void; onFeedback:(label:string) => void;
  onZoomChange:(zoomed:boolean) => void}) {
  const initial = props.initialPosition;
  const size = signal({width:0,height:0}), zoom = signal(initial?.zoom ?? 1), quarter = signal(initial?.quarter ?? 0);
  const pan = signal(initial?.pan ?? {x:0,y:0}), actual = signal(initial?.actual ?? false);
  const phase = signal<ImagePhase>("still"), broken = () => phase() === "failed", loaded = signal(false);
  const controls = signal(false);
  let controlsFrame: number | undefined;
  const win = currentWindow(), zh = props.zh;
  let pointer: {x:number;y:number} | undefined, live = true;
  cleanup(() => { live = false; cancelAnimationFrame(controlsFrame); props.onZoomChange(false); });
  effect(() => { props.onZoomChange(actual() || zoom() !== 1); });
  const odd = () => quarter() % 2 === 1;
  const pixelWidth = props.pixelWidth ?? props.width, pixelHeight = props.pixelHeight ?? props.height;
  const fit = () => {
    const content = odd() ? {width:props.height,height:props.width} : props;
    const view = size();
    return Math.max(0.00001, Math.min(view.width / content.width, view.height / content.height)) *
      (props.visualZoom ? visualCompensation(view, content, props.visualZoom) : 1);
  };
  const scale = () => actual() ? pixelWidth / props.width / (win.state()?.scaleFactor ?? 1) * (props.scale ?? 1) : fit() * zoom();
  const width = () => props.width * scale(), height = () => actual() ?
    pixelHeight / (win.state()?.scaleFactor ?? 1) * (props.scale ?? 1) : props.height * scale();
  // In fit mode the native surface follows the live window bounds in the same
  // layout pass; do not position a new image using the previous layout event.
  const nativeFit = () => !actual() && zoom() === 1 && quarter() % 4 === 0 &&
    (props.visualZoom?.factor ?? 1) === 1;
  const overflow = () => ({x:Math.max(0, ((odd() ? height() : width()) - size().width) / 2),
    y:Math.max(0, ((odd() ? width() : height()) - size().height) / 2)});
  const canPan = () => overflow().x > 0.5 || overflow().y > 0.5;
  const offset = () => {
    const bounds = overflow();
    return {x:Math.max(-bounds.x, Math.min(bounds.x, pan().x)), y:Math.max(-bounds.y, Math.min(bounds.y, pan().y))};
  };
  props.onPosition?.(() => ({zoom:zoom(),quarter:quarter(),actual:actual(),pan:offset()}));
  function reset() {
    batch(() => { actual.set(false); zoom.set(1); pan.set({x:0,y:0}); });
  }
  function zoomBy(factor: number) {
    const value = Math.max(1, Math.min(8, scale() / fit() * factor));
    batch(() => {
      const position = offset();
      actual.set(false);
      zoom.set(value);
      pan.set(value === 1 ? {x:0,y:0} : position);
    });
  }
  const imageStyle = () => nativeFit() ?
    {position:"absolute",left:0,top:0,width:"100%",height:"100%",objectFit:"contain",pointerEvents:"none"} as const :
    {position:"absolute",flexShrink:0,left:(size().width - width()) / 2 + offset().x,top:(size().height - height()) / 2 + offset().y,
      width:width(),height:height(),objectFit:"contain",rotate:quarter() * 90,pointerEvents:"none"} as const;
  async function tryAnimation(failedStill = false) {
    const expected = phase();
    const available = !!props.animated && await animationAvailable(fileURLToPath(props.animated),
      () => live && phase() === expected, !failedStill);
    if (live && phase() === expected) transition(failedStill ? "stillError" : "enhance",available);
  }
  function transition(event:Parameters<typeof imagePhase>[1], available = !!props.animated) {
    if (!live || broken()) return;
    phase.set(imagePhase(phase(),event,available));
    if (broken()) props.onError();
  }
  function ready() {
    if (!live || loaded() || broken()) return;
    loaded.set(true);
    props.onReady();
    controlsFrame = requestAnimationFrame(() => {
      if (!live) return;
      controls.set(true);
      if (phase() === "still" && props.animated) void tryAnimation();
    });
  }
  async function copy() {
    if (!loaded() || broken()) return;
    try {
      let src = props.src;
      if (src.startsWith("file:")) {
        const ext = /[.]([a-z]+)$/i.exec(src)?.[1];
        const bytes = await readFile(fileURLToPath(src));
        if (!live || bytes.length > 12 * 1024 * 1024) throw Error();
        src = "data:image/" + (ext === "jpg" ? "jpeg" : ext) + ";base64," + Buffer.from(bytes).toString("base64");
      } else if (src.startsWith("data:image/svg+xml,")) {
        const canvas = new OffscreenCanvas(props.width, props.height);
        canvas.getContext("2d").drawImage(src, 0, 0, props.width, props.height);
        const image = await canvas.convertToBlob({scale:1});
        src = "data:image/png;base64," + Buffer.from(await image.arrayBuffer()).toString("base64");
      }
      if (!live) return;
      await Clipboard.writeImage(src);
      if (live) props.onFeedback(zh ? "图像已复制" : "Image copied");
    } catch { if (live) props.onFeedback(zh ? "无法复制此图像" : "Couldn’t copy this image"); }
  }
  effect(() => props.keyboard() ? keymap.bind("mod+c", () => void copy(), {when:"always",overFocused:true}) : undefined);
  return <View style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",backgroundColor:palette.imageCanvas,overflow:"hidden"}}>
    <View style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",overflow:"hidden"}}>
    <View focusable={false} style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",cursor:canPan() ? "grab" : "default"}}
      onLayout={({bounds}) => size.set(bounds.size)}
      onWheel={e => { if (e.delta.y) zoomBy(Math.exp(-Math.sign(e.delta.y) * Math.min(0.45, Math.abs(e.delta.y) *
        (e.deltaMode === "lines" ? 0.18 : 0.009)))); }}
      onPress={e => {
        if (e.clickCount !== 2) return;
        if (actual() || zoom() !== 1) reset();
        else actual.set(true);
      }}
      onPressDown={e => { if (canPan()) pointer = e.pagePosition; }}
      onPressUp={() => { pointer = undefined; }}
      onMouseLeave={() => { pointer = undefined; }}
      onMouseMove={e => {
        if (!pointer || e.pressedButton !== "left") { pointer = undefined; return; }
        const p = offset(), next = e.pagePosition;
        pan.set({x:p.x + next.x - pointer.x,y:p.y + next.y - pointer.y});
        pointer = next;
      }}>
      <If when={broken()}><PreviewStatus name="SVG" size="" reason={zh ? "无法显示图像，请查看源码。" : "The image couldn’t be displayed. View its source."}/></If>
      <If when={phase() === "still" || phase() === "warming" || phase() === "poster"}>
        <Image src={props.src} fadeDuration={props.animated && !reduceMotion() ? motion.reveal : 0} style={imageStyle()}
          onLoad={ready} onError={() => { void tryAnimation(true); }}/>
      </If>
      <If when={phase() === "warming" || phase() === "playing" || phase() === "animationOnly"}>
        <Image src={props.animated!} fadeDuration={0}
          style={{...imageStyle(),opacity:phase() === "warming" ? 0 : 1}}
          onLoad={() => { transition("animationLoad"); ready(); }} onError={() => transition("animationError")}/>
      </If>
    </View>
    {controls() && !broken() ? <View role="toolbar" onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
      style={{position:"absolute",bottom:space.sm,left:space.sm,flexDirection:"row",alignItems:"center",gap:space.xs}}>
      <ChromeButton icon="zoomOut" label={zh ? "缩小" : "Zoom out"} scrim disabled={scale() <= fit()} onPress={() => zoomBy(1 / 1.25)}/>
      <ChromeButton icon="zoomIn" label={zh ? "放大" : "Zoom in"} scrim disabled={scale() >= fit() * 8} onPress={() => zoomBy(1.25)}/>
      <ChromeButton icon="fit" label={zh ? "自适应" : "Fit image"} scrim disabled={!actual() && zoom() === 1} onPress={reset}/>
      <ChromeButton icon="rotate" label={zh ? "旋转 90°" : "Rotate 90°"} scrim
        onPress={() => batch(() => { quarter.update(value => (value + 1) % 4); pan.set({x:0,y:0}); })}/>
      <ChromeButton icon="copy" label={zh ? "复制图像" : "Copy image"} shortcut="Ctrl+C" scrim disabled={!loaded()} onPress={() => void copy()}/>
      {actual() || zoom() !== 1 ? <Text style={{backgroundColor:palette.floatingControl,color:palette.fg,
        paddingHorizontal:space.sm,paddingVertical:space.xs,fontSize:type.chrome}}>
        {String(actual() ? 100 : Math.round(scale() * (win.state()?.scaleFactor ?? 1) * props.width / pixelWidth * 100)) + "%"}
      </Text> : null}
    </View> : null}
    </View>
    {props.font ? <View style={{minHeight:fontFooterHeight * (props.scale ?? 1),flexShrink:0,justifyContent:"center",flexDirection:"column",width:"100%",paddingHorizontal:space.md * (props.scale ?? 1),paddingVertical:space.sm * (props.scale ?? 1),
      borderTopWidth:1,borderColor:palette.line,backgroundColor:palette.canvas}}>
      <Text style={{color:palette.fg,fontSize:type.body * (props.scale ?? 1),fontWeight:"600"}}>{props.font.name}</Text>
      <Text style={{color:palette.secondary,fontSize:type.chrome * (props.scale ?? 1)}}>
        {props.font.family} · {zh ? "字重 " : "Weight "}{props.font.weight} · {zh ?
          ({normal:"常规",italic:"斜体",oblique:"倾斜"}[props.font.style] ?? props.font.style) : props.font.style}
        {props.font.hasCjk ? "" : zh ? " · 中文样本使用替代字体" : " · Chinese sample uses a fallback font"}
      </Text>
    </View> : null}
  </View>;
}
