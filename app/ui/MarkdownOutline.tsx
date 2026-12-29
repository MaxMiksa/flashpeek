import { computed, effect, List, reduceMotion, signal, Text, untracked, View } from "nsh";
import type { ListRef } from "nsh";
import { Button } from "nsh/base";
import { outlineFollowPosition, outlineIndexAt, visibleOutlineRows, type OutlineRow } from "../markdown-outline-tree";
import { markdownOutlineGeometry } from "../preview-layout";
import { chrome, motion, outline, radius, type } from "./preview-theme";
import { palette } from "./preview-colors";

const rowHeight = chrome.control;
const middle = rowHeight / 2;
const {disclosureWidth,indent,padding,labelRight,maxShare} = markdownOutlineGeometry;
const guideX = (depth: number) => depth * indent + disclosureWidth / 2;
const guideWidth = outline.guideWidth;
const nodeSlot = {width:disclosureWidth,flexShrink:0,alignItems:"center",justifyContent:"center"} as const;
const headingColor = (depth: number) => depth === 0 ? palette.fg : depth === 1 ? palette.secondary : palette.muted;
const pressed = () => ({backgroundColor:palette.pressed});
const focus = () => ({outlineColor:palette.focus,outlineStyle:"solid",outlineWidth:2,outlineOffset:-2} as const);
const fade = () => ({transitionProperty:"background-color",
  transitionDuration:reduceMotion() ? 0 : motion.hide,transitionTimingFunction:motion.easeOut});

function OutlineDot(props: { depth: number; halo?: boolean; active: boolean }) {
  return <View accessibilityElementsHidden style={{width:outline.halo,height:outline.halo,borderRadius:outline.halo / 2,
    alignItems:"center",justifyContent:"center",pointerEvents:"none",
    backgroundColor:props.halo ? palette.outlineHalo : palette.transparent,...fade()}}>
    <View style={{width:outline.dot,height:outline.dot,borderRadius:outline.dot / 2,
      backgroundColor:props.active ? palette.link : headingColor(props.depth),...fade()}}/>
  </View>;
}

function ancestors(row: OutlineRow): OutlineRow[] {
  const branches: OutlineRow[] = [];
  for (let branch = row.parent; branch; branch = branch.parent) branches.push(branch);
  return branches;
}

function GuideLine(props: { branch: OutlineRow; hovered?: OutlineRow; top: number }) {
  const active = () => props.branch === props.hovered || props.branch === props.hovered?.parent;
  return <View style={{position:"absolute",left:guideX(props.branch.depth) - guideWidth / 2,
    top:props.top,bottom:0,width:guideWidth,backgroundColor:active() ? palette.outlineGuideActive : palette.line,
    ...fade()}}/>;
}

function BranchGuides(props: { row: OutlineRow; expanded: boolean; hovered?: OutlineRow }) {
  return <View accessibilityElementsHidden style={{position:"absolute",top:0,left:0,right:0,bottom:0,pointerEvents:"none"}}>
    <Each of={ancestors(props.row)} key={branch => branch.section}>
      {branch => <GuideLine branch={branch()} hovered={props.hovered} top={0}/>}
    </Each>
    <If when={props.expanded}>
      <GuideLine branch={props.row} hovered={props.hovered} top={middle + outline.dot / 2 + outline.guideGap}/>
    </If>
  </View>;
}

