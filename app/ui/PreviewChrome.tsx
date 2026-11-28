import { Image, Text, View, effect, reduceMotion, signal, untracked } from "nsh";
import { Button, Menu, MenuItem, Tooltip } from "nsh/base";
import { chrome, motion, palette, radius, space, type } from "./preview-theme";

const icons = {
  more: '<circle cx="5" cy="12" r="1"/><circle cx="12" cy="12" r="1"/><circle cx="19" cy="12" r="1"/>',
  folder: '<path d="M20 20H4a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2h4l2 2h10a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2Z"/>',
  open: '<path d="M13 5h6v6m0-6-9 9m0-8H5v13h13v-5"/>',
  edit: '<path d="m13.5 6.5 4 4M4 20l4-.8L20 7l-4-4L4 15z"/>',
  preview: '<path d="M2 12s3.6-6 10-6 10 6 10 6-3.6 6-10 6S2 12 2 12Z"/><circle cx="12" cy="12" r="2.5"/>',
  check: '<path d="m5 12 4 4L19 6"/>',
};
type IconName = keyof typeof icons;
const glyphs = Object.fromEntries(Object.entries(icons).map(([key, path]) => [key,
  "data:image/svg+xml," + encodeURIComponent(
    `<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="${palette.fg}" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">${path}</svg>`),
])) as Record<IconName, string>;

function Icon(props: { name: IconName }) {
  return <Image src={glyphs[props.name]} accessibilityElementsHidden style={{width:16,height:16}}/>;
}

const controlStyle = {
  width:chrome.control, height:chrome.control, borderRadius:radius.control,
  alignItems:"center", justifyContent:"center",
} as const;
const hoverStyle = {backgroundColor:palette.hover};
const pressedStyle = {backgroundColor:palette.pressed};
const focusStyle = {outlineColor:palette.focus,outlineStyle:"solid",outlineWidth:2,outlineOffset:1} as const;

function Hint(props: { label: string; disabled?: boolean }) {
  return <Tooltip disabled={props.disabled} placement="bottom" delay={motion.tooltip}
    style={{backgroundColor:palette.popup,borderRadius:radius.control,paddingHorizontal:space.sm,paddingVertical:space.xs}}>
    <Text style={{fontSize:type.small,color:palette.fg}}>{props.label}</Text>
  </Tooltip>;
}

function PreviewMenuItem(props: { label: string; icon?: IconName; shortcut?: string; checked?: boolean; onSelect: () => void }) {
  return <MenuItem onSelect={props.onSelect} checked={props.checked} accessibilityLabel={props.label}
    class="group" indicatorClass="opacity-0 checked:opacity-100"
    indicatorStyle={{width:16,height:16}}
    indicator={props.checked === undefined ? undefined : <Icon name="check"/>}
    style={{minHeight:32,paddingHorizontal:space.sm,flexDirection:"row",alignItems:"center",gap:space.sm,
      borderRadius:radius.control}}
    hoverStyle={hoverStyle} focusStyle={hoverStyle} activeStyle={pressedStyle}>
    {props.icon ? <Icon name={props.icon}/> : null}
    <Text style={{flex:1,color:palette.fg,fontSize:type.chrome}}>{props.label}</Text>
    {props.shortcut ? <Text style={{color:palette.secondary,fontSize:type.small}}>{props.shortcut}</Text> : null}
  </MenuItem>;
}

