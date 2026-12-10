import { Image, Text, View, effect, reduceMotion, signal, untracked, windowSize } from "nsh";
import { Button, Toggle, ToggleGroup, Tooltip } from "nsh/base";
import type { OverviewSort } from "../preview-preferences";
import type { Direction, ExplorerSelection } from "../preview-interaction";
import { chrome, motion, radius, shortcuts, space, type } from "./preview-theme";
import { palette } from "./preview-colors";

const icons = {
  folder: '<path d="M20 20H4a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2h4l2 2h10a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2Z"/>',
  open: '<path d="M13 5h6v6m0-6-9 9m0-8H5v13h13v-5"/>',
  edit: '<path d="m13.5 6.5 4 4M4 20l4-.8L20 7l-4-4L4 15z"/>',
  preview: '<path d="M2 12s3.6-6 10-6 10 6 10 6-3.6 6-10 6S2 12 2 12Z"/><circle cx="12" cy="12" r="2.5"/>',
  pin: '<path d="M16 9V4l1-1H7l1 1v5l-3 3v2h14v-2zM12 14v7"/>',
  unpin: '<path d="M12 3h5l-1 1v5l3 3v2h-2M7 3l1 1v5l-3 3v2h9m-2 0v7M3 3l18 18"/>',
  file: '<path d="M13 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V9Z"/><path d="M13 2v7h7"/>',
  lock: '<rect x="5" y="11" width="14" height="10" rx="2"/><path d="M8 11V7a4 4 0 0 1 8 0v4"/>',
  previous: '<path d="m15 18-6-6 6-6"/>',
  next: '<path d="m9 18 6-6-6-6"/>',
  disclosureDown: '<path d="m6 9 6 6 6-6"/>',
  ascending: '<path d="M12 19V5m-6 6 6-6 6 6"/>',
  descending: '<path d="M12 5v14m-6-6 6 6 6-6"/>',
  close: '<path d="m6 6 12 12M18 6 6 18"/>',
  fullScreen: '<path d="M8 3H5a2 2 0 0 0-2 2v3m18 0V5a2 2 0 0 0-2-2h-3M3 16v3a2 2 0 0 0 2 2h3m8 0h3a2 2 0 0 0 2-2v-3"/>',
  windowed: '<path d="M8 3v3a2 2 0 0 1-2 2H3m18 0h-3a2 2 0 0 1-2-2V3M3 16h3a2 2 0 0 1 2 2v3m8 0v-3a2 2 0 0 1 2-2h3"/>',
  outline: '<path d="M4 6h16M8 12h12M8 18h12"/>',
  text: '<path d="M4 7V4h16v3M12 4v16m-4 0h8"/>',
  play: '<path d="m9 5 10 7-10 7Z"/>',
  pause: '<path d="M9 5v14m6-14v14"/>',
  volume: '<path d="M11 5 6 9H3v6h3l5 4Zm4 4a4 4 0 0 1 0 6m3-9a8 8 0 0 1 0 12"/>',
  mute: '<path d="M11 5 6 9H3v6h3l5 4Zm5 5 5 5m0-5-5 5"/>',
  audio: '<path d="M3 11v2m3-5v8m3-12v16m3-18v20m3-18v16m3-12v8m3-5v2"/>',
  top: '<path d="M4 4h16M8 12l4-4 4 4m-4-4v12"/>',
  hideBar: '<path d="M4 5h16m-16 3h16M9 15l3 3 3-3"/>',
  showBar: '<path d="M4 5h16m-16 3h16m-11 9 3-3 3 3"/>',
  zoomIn: '<circle cx="10" cy="10" r="6"/><path d="m15 15 5 5M7 10h6m-3-3v6"/>',
  zoomOut: '<circle cx="10" cy="10" r="6"/><path d="m15 15 5 5M7 10h6"/>',
  fit: '<path d="M9 4H4v5m11-5h5v5M4 15v5h5m11-5v5h-5"/>',
  rotate: '<path d="M19 10a7 7 0 1 0-1 7m2-13v6h-6"/>',
  copy: '<rect x="8" y="8" width="12" height="12" rx="2"/><path d="M16 8V6a2 2 0 0 0-2-2H6a2 2 0 0 0-2 2v8a2 2 0 0 0 2 2h2"/>',
  update: '<path d="M12 3v12m-5-5 5 5 5-5M4 17v3h16v-3"/>',
  locate: '<circle cx="12" cy="12" r="6"/><circle cx="12" cy="12" r="2"/><path d="M12 2v4m0 12v4M2 12h4m12 0h4"/>',
};
type IconName = keyof typeof icons;
const glyphs = new Map<string, string>();
function glyph(name: IconName, color: string) {
  const key = name + color;
  const cached = glyphs.get(key);
  if (cached) return cached;
  const src = "data:image/svg+xml," + encodeURIComponent(
    `<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="${color}" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">${icons[name]}</svg>`);
  glyphs.set(key, src);
  return src;
}