export function MarkdownOutline(props: { tree: readonly OutlineRow[]; activeSection?: number; open: boolean; width: number; top: number; zh: boolean;
  onJump: (section: number) => void; onActionFocus: (focused: boolean) => void }) {
  const collapsed = signal<ReadonlySet<number>>(new Set());
  const rows = computed(() => visibleOutlineRows(props.tree,collapsed()));
  const activeIndex = computed(() => props.activeSection === undefined ? -1 : outlineIndexAt(rows(),props.activeSection));
  const viewportHeight = signal(0);
  const list = signal<ListRef | undefined>(undefined);
  effect(() => {
    const index = activeIndex(), height = viewportHeight(), visible = rows();
    const current = list();
    if (!props.open || !current || index < 0 || height <= 0 || visible.length * rowHeight + padding * 2 <= height) return;
    let live = true;
    void current.measureScrollPosition().then(position => {
      if (!live || !position || list() !== current) return;
      const viewPosition = outlineFollowPosition(index,position,height,rowHeight);
      if (viewPosition !== undefined) current.scrollToIndex({index,viewPosition,animated:!reduceMotion()});
    }).catch(() => {});
    return () => { live = false; };
  });
  const hoveredRow = signal<OutlineRow | undefined>(undefined);
  const clearHover = () => hoveredRow.set(undefined);
  effect(() => {
    const open = props.open;
    const visible = rows();
    const hovered = untracked(hoveredRow);
    if (!open || (hovered && !visible.includes(hovered))) clearHover();
  });
  function toggle(section: number) {
    collapsed.update(previous => {
      const next = new Set(previous);
      if (!next.delete(section)) next.add(section);
      return next;
    });
  }
  return <View style={{width:props.width,maxWidth:`${maxShare * 100}%`,flexShrink:0,flexDirection:"column",
    paddingTop:props.top,borderRightWidth:props.width ? 1 : 0,borderColor:palette.line}}>
    <If when={props.open && props.tree.length > 0}>
      <List ref={list.set} each={rows()} keyExtractor={row => String(row.section)} estimatedItemSize={rowHeight}
        role="list" accessibilityLabel={props.zh ? "Markdown 大纲" : "Markdown outline"}
        onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
        onLayout={({bounds}) => viewportHeight.set(bounds.size.height)}
        onMouseLeave={clearHover} onScroll={clearHover}
        style={{flex:1,minHeight:0,overflow:"hidden"}} contentStyle={{padding}}>
        {(row,index) => {
          const active = () => index() === activeIndex();
          const folded = () => row().hasChildren && collapsed().has(row().section);
          const expanded = () => row().hasChildren && !folded();
          const disclosureLabel = () => expanded() ? (props.zh ? `收起 ${row().label}` : `Collapse ${row().label}`) :
            (props.zh ? `展开 ${row().label}` : `Expand ${row().label}`);
          const hover = () => hoveredRow.set(row());
          return <View testID={`markdown-outline-row-${row().section}`} onMouseEnter={hover} onMouseMove={hover}
            onMouseLeave={() => { if (hoveredRow() === row()) clearHover(); }}
            style={{height:rowHeight,flexDirection:"row",paddingLeft:row().depth * indent,
              borderRadius:radius.control,backgroundColor:active() ? palette.hover : palette.transparent,...fade()}}>
            <BranchGuides row={row()} expanded={expanded()} hovered={hoveredRow()}/>
            <If when={row().hasChildren} else={<View style={nodeSlot}><OutlineDot depth={row().depth} active={active()}/></View>}>
              <Button accessibilityLabel={disclosureLabel()} onPress={() => toggle(row().section)}
                style={{...nodeSlot,borderRadius:radius.control}} activeStyle={pressed()} focusVisibleStyle={focus()}>
                <OutlineDot depth={row().depth} halo={folded()} active={active()}/>
              </Button>
            </If>
            <Button accessibilityLabel={row().label} selected={active()} onPress={() => props.onJump(row().section)}
              style={{flex:1,minWidth:0,paddingLeft:0,paddingRight:labelRight,justifyContent:"center",borderRadius:radius.control}}
              activeStyle={pressed()} focusVisibleStyle={focus()}>
              <Text style={{color:active() ? palette.fg : headingColor(row().depth),fontWeight:active() ? "600" : "400",
                fontSize:type.chrome,numberOfLines:1}}>{row().label}</Text>
            </Button>
          </View>;
        }}
      </List>
    </If>
  </View>;
}
