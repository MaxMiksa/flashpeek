import { Image, Text, View, effect, reduceMotion, signal, untracked } from "nsh";
import { Button, Tooltip } from "nsh/base";
import { chrome, motion, palette, radius, shortcuts, space, type } from "./preview-theme";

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
  close: '<path d="m6 6 12 12M18 6 6 18"/>',
  outline: '<path d="M4 6h16M8 12h12M8 18h12"/>',
  text: '<path d="M4 7V4h16v3M12 4v16m-4 0h8"/>',
  play: '<path d="m9 5 10 7-10 7Z"/>',
  pause: '<path d="M9 5v14m6-14v14"/>',
  volume: '<path d="M11 5 6 9H3v6h3l5 4Zm4 4a4 4 0 0 1 0 6m3-9a8 8 0 0 1 0 12"/>',
  mute: '<path d="M11 5 6 9H3v6h3l5 4Zm5 5 5 5m0-5-5 5"/>',
  audio: '<path d="M3 11v2m3-5v8m3-12v16m3-18v20m3-18v16m3-12v8m3-5v2"/>',
};
type IconName = keyof typeof icons;
const glyphs = Object.fromEntries(Object.entries(icons).map(([key, path]) => [key,
  "data:image/svg+xml," + encodeURIComponent(
    `<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="${palette.fg}" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">${path}</svg>`),
])) as Record<IconName, string>;

export function Icon(props: { name: IconName; size?: number }) {
  return <Image src={glyphs[props.name]} accessibilityElementsHidden style={{width:props.size ?? 16,height:props.size ?? 16}}/>;
}

const controlStyle = {
  width:chrome.control, height:chrome.control, borderRadius:radius.control,
  alignItems:"center", justifyContent:"center",
} as const;
const hoverStyle = {backgroundColor:palette.hover};
const pressedStyle = {backgroundColor:palette.pressed};
const focusStyle = {outlineColor:palette.focus,outlineStyle:"solid",outlineWidth:2,outlineOffset:1} as const;

function Hint(props: { label: string; shortcut: string }) {
  return <Tooltip placement="bottom" delay={0}
    style={{flexDirection:"row",alignItems:"center",gap:space.sm,backgroundColor:palette.popup,
      borderRadius:radius.control,paddingHorizontal:space.sm,paddingVertical:space.xs}}>
    <Text style={{fontSize:type.small,color:palette.fg}}>{props.label}</Text>
    <Text style={{fontSize:type.small,color:palette.secondary}}>{props.shortcut}</Text>
  </Tooltip>;
}

export function ChromeButton(props: { label: string; icon: IconName; shortcut?: string; scrim?: boolean;
  disabled?: boolean; primary?: boolean; onPress?: () => void }) {
  return <Button accessibilityLabel={props.label} accessibilityHint={props.shortcut} onPress={props.onPress} disabled={props.disabled}
    tooltip={<Hint label={props.label} shortcut={props.shortcut ?? ""}/>}
    style={{...controlStyle,backgroundColor:props.primary ? palette.line : props.scrim ? palette.floatingControl : palette.transparent}}
    disabledStyle={{opacity:0.45}}
    hoverStyle={hoverStyle} activeStyle={pressedStyle} focusVisibleStyle={focusStyle}>
    <Icon name={props.icon}/>
  </Button>;
}