export function PreviewChrome(props: {
  name: string; size: string; zh: boolean; image: boolean; openable: boolean;
  visible: boolean; captionRight: number;
  autoHide: boolean; menuOpen: boolean; markdownEditable: boolean; source: boolean;
  onMenuOpen: (open: boolean) => void; onMenuFocus: (focused: boolean) => void;
  onActionFocus: (focused: boolean) => void;
  onToggleAutoHide: () => void; onFileAction: () => void; onToggleSource: () => void;
}) {
  const fileAction = props.openable ? (props.zh ? "打开文件" : "Open file") : (props.zh ? "定位文件" : "Show file");
  const fileIcon = props.openable ? "open" : "folder";
  const more = props.zh ? "更多操作" : "More actions";
  const mode = () => props.source ? (props.zh ? "预览" : "Preview") : (props.zh ? "编辑" : "Edit");
  const right = () => props.captionRight + space.xs;
  const menuEdge = {opacity:0,transform:"translateY(-4px)"};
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
        transform:props.visible ? "translateY(0px)" : `translateY(-${chrome.height + 1}px)`,
        transitionProperty:"transform",
        transitionDuration:reduceMotion() ? 0 : props.visible ? motion.reveal : motion.hide,
        transitionTimingFunction:props.visible ? motion.easeOut : motion.easeIn}}>
      <If when={barMounted()}>
        <View accessibilityElementsHidden style={{position:"absolute",top:0,bottom:0,left:0,right:0,
          pointerEvents:"none",backgroundColor:palette.frosted,backdropFilter:`blur(${chrome.blur}px)`,
          borderBottomWidth:1,borderColor:palette.glassEdge}}/>
        <View style={{flex:1,flexDirection:"row",alignItems:"center",paddingLeft:space.lg,
          paddingRight:right() + chrome.control + space.xs,gap:space.xs,pointerEvents:"box-none"}}>
          <View desktop={{windowDrag:props.visible}}
            style={{flex:1,minWidth:0,height:"100%",flexDirection:"row",alignItems:"center",gap:space.md}}>
            <Text style={{fontSize:type.chrome,fontWeight:"600",color:palette.fg,flexShrink:1,minWidth:0,
              numberOfLines:1,textOverflow:"ellipsis-middle"}}>{props.name}</Text>
            <Text style={{fontSize:type.small,color:palette.secondary,flexShrink:0,numberOfLines:1}}>{props.size}</Text>
          </View>
          <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}>
            <Button accessibilityLabel={fileAction} disabled={!props.visible} onPress={props.onFileAction}
              tooltip={<Hint label={fileAction} disabled={!props.visible || props.menuOpen}/>}
              style={controlStyle} hoverStyle={hoverStyle} activeStyle={pressedStyle} focusVisibleStyle={focusStyle}>
              <Icon name={fileIcon}/>
            </Button>
          </View>
        </View>
      </If>
    </View>
    {props.image ? <View accessibilityElementsHidden
      style={{...controlStyle,position:"absolute",zIndex:3,pointerEvents:"none",
        top:(chrome.height - chrome.control) / 2,right:(chrome.nativeClose - chrome.control) / 2,
        backgroundColor:props.visible ? palette.transparent : palette.floatingControl}}/> : null}
    <View style={{position:"absolute",zIndex:3,top:(chrome.height - chrome.control) / 2,right:right()}}>
      <Menu open={props.menuOpen} onOpenChange={({open}) => props.onMenuOpen(open)}
        placement="bottom" align="end" offset={space.sm}
        popupStyle={{minWidth:206,padding:space.xs,borderRadius:radius.popup,backgroundColor:palette.popup,
          borderWidth:1,borderColor:palette.line,boxShadow:palette.shadow,transitionProperty:"opacity, transform",
          transitionDuration:reduceMotion() ? 0 : motion.menu,transitionTimingFunction:motion.easeOut}}
        popupStartingStyle={menuEdge} popupEndingStyle={menuEdge}
        trigger={<View accessibilityLabel={more} tooltip={<Hint label={more} disabled={props.menuOpen}/>}
          onFocus={() => props.onMenuFocus(true)} onBlur={() => props.onMenuFocus(false)}
          style={{...controlStyle,backgroundColor:props.image && !props.visible ? palette.floatingControl : palette.transparent}}
          hoverStyle={hoverStyle} activeStyle={pressedStyle} focusVisibleStyle={focusStyle} expandedStyle={hoverStyle}>
          <Icon name="more"/>
        </View>}>
        {props.markdownEditable ? <PreviewMenuItem label={mode()} icon={props.source ? "preview" : "edit"}
          shortcut="Ctrl+E" onSelect={props.onToggleSource}/> : null}
        <PreviewMenuItem label={fileAction} icon={fileIcon} onSelect={props.onFileAction}/>
        <PreviewMenuItem label={props.zh ? "自动隐藏顶部栏" : "Auto-hide top bar"} checked={props.autoHide}
          onSelect={props.onToggleAutoHide}/>
      </Menu>
    </View>
  </>;
}

export function PreviewNotice(props: { label: string; warning?: boolean }) {
  return <View accessibilityLiveRegion={props.warning ? "assertive" : "polite"}
    role={props.warning ? "alert" : undefined}
    style={{position:"absolute",zIndex:1,bottom:space.md,left:space.md,right:space.md,
      alignItems:"flex-end",pointerEvents:"none"}}>
    <View style={{maxWidth:"100%",paddingVertical:space.xs,paddingHorizontal:space.sm,
      backgroundColor:props.warning ? palette.warningSurface : palette.notice,
      borderWidth:1,borderColor:props.warning ? palette.warningLine : palette.line,borderRadius:radius.control}}>
      <Text style={{fontSize:type.chrome,color:props.warning ? palette.warning : palette.fg}}>{props.label}</Text>
    </View>
  </View>;
}
