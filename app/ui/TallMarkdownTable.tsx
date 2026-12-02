import { computed, List, Scroll, signal, Text, View } from "nsh";
import { TextView } from "nsh/base";
import type { TextViewDocument, TextViewLinks, TextViewStyles, TextViewTable } from "nsh/base";
import type { ListRef, ScrollRef } from "nsh/types";
import { fitMarkdownColumns, markdownRowSlots, sampleMarkdownColumns } from "../markdown-column-widths";
import { palette } from "./preview-colors";
import { markdownTable, markdownTableInsets, markdownTableText, radius } from "./preview-theme";

type Props = {
  table: TextViewTable; height: number; openingWidth: number; scale: number;
  label: string; styles: TextViewStyles; links: TextViewLinks;
  onLinkPress?: (event:{url:string}) => void;
  onActionFocus: (focused: boolean) => void;
};

export function TallMarkdownTable(props: Props) {
  const measured = signal(0);
  const ideal = computed(() => sampleMarkdownColumns(props.table));
  const room = () => measured() || props.openingWidth;
  const frame = 2 * markdownTable.divider;
  const edges = computed(() => {
    const widths = fitMarkdownColumns(ideal(), Math.max(0, room() - frame), props.scale);
    const offsets = [0];
    for (const width of widths) offsets.push(offsets[offsets.length - 1] + width);
    return offsets;
  });
  const tableWidth = () => edges()[edges().length - 1];
  const line = () => props.scale * (markdownTable.lineHeight + 2 * markdownTable.paddingY) + markdownTable.divider;
  const headerHeight = signal(0);
  const headerLimit = () => props.height * 0.5;
  let horizontal: ScrollRef | undefined, vertical: ListRef | undefined;
  let x = 0, y = 0, page = props.height;

  function renderRow(read: () => TextViewTable["head"], header: boolean) {
    const slots = computed(() => markdownRowSlots(read(), ideal().length));
    return <View role="row" onLayout={header ? ({bounds}) => headerHeight.set(bounds.size.height) : undefined}
      style={{width:tableWidth(), flexDirection:"row", flexShrink:0,
      backgroundColor:header ? palette.codeBlock : palette.canvas}}>
      <Each of={slots()} key={slot => slot.start}>
        {slot => {
          const content = () => slot().cell?.content;
          const plain = () => {
            const nodes = content();
            return !nodes?.length ? "" : nodes.length === 1 && nodes[0].type === "text" ? nodes[0].text : undefined;
          };
          const document = (): TextViewDocument => ({blocks:[{type:"paragraph", content:content() ?? []}]});
          const alignment = () => props.table.align?.[slot().start];
          const cellStyle = () => ({
            ...markdownTableText(props.scale),
            textAlign:alignment() === "right" ? "right" as const : alignment() === "center" ? "center" as const : "left" as const,
            fontWeight:header ? markdownTable.headerWeight : "400" as const,
          });
          return <View selectable role={header ? "columnheader" : "cell"} style={{
            width:edges()[slot().end] - edges()[slot().start], flexShrink:0, minHeight:line(),
            ...markdownTableInsets(props.scale),
            borderRightWidth:markdownTable.divider, borderBottomWidth:markdownTable.divider, borderColor:palette.line,
          }}>
            {() => plain() !== undefined ? <Text style={[props.styles.root,{width:"100%",minWidth:0},cellStyle()]}>{plain()}</Text> :
              <TextView document={document()} links={props.links} onLinkPress={props.onLinkPress} selectable style={{width:"100%"}}
                styles={{...props.styles, paragraph:[props.styles.paragraph,cellStyle()]}}/>}
          </View>;
        }}
      </Each>
    </View>;
  }

  return <View style={{width:"100%",minWidth:0}} onLayout={({bounds}) => { if (bounds.size.width > 0) measured.set(bounds.size.width); }}>
    <Scroll horizontal bounces={false} scrollable={tableWidth() > room() - frame + 0.5}
      role="table" accessibilityLabel={props.label} focusable
      ref={ref => { horizontal = ref; }} onScroll={({offset}) => { x = offset.x; }}
      onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
      captureKeys={["ArrowLeft","ArrowRight","ArrowUp","ArrowDown","PageUp","PageDown","Home","End"]}
      onKeyDown={({key,defaultPrevented}) => {
        if (!defaultPrevented) return;
        if (key === "ArrowLeft" || key === "ArrowRight") {
          const max = Math.max(0,tableWidth() - room() + frame);
          const next = Math.min(max,Math.max(0,x + (key === "ArrowLeft" ? -1 : 1) * line() * 2));
          if (Math.abs(next-x) > 0.5) horizontal?.scrollTo({x:next,animated:false});
        }
        else if (key === "End") vertical?.scrollToEnd({animated:false});
        else {
          const delta = key === "PageDown" ? page : key === "PageUp" ? -page :
            key === "ArrowDown" ? line() : key === "ArrowUp" ? -line() : 0;
          if (delta || key === "Home") vertical?.scrollToOffset({offset:key === "Home" ? 0 : Math.max(0, y + delta), animated:false});
        }
      }}
      style={{width:Math.min(room(),tableWidth() + frame), minWidth:0, height:props.height, flexShrink:0, overflow:"hidden",
        borderWidth:markdownTable.divider, borderRadius:radius.control, borderColor:palette.line, backgroundColor:palette.canvas}}
      focusVisibleStyle={{borderColor:palette.focus}} contentStyle={{height:"100%"}}>
      <View style={{width:tableWidth(), height:"100%", flexShrink:0}}>
        {/* Keep even a multi-paragraph-sized header readable without displacing the body. */}
        <Scroll scrollable={headerHeight() > headerLimit()} style={{
          height:Math.min(headerHeight() || line(), headerLimit()), flexShrink:0, width:tableWidth(),
        }}>
          {renderRow(() => props.table.head, true)}
        </Scroll>
        <List each={props.table.rows ?? []} estimatedItemSize={line()} style={{flex:1, minHeight:0}}
          ref={ref => { vertical = ref; }} onScroll={({offset,size}) => { y = offset.y; page = size.height; }}>
          {row => renderRow(row, false)}
        </List>
      </View>
    </Scroll>
  </View>;
}