export function PreviewChrome(props: {
  name: string; size: string; zh: boolean; image: boolean; openable: boolean; folder?: boolean;
  visible: boolean;
  autoHide: boolean; markdownEditable: boolean; source: boolean;
  onActionFocus: (focused: boolean) => void;
  onToggleAutoHide: () => void; onFileAction: () => void; onToggleSource: () => void; onClose: () => void;
}) {
  const fileAction = props.folder && props.openable ? (props.zh ? "打开文件夹" : "Open folder") :
    props.openable ? (props.zh ? "打开文件" : "Open file") : (props.zh ? "定位文件" : "Show file");
  const fileIcon = props.openable ? "open" : "folder";
  const mode = () => props.source ? (props.zh ? "预览" : "Preview") : (props.zh ? "编辑" : "Edit");
  const pin = () => props.autoHide ? (props.zh ? "固定顶部栏" : "Pin top bar")
    : (props.zh ? "自动隐藏顶部栏" : "Auto-hide top bar");
  const scrim = () => props.image && !props.visible;
  const right = space.sm;
  const actionSpace = (props.markdownEditable ? 4 : 3) * (chrome.control + space.xs);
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
    <View accessibilityElementsHidden={!props.visible}
      style={{position:"absolute",top:0,left:0,right:0,height:chrome.height,zIndex:2,
        pointerEvents:props.visible ? "box-none" : "none",
        opacity:props.visible ? 1 : 0,
        transitionProperty:"opacity",
        transitionDuration:reduceMotion() ? 0 : props.visible ? motion.reveal : motion.hide,
        transitionTimingFunction:props.visible ? motion.easeOut : motion.easeIn}}>
      <If when={barMounted()}>
        <View accessibilityElementsHidden style={{position:"absolute",top:0,bottom:0,left:0,right:0,
          pointerEvents:"none",backgroundColor:palette.frosted,backdropFilter:`blur(${chrome.blur}px)`,
          borderBottomWidth:1,borderColor:palette.glassEdge}}/>
        <View desktop={{windowDrag:props.visible}}
          style={{position:"absolute",top:0,bottom:0,left:0,right:right + actionSpace,
            flexDirection:"row",alignItems:"center",paddingLeft:space.lg,gap:space.md}}>
          <Text style={{fontSize:type.chrome,fontWeight:"600",color:palette.fg,flexShrink:1,minWidth:0,
            numberOfLines:1,textOverflow:"ellipsis-middle"}}>{props.name}</Text>
          <Text style={{fontSize:type.small,color:palette.secondary,flexShrink:0,numberOfLines:1}}>{props.size}</Text>
        </View>
      </If>
    </View>
    <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
      style={{position:"absolute",zIndex:3,top:(chrome.height - chrome.control) / 2,right,
        flexDirection:"row",gap:space.xs,pointerEvents:"box-none"}}>
      {props.markdownEditable ? <ChromeButton label={mode()} icon={props.source ? "preview" : "edit"}
        shortcut={shortcuts.edit.label} scrim={scrim()} onPress={props.onToggleSource}/> : null}
      <ChromeButton label={fileAction} icon={fileIcon} shortcut={shortcuts.file.label}
        scrim={scrim()} onPress={props.onFileAction}/>
      <ChromeButton label={pin()} icon={props.autoHide ? "pin" : "unpin"} shortcut={shortcuts.autoHide.label}
        scrim={scrim()} onPress={props.onToggleAutoHide}/>
      {/* The frameless host keeps native resize/close shortcuts without drawing a second caption button. */}
      <ChromeButton label={props.zh ? "关闭" : "Close"} icon="close" shortcut="Esc / Alt+F4"
        scrim={scrim()} onPress={props.onClose}/>
    </View>
  </>;
}

export function PreviewNotice(props: { label: string; warning?: boolean; docked?: boolean }) {
  return <View accessibilityLiveRegion={props.warning ? "assertive" : "polite"}
    role={props.warning ? "alert" : undefined}
    style={props.docked
      ? {paddingHorizontal:space.md,paddingBottom:space.md,alignItems:"flex-end",pointerEvents:"none"}
      : {position:"absolute",zIndex:1,bottom:space.md,left:space.md,right:space.md,alignItems:"flex-end",pointerEvents:"none"}}>
    <View style={{maxWidth:"100%",paddingVertical:space.xs,paddingHorizontal:space.sm,
      backgroundColor:props.warning ? palette.warningSurface : palette.notice,
      borderWidth:1,borderColor:props.warning ? palette.warningLine : palette.line,borderRadius:radius.control}}>
      <Text style={{fontSize:type.chrome,color:props.warning ? palette.warning : palette.fg}}>{props.label}</Text>
    </View>
  </View>;
}

export function PreviewStatus(props: { name: string; size: string; reason: string }) {
  return <View style={{flex:1,justifyContent:"center",paddingTop:chrome.height,paddingBottom:space.md,
    paddingHorizontal:space.lg}}>
    <View style={{gap:space.xs,padding:space.md,backgroundColor:palette.notice,
      borderWidth:1,borderColor:palette.line,borderRadius:radius.control}}>
      <View style={{flexDirection:"row",alignItems:"center",gap:space.md}}>
        <Text style={{fontSize:type.body,fontWeight:"600",color:palette.fg,flexShrink:1,minWidth:0,
          numberOfLines:1,textOverflow:"ellipsis-middle"}}>{props.name}</Text>
        <Text style={{fontSize:type.chrome,color:palette.secondary,flexShrink:0}}>{props.size}</Text>
      </View>
      <Text style={{fontSize:type.body,color:palette.warning}}>{props.reason}</Text>
    </View>
  </View>;
}
