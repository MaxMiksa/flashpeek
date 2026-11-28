import { cleanup, List, Scroll, signal, View } from "nsh";
import type { Bounds } from "nsh";
import { Editor, TextView } from "nsh/base";
import type { TextViewCustomNode, TextViewStyles } from "nsh/base";
import { markdownOptions, plainBlockName, plainBlockText, planMarkdownPreview, sectionSize } from "./markdown-preview-plan";
import { chrome, palette, space } from "./ui/preview-theme";

const viewport = { flex: 1, minHeight: 0 };
const verticalInsets = { paddingTop: chrome.height + space.sm, paddingBottom: space.reading };
const readingInset = space.xl;
const column = { width: "100%" } as const;
const plainViewport = { ...column, minWidth: 0, height: 200, backgroundColor: palette.codeBlock };
const officeOptions = { ...markdownOptions, links: false, math: false };

function PlainBlock(props: { readText: () => string; onFailure: () => void }) {
  const text = signal<string | undefined>(undefined);
  let frame: number | undefined;
  cleanup(() => cancelAnimationFrame(frame));
  function load({ bounds }: { bounds: Bounds }) {
    if (frame !== undefined || bounds.size.width <= 0) return;
    // Reserve the block's height now; serialize and mount its editor after the first paint.
    frame = requestAnimationFrame(() => {
      frame = requestAnimationFrame(() => {
        try {
          text.set(props.readText());
        } catch {
          props.onFailure();
        }
      });
    });
  }
  return <View style={plainViewport} onLayout={load}>
    {() => text() === undefined ? null :
      <Editor value={text()} style={{ ...viewport, backgroundColor: palette.codeBlock }}
        readOnly highlighting={false} lineNumbers={false} folding={false} indentGuides={false}
        activeLine={false} scrollBeyondLastLine={false}/>}
  </View>;
}

export function MarkdownPreview(props: { body: string; styles: TextViewStyles; office?: boolean; onReady: (plain: boolean) => void }) {
  const source = props.body;
  const options = props.office ? officeOptions : markdownOptions;
  const plan = planMarkdownPreview(source, TextView.parse, options);
  const links = props.office ? "report" : "open";
  const showSource = signal(plan.kind === "source");
  let reported: boolean | undefined;
  let frame: number | undefined;
  cleanup(() => cancelAnimationFrame(frame));
  function ready({ bounds }: { bounds: Bounds }) {
    // App's "Plain text" notice means a whole-document fallback, not a local plain block.
    const plain = showSource();
    if (reported === plain || bounds.size.width <= 0) return;
    reported = plain;
    if (frame !== undefined) cancelAnimationFrame(frame);
    frame = requestAnimationFrame(() => {
      frame = undefined;
      props.onReady(plain);
    });
  }
  const renderPlainBlock = (node: TextViewCustomNode) => {
    if (plan.kind !== "formatted" || node.name !== plainBlockName || typeof node.data !== "number") return null;
    const id = node.data;
    return <PlainBlock readText={() => plainBlockText(plan.plainBlocks, id, TextView.plainText)}
      onFailure={() => showSource.set(true)}/>;
  };
  function render() {
    if (showSource() || plan.kind === "source")
      return <View style={{ ...viewport, paddingTop: chrome.height + space.xs, paddingHorizontal: space.sm }}>
        <Editor value={source} style={{ ...viewport, backgroundColor: palette.canvas }} onLayout={ready}
          readOnly softWrap highlighting={false} activeLine={false} scrollBeyondLastLine={false}/>
      </View>;
    if (plan.kind === "short")
      return <Scroll style={viewport} contentStyle={{ ...verticalInsets, paddingHorizontal: readingInset, alignItems: "center" }}>
        <TextView markdown={source} options={options} links={links} selectable style={column}
          styles={props.styles} onLayout={ready}/>
      </Scroll>;
    const renderCustom = plan.plainBlocks.length ? renderPlainBlock : undefined;
    if (!plan.virtualize)
      return <Scroll style={viewport} contentStyle={{ ...verticalInsets, paddingHorizontal: readingInset, alignItems: "center" }}>
        <TextView document={plan.sections[0].document} links={links} selectable style={column}
          styles={props.styles} renderCustom={renderCustom} onLayout={ready}/>
      </Scroll>;
    return <View style={viewport} selectable>
      <List each={plan.sections} estimatedItemSize={sectionSize * 40} style={viewport} contentStyle={verticalInsets}>
        {(section, index) => <View style={{ alignItems: "center", paddingHorizontal: readingInset, paddingTop: section().inset }}
          onLayout={event => { if (index() === 0) ready(event); }}>
          <TextView document={section().document} links={links} selectable style={column}
            styles={props.styles} renderCustom={renderCustom}/>
        </View>}
      </List>
    </View>;
  }
  return <>{() => render()}</>;
}
