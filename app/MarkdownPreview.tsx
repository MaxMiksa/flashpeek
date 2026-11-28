import { List, Scroll, View } from "nsh";
import type { Bounds } from "nsh";
import { Editor, TextView } from "nsh/base";
import type { TextViewBlock, TextViewDocument, TextViewStyles } from "nsh/base";
import { skipHighlighting } from "./load-budget";
import { chrome, palette, space } from "./ui/preview-theme";

const options = {html:false,images:false};
const viewport = {flex:1,minHeight:0};
const verticalInsets = {paddingTop:chrome.height + space.sm,paddingBottom:space.reading};
const readingInset = "6.67%";
const column = {width:"100%",maxWidth:760} as const;
const virtualizeAfter = 96;
const sectionSize = 20;
const blockBudget = 384;
const sectionBudget = 768;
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

function renderCost(value: unknown) {
  let cost = 0;
  const stack = [value];
  while (stack.length > 0) {
    const part = stack.pop();
    if (typeof part === "string") cost += Math.ceil(part.length / 128);
    else if (part && typeof part === "object") {
      const children = Array.isArray(part) ? part : Object.values(part);
      if (children.length > blockBudget) return blockBudget + 1;
      for (const child of children) stack.push(child);
      cost++;
    }
    if (cost > blockBudget) return cost;
  }
  return cost;
}

function sectionsFor(document: TextViewDocument, weights: number[]) {
  const sections: { document: TextViewDocument; inset: number }[] = [];
  const blocks = document.blocks;
  for (let i = 0; i < blocks.length;) {
    let end = i + 1, cost = weights[i];
    while (end < blocks.length && end - i < sectionSize && cost + weights[end] <= sectionBudget)
      cost += weights[end++];
    sections.push({
      document: {blocks:blocks.slice(i, end), footnotes:end >= blocks.length ? document.footnotes : undefined},
      inset: sectionInset(blocks[i - 1], blocks[i]),
    });
    i = end;
  }
  return sections;
}

export function MarkdownPreview(props: { body: string; styles: TextViewStyles; onReady: (plain: boolean) => void }) {
  const source = props.body;
  // Parse large inputs as a whole, so reference links and footnotes still
  // resolve across sections. Never cut through tables, lists or code fences.
  const document = source.length > 4096 || hasManyLines(source) ? TextView.parse(source, options) : undefined;
  const weights = document?.blocks.map(renderCost) ?? [];
  const plain = weights.some(cost => cost > blockBudget) || renderCost(document?.footnotes) > blockBudget ||
    !!document?.blocks.some(block => block.type === "codeBlock" && skipHighlighting(block.code));
  let laidOut = false;
  function ready({ bounds }: { bounds: Bounds }) {
    if (laidOut || bounds.size.width <= 0) return;
    laidOut = true;
    requestAnimationFrame(() => props.onReady(plain));
  }
  if (plain) return <View style={{...viewport,paddingTop:chrome.height + space.xs,paddingHorizontal:space.sm}}>
    <Editor value={source} style={{...viewport,backgroundColor:palette.canvas}} onLayout={ready}
      readOnly softWrap activeLine={false} scrollBeyondLastLine={false}/>
  </View>;
  if (!document || (document.blocks.length <= virtualizeAfter &&
      weights.reduce((total, cost) => total + cost, 0) <= sectionBudget * 2)) {
    return <Scroll style={viewport} contentStyle={{...verticalInsets,paddingHorizontal:readingInset,alignItems:"center"}}>
      <TextView markdown={document ? undefined : source} document={document}
        options={options} links="open" selectable style={column} styles={props.styles} onLayout={ready}/>
    </Scroll>;
  }
  const sections = sectionsFor(document, weights);
  return <View style={viewport} selectable>
    <List each={sections} estimatedItemSize={sectionSize * 40} style={viewport} contentStyle={verticalInsets}>
      {(section, index) => <View style={{alignItems:"center",paddingHorizontal:readingInset,paddingTop:section().inset}}
        onLayout={event => { if (index() === 0) ready(event); }}>
        <TextView document={section().document} options={options} links="open" selectable
          style={column} styles={props.styles}/>
      </View>}
    </List>
  </View>;
}