export function Icon(props: { name: IconName; size?: number }) {
  return <Image src={glyph(props.name,palette.fg)} accessibilityElementsHidden style={{width:props.size ?? 16,height:props.size ?? 16}}/>;
}

const controlStyle = {
  width:chrome.control, height:chrome.control, padding:0, borderRadius:radius.control, flexShrink:1,
  alignItems:"center", justifyContent:"center",
} as const;
const hoverStyle = () => ({backgroundColor:palette.hover});
const pressedStyle = () => ({backgroundColor:palette.pressed});
const focusStyle = () => ({outlineColor:palette.focus,outlineStyle:"solid",outlineWidth:2,outlineOffset:1} as const);

function Hint(props: { label: string; shortcut: string }) {
  return <Tooltip placement="bottom" delay={0}
    style={{flexDirection:"row",alignItems:"center",gap:space.sm,backgroundColor:palette.popup,
      borderRadius:radius.control,paddingHorizontal:space.sm,paddingVertical:space.xs}}>
    <Text style={{fontSize:type.small,color:palette.fg}}>{props.label}</Text>
    <Text style={{fontSize:type.small,color:palette.secondary}}>{props.shortcut}</Text>
  </Tooltip>;
}

export function ChromeButton(props: { label: string; icon: IconName; shortcut?: string; scrim?: boolean;
  disabled?: boolean; primary?: boolean; selected?: boolean; onPress?: () => void }) {
  return <Button accessibilityLabel={props.label} accessibilityHint={props.shortcut} onPress={props.onPress} disabled={props.disabled}
    selected={props.selected}
    tooltip={<Hint label={props.label} shortcut={props.shortcut ?? ""}/>}
    style={{...controlStyle,backgroundColor:props.selected ? palette.selected : props.primary ? palette.line :
      props.scrim ? palette.floatingControl : palette.transparent}}
    disabledStyle={{opacity:0.45}}
    hoverStyle={props.selected ? {backgroundColor:palette.selected} : hoverStyle()}
    activeStyle={pressedStyle()} focusVisibleStyle={focusStyle()}>
    <Icon name={props.icon}/>
  </Button>;
}

export function ChromeTextButton(props: {label:string; onPress:() => void; disabled?:boolean; scale?:number}) {
  const n = (size:number) => size * (props.scale ?? 1);
  return <Button onPress={props.onPress} disabled={props.disabled} accessibilityLabel={props.label}
    style={{...controlStyle,width:undefined,height:n(chrome.control),paddingHorizontal:n(space.sm)}}
    hoverStyle={hoverStyle()} activeStyle={pressedStyle()} focusVisibleStyle={focusStyle()} disabledStyle={{opacity:0.45}}>
    <Text style={{color:palette.fg,fontSize:n(type.chrome),numberOfLines:1}}>{props.label}</Text>
  </Button>;
}

export function OverviewSortControl(props:{sort:OverviewSort | null; zh:boolean; scale:number; onSort:(sort:OverviewSort) => void}) {
  const n = (size:number) => size * props.scale;
  const segment = (key:OverviewSort["key"], label:string) => {
    const selected = () => props.sort?.key === key;
    return <Toggle pressed={selected()} pressedStyle={{backgroundColor:palette.selected}}
      accessibilityLabel={selected() ? label + (props.sort?.asc ?
        (props.zh ? "，升序" : ", ascending") : (props.zh ? "，降序" : ", descending")) : label}
      onChange={() => props.onSort({key,asc:selected() ? !props.sort?.asc : key === "name"})}
      style={{flexDirection:"row",alignItems:"center",height:n(24),gap:n(space.xs),paddingHorizontal:n(space.xs + 2),
        borderRadius:radius.control}} hoverStyle={selected() ? {backgroundColor:palette.selected} : hoverStyle()}
        activeStyle={pressedStyle()} focusVisibleStyle={focusStyle()}>
      <Text style={{fontSize:n(type.small),color:palette.fg,numberOfLines:1}}>{label}</Text>
      {selected() ? <Icon name={props.sort?.asc ? "ascending" : "descending"} size={n(11)}/> : null}
    </Toggle>;
  };
  return <ToggleGroup style={{flexDirection:"row",alignItems:"center",flexShrink:0,padding:2,
    borderWidth:1,borderColor:palette.line,borderRadius:radius.control + 2,backgroundColor:palette.codeBlock}}>
    {segment("name",props.zh ? "名称" : "Name")}
    {segment("size",props.zh ? "大小" : "Size")}
    {segment("modified",props.zh ? "修改时间" : "Modified")}
  </ToggleGroup>;
}

