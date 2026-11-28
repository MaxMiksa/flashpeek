import { List, Scroll, View } from "nsh";
import type { Bounds } from "nsh";
import { TextView } from "nsh/base";
import type { TextViewBlock, TextViewDocument, TextViewStyles } from "nsh/base";

const options = {html:false,images:false};
const viewport = {flex:1,minHeight:0};
const insets = {paddingHorizontal:24,paddingVertical:24};
const column = {width:"100%",maxWidth:800} as const;
const virtualizeAfter = 96;
const sectionSize = 20;
// Match TextView 0.7.2's space between blocks and extra space above headings.
const blockGap = 11.25;

function hasManyLines(source: string) {
  let end = -1;
  for (let i = 0; i < virtualizeAfter; i++) {
    end = source.indexOf("\n", end + 1);
    if (end < 0) return false;
  }
  return true;
}

function sectionInset(previous: TextViewBlock | undefined, first: TextViewBlock) {
  if (!previous) return 0;
  if (first.type !== "heading") return blockGap;
  const sizes = [27, 20, 17, 15, 15, 15];
  const spacing = [1.1, 1.6, 1.4, 1.4, 1.4, 1.4];
  const index = first.level - 1;
  return Math.max(blockGap, sizes[index] * (previous.type === "heading" ? 0.6 : spacing[index]));
}

function sectionsFor(document: TextViewDocument) {
  const sections: { document: TextViewDocument; inset: number }[] = [];
  const blocks = document.blocks;
  for (let i = 0; i < blocks.length; i += sectionSize) {
    const end = i + sectionSize;
    sections.push({
      document: {blocks:blocks.slice(i, end), footnotes:end >= blocks.length ? document.footnotes : undefined},
      inset: sectionInset(blocks[i - 1], blocks[i]),
    });
  }
  return sections;
}

export function MarkdownPreview(props: { body: string; styles: TextViewStyles; onReady: () => void }) {
  const source = props.body;
  let laidOut = false;
  function ready({ bounds }: { bounds: Bounds }) {
    if (laidOut || bounds.size.width <= 0) return;
    laidOut = true;
    requestAnimationFrame(props.onReady);
  }
  // Parse large inputs as a whole, so reference links and footnotes still
  // resolve across sections. Never cut through tables, lists or code fences.
  const document = hasManyLines(source) ? TextView.parse(source, options) : undefined;
  if (!document || document.blocks.length <= virtualizeAfter) {
    return <Scroll style={viewport} contentStyle={{...insets,alignItems:"center"}}>
      <TextView markdown={document ? undefined : source} document={document}
        options={options} links="open" selectable style={column} styles={props.styles} onLayout={ready}/>
    </Scroll>;
  }
  const sections = sectionsFor(document);
  return <View style={viewport} selectable>
    <List each={sections} estimatedItemSize={sectionSize * 40} style={viewport} contentStyle={insets}>
      {(section, index) => <View style={{alignItems:"center",paddingTop:section().inset}}
        onLayout={event => { if (index() === 0) ready(event); }}>
        <TextView document={section().document} options={options} links="open" selectable
          style={column} styles={props.styles}/>
      </View>}
    </List>
  </View>;
}
