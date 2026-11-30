import { computed, List, signal, Text, View } from "nsh";
import { Button } from "nsh/base";
import { buildMarkdownOutline, continuingGuideDepths, visibleOutlineRows, type OutlineRow } from "../markdown-outline-tree";
import type { OutlineEntry } from "../markdown-preview-plan";
import { Icon } from "./PreviewChrome";
import { chrome, palette, radius, space, type } from "./preview-theme";

const rowHeight = chrome.control;
const middle = rowHeight / 2;
const disclosureWidth = space.xl;
const indent = space.lg;
const guideX = (depth: number) => depth * indent + disclosureWidth / 2;
const wash = {backgroundColor:palette.hover};
const pressed = {backgroundColor:palette.pressed};
const focus = {outlineColor:palette.focus,outlineStyle:"solid",outlineWidth:2,outlineOffset:-2} as const;
const guide = {position:"absolute",backgroundColor:palette.outlineGuide} as const;

function BranchGuides(props: { row: OutlineRow; expanded: boolean }) {
  const parentX = () => guideX(props.row.depth - 1);
  const arm = () => props.row.hasChildren ? indent - space.sm : indent + space.xs;
  return <View accessibilityElementsHidden style={{position:"absolute",top:0,left:0,right:0,bottom:0,pointerEvents:"none"}}>
    <Each of={continuingGuideDepths(props.row)}>
      {depth => <View style={{...guide,left:guideX(depth()),top:0,bottom:0,width:1}}/>}
    </Each>
    {props.row.parent ? props.row.lastSibling ?
      <View style={{position:"absolute",left:parentX(),top:0,width:arm(),height:middle + 1,
        borderLeftWidth:1,borderBottomWidth:1,borderColor:palette.outlineGuide,borderBottomLeftRadius:radius.control / 2}}/> :
      <>
        <View style={{...guide,left:parentX(),top:0,bottom:0,width:1}}/>
        <View style={{...guide,left:parentX(),top:middle,width:arm(),height:1}}/>
      </> : null}
    {props.expanded ? <View style={{...guide,left:guideX(props.row.depth),top:middle + space.sm,bottom:0,width:1}}/> : null}
  </View>;
}

export function MarkdownOutline(props: { entries: OutlineEntry[]; open: boolean; width: number; top: number; zh: boolean;
  onJump: (section: number) => void; onActionFocus: (focused: boolean) => void }) {
  const tree = computed(() => buildMarkdownOutline(props.entries));
  const collapsed = signal<ReadonlySet<number>>(new Set());
  const rows = computed(() => visibleOutlineRows(tree(),collapsed()));
  function toggle(section: number) {
    collapsed.update(previous => {
      const next = new Set(previous);
      if (!next.delete(section)) next.add(section);
      return next;
    });
  }
  return <View style={{width:props.width,maxWidth:"40%",flexShrink:0,flexDirection:"column",
    paddingTop:props.top,borderRightWidth:props.width ? 1 : 0,borderColor:palette.line}}>
    <If when={props.open}>
      <List each={rows()} keyExtractor={row => String(row.section)} estimatedItemSize={rowHeight}
        role="list" accessibilityLabel={props.zh ? "Markdown 大纲" : "Markdown outline"}
        onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
        style={{flex:1,marginTop:chrome.control,overflow:"hidden"}} contentStyle={{padding:space.xs}}>
        {row => {
          const expanded = () => row().hasChildren && !collapsed().has(row().section);
          const disclosureLabel = () => expanded() ? (props.zh ? `收起 ${row().label}` : `Collapse ${row().label}`) :
            (props.zh ? `展开 ${row().label}` : `Expand ${row().label}`);
          return <View style={{height:rowHeight,flexDirection:"row",paddingLeft:row().depth * indent}}>
            <BranchGuides row={row()} expanded={expanded()}/>
            <If when={row().hasChildren} else={<View style={{width:disclosureWidth,flexShrink:0}}/>}>
              <Button accessibilityLabel={disclosureLabel()} onPress={() => toggle(row().section)}
                style={{width:disclosureWidth,flexShrink:0,alignItems:"center",justifyContent:"center",borderRadius:radius.control}}
                hoverStyle={wash} activeStyle={pressed} focusVisibleStyle={focus}>
                <Icon name={expanded() ? "disclosureDown" : "next"} size={12}/>
              </Button>
            </If>
            <Button accessibilityLabel={row().label} onPress={() => props.onJump(row().section)}
              style={{flex:1,minWidth:0,paddingLeft:space.xs,paddingRight:space.sm,justifyContent:"center",borderRadius:radius.control}}
              hoverStyle={wash} activeStyle={pressed} focusVisibleStyle={focus}>
              <Text style={{color:palette.fg,fontSize:type.chrome,numberOfLines:1}}>{row().label}</Text>
            </Button>
          </View>;
        }}
      </List>
    </If>
  </View>;
}