export type OutlineAction = { isOpen: () => boolean; toggle: () => void };

export function PreviewChrome(props: {
  name: string; size: string; zh: boolean; image: boolean; openable: boolean; folder?: boolean; locatable?: boolean;
  visible: boolean;
  autoHide: boolean; switchable: boolean; source: boolean; sourceLabel?: string; pinned:boolean; update:string;
  outline?: OutlineAction | null;
  fullScreen?: boolean; onToggleFullScreen?: () => void;
  explorerSelection?: ExplorerSelection; onNavigate?: (direction: Direction) => void;
  onActionFocus: (focused: boolean) => void;
  onToggleAutoHide: () => void; onFileAction: () => void; onToggleSource: () => void; onClose: () => void;
  onPin:() => void; onLocate:() => void; onUpdate:() => void;
}) {
  const fileAction = () => props.folder && props.openable ? (props.zh ? "打开文件夹" : "Open folder") :
    props.openable ? (props.zh ? "打开文件" : "Open file") : (props.zh ? "定位文件" : "Locate file");
  const legacyAction = () => props.openable || props.locatable !== false;
  const mode = () => props.source ? (props.zh ? "预览" : "Preview") : props.sourceLabel ?? (props.zh ? "编辑" : "Edit");
  const pin = () => props.autoHide ? (props.zh ? "固定顶部栏" : "Pin top bar")
    : (props.zh ? "自动隐藏顶部栏" : "Auto-hide top bar");
  const scrim = () => props.image && !props.visible;
  const right = space.sm;
  const actionCount = () => 3 + Number(Boolean(props.onToggleFullScreen)) + Number(legacyAction()) +
    Number(Boolean(props.locatable && props.openable)) + Number(props.switchable) + Number(Boolean(props.update)) +
    (props.explorerSelection ? 2 : 0);
  const actionGap = () => Math.max(0,Math.min(space.xs,Math.floor((windowSize().width - 2 * right -
    actionCount() * chrome.control) / (actionCount() - 1))));
  const actionSpace = () => Math.min(windowSize().width - right,actionCount() * chrome.control + actionCount() * actionGap());
  const titleWidth = () => windowSize().width - right - actionSpace();
  const compactTitle = () => props.explorerSelection ? titleWidth() < 6 * chrome.control :
    Boolean(props.outline) && titleWidth() < 4 * chrome.control;
  const barMounted = signal(false);
  effect(() => {
    if (props.visible) {
      barMounted.set(true);
    } else if (untracked(barMounted)) {
      if (reduceMotion()) {
        barMounted.set(false);
        return;
      }
      // Keep the animation shell, not the blur and its children, while idle.
      const timer = setTimeout(() => barMounted.set(false), motion.hide + motion.frameMargin);
      return () => clearTimeout(timer);
    }
  });
  return <>
    <View desktop={{windowDrag:!props.fullScreen && !props.visible}} accessibilityElementsHidden
      style={{position:"absolute",top:0,left:0,right:right + actionSpace(),height:12,zIndex:2,
        pointerEvents:props.visible ? "none" : "auto"}}/>
    <View accessibilityElementsHidden={!props.visible}
      style={{position:"absolute",top:0,left:0,right:0,height:chrome.height,overflow:"hidden",zIndex:2,
        pointerEvents:props.visible ? "box-none" : "none",
        opacity:props.visible ? 1 : 0,
        transitionProperty:"opacity",
        transitionDuration:reduceMotion() ? 0 : props.visible ? motion.reveal : motion.hide,
        transitionTimingFunction:props.visible ? motion.easeOut : motion.easeIn}}>
      <If when={barMounted()}>
        <View accessibilityElementsHidden style={{position:"absolute",top:0,bottom:0,left:0,right:0,
          pointerEvents:"none",backgroundColor:props.autoHide ? undefined : palette.canvas,
          backgroundImage:!props.autoHide ? undefined : "linear-gradient(180deg, " + palette.frosted + ", " + palette.frostedFade + ")",
          backdropFilter:!props.autoHide ? undefined : `blur(${chrome.blur}px)`,
          borderBottomWidth:1,borderColor:palette.glassEdge}}/>
        <View desktop={{windowDrag:!props.fullScreen && props.visible}}
          style={{position:"absolute",top:0,bottom:0,left:0,right:right + actionSpace(),
            flexDirection:"row",alignItems:"center",paddingLeft:compactTitle() ? space.xs : space.lg,
            gap:compactTitle() ? Math.max(0, Math.min(space.xs, (titleWidth() - chrome.control - space.xs) / 2)) : space.md}}>
          <Text style={{fontSize:type.chrome,fontWeight:"600",color:palette.fg,flexShrink:1,minWidth:0,
            numberOfLines:1,textOverflow:"ellipsis-middle"}}>{props.name}</Text>
          <If when={props.explorerSelection}>{selection =>
            <Text accessibilityLabel={props.zh ? `第 ${selection().position} 项，共 ${selection().count} 项` :
              `${selection().position} of ${selection().count} selected files`} style={{fontSize:type.small,
              color:palette.fg,flexShrink:0,numberOfLines:1}}>{`${selection().position}/${selection().count}`}</Text>
          }</If>
          {!props.explorerSelection || !compactTitle() ? <Text style={{fontSize:type.small,color:palette.secondary,
            flexShrink:compactTitle() ? 1 : 0,minWidth:compactTitle() ? 0 : undefined,numberOfLines:1}}>{props.size}</Text> : null}
          <If when={props.outline}>{outline =>
            <View desktop={{windowDrag:false}} style={{flexShrink:0}}
              onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}>
              <ChromeButton icon="outline" label={props.zh ? "大纲" : "Outline"}
                selected={outline().isOpen()} onPress={() => outline().toggle()}/>
            </View>
          }</If>
        </View>
      </If>
    </View>
    <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
      style={{position:"absolute",zIndex:3,top:(chrome.height - chrome.control) / 2,right,
        maxWidth:Math.max(1,windowSize().width - 2 * right),flexDirection:"row",gap:actionGap(),pointerEvents:"box-none"}}>
      <If when={props.explorerSelection}>
        <ChromeButton label={props.zh ? "上一个选中文件" : "Previous selected file"} icon="previous"
          shortcut="Alt+←" scrim={scrim()} onPress={() => props.onNavigate?.("previous")}/>
        <ChromeButton label={props.zh ? "下一个选中文件" : "Next selected file"} icon="next"
          shortcut="Alt+→" scrim={scrim()} onPress={() => props.onNavigate?.("next")}/>
      </If>
      {props.update ? <ChromeButton label={props.zh ? "新版本 v" + props.update : "New version v" + props.update}
        icon="update" scrim={scrim()} onPress={props.onUpdate}/> : null}
      {props.switchable ? <ChromeButton label={mode()} icon={props.source ? "preview" : props.sourceLabel ? "text" : "edit"}
        shortcut={shortcuts.edit.label} scrim={scrim()} onPress={props.onToggleSource}/> : null}
      {legacyAction() ? <ChromeButton label={fileAction()} icon={props.openable ? "open" : "locate"} shortcut={shortcuts.file.label}
        scrim={scrim()} onPress={props.onFileAction}/> : null}
      {props.locatable && props.openable ? <ChromeButton label={props.zh ? "定位文件" : "Locate file"} icon="locate"
        scrim={scrim()} onPress={props.onLocate}/> : null}
      <ChromeButton label={pin()} icon={props.autoHide ? "showBar" : "hideBar"} shortcut={shortcuts.autoHide.label}
        scrim={scrim()} onPress={props.onToggleAutoHide}/>
      <ChromeButton label={props.pinned ? (props.zh ? "取消窗口置顶" : "Unpin window") : (props.zh ? "窗口置顶" : "Always on top")}
        icon={props.pinned ? "pin" : "unpin"} selected={props.pinned} shortcut={shortcuts.pin.label}
        scrim={scrim()} onPress={props.onPin}/>
      {props.onToggleFullScreen ? <ChromeButton icon={props.fullScreen ? "windowed" : "fullScreen"}
        label={props.fullScreen ? (props.zh ? "退出全屏" : "Exit full screen") : (props.zh ? "进入全屏" : "Enter full screen")}
        shortcut={shortcuts.fullScreen.label} scrim={scrim()} onPress={props.onToggleFullScreen}/> : null}
      {/* The frameless host keeps native resize/close shortcuts without drawing a second caption button. */}
      <ChromeButton label={props.zh ? "关闭" : "Close"} icon="close" shortcut="Esc / Alt+F4"
        scrim={scrim()} onPress={props.onClose}/>
    </View>
  </>;
}

export function PreviewNotice(props: { label: string; warning?: boolean; docked?: boolean;
  actions?: {label:string; onPress:() => void}[]; onActionFocus?: (focused:boolean) => void;
  dismissLabel?:string; onDismiss?:() => void }) {
  if (props.onDismiss) return <View onFocusIn={() => props.onActionFocus?.(true)} onFocusOut={() => props.onActionFocus?.(false)}
    style={{position:"absolute",bottom:space.md,right:space.md,left:space.md,zIndex:1,
      flexDirection:"column",alignItems:"flex-end",pointerEvents:"box-none"}}>
    <Button onPress={props.onDismiss} accessibilityLabel={props.label} accessibilityHint={props.dismissLabel}
      style={{maxWidth:"80%",flexDirection:"row",alignItems:"center",gap:space.sm,paddingVertical:space.xs,paddingHorizontal:space.sm,
        backgroundColor:palette.floatingControl,borderWidth:1,borderColor:palette.glassEdge,borderRadius:radius.control}}
      hoverStyle={hoverStyle()} activeStyle={pressedStyle()} focusVisibleStyle={focusStyle()}>
      <Text accessibilityLiveRegion="polite" style={{flexShrink:1,minWidth:0,fontSize:type.chrome,color:palette.fg}}>{props.label}</Text>
      <Icon name="close" size={13}/>
    </Button>
  </View>;
  return <View accessibilityLiveRegion={props.warning ? "assertive" : "polite"}
    role={props.warning ? "alert" : undefined}
    style={props.docked
      ? {flexDirection:"column",width:"100%",paddingHorizontal:space.md,paddingBottom:space.md,alignItems:"flex-end",pointerEvents:props.actions ? "box-none" : "none"}
      : {position:"absolute",flexDirection:"column",zIndex:1,bottom:space.md,left:space.md,right:space.md,alignItems:"flex-end",pointerEvents:"none"}}>
    <View onFocusIn={() => props.onActionFocus?.(true)} onFocusOut={() => props.onActionFocus?.(false)}
      style={{maxWidth:"100%",paddingVertical:space.xs,paddingHorizontal:space.sm,
      flexDirection:"row",alignItems:"center",flexWrap:"wrap",gap:space.xs,
      backgroundColor:props.warning ? palette.warningSurface : palette.notice,
      borderWidth:1,borderColor:props.warning ? palette.warningLine : palette.line,borderRadius:radius.control}}>
      <Text style={{maxWidth:"100%",flexShrink:1,fontSize:type.chrome,color:props.warning ? palette.warning : palette.fg}}>{props.label}</Text>
      <Each of={props.actions ?? []} key={action => action.label}>
        {action => <ChromeTextButton label={action().label} onPress={() => action().onPress()}/>}
      </Each>
    </View>
  </View>;
}

export function PreviewStatus(props: { name: string; size: string; reason: string; detail?: string }) {
  return <View style={{flex:1,width:"100%",flexDirection:"column",justifyContent:"center",paddingTop:chrome.height,paddingBottom:space.md,
    paddingHorizontal:space.lg}}>
    <View style={{width:"100%",flexDirection:"column",gap:space.xs,padding:space.md,backgroundColor:palette.notice,
      borderWidth:1,borderColor:palette.line,borderRadius:radius.control}}>
      <View style={{flexDirection:"row",alignItems:"center",gap:space.md}}>
        <Text style={{fontSize:type.body,fontWeight:"600",color:palette.fg,flexShrink:1,minWidth:0,
          numberOfLines:1,textOverflow:"ellipsis-middle"}}>{props.name}</Text>
        <Text style={{fontSize:type.chrome,color:palette.secondary,flexShrink:0}}>{props.size}</Text>
      </View>
      <Text style={{fontSize:type.body,color:palette.warning}}>{props.reason}</Text>
      {props.detail ? <Text style={{fontSize:type.chrome,color:palette.fg}}>{props.detail}</Text> : null}
    </View>
  </View>;
}
