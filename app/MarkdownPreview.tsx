import { batch, cleanup, List, reduceMotion, Scroll, signal, Text, View } from "nsh";
import type { Bounds, ListRef } from "nsh";
import { Button, Editor, Popover, TextView } from "nsh/base";
import type { TextViewCustomNode, TextViewStyles, TextViewTable } from "nsh/base";
import { firstMarkdownFrame, inlineLabel, markdownOptions, plainBlockName, plainBlockText,
  sectionSize, stageMarkdownPreview, tableBlockName, type OutlineEntry, type Section } from "./markdown-preview-plan";
import { documentExceedsTwoViewports, embeddedGridHeight } from "./preview-layout";
import { worksheetPreview, type ColumnWindow, type Worksheet } from "./worksheet-preview";
import { ChromeButton } from "./ui/PreviewChrome";
import { PreviewGrid } from "./ui/PreviewGrid";
import { chrome, motion, palette, radius, space, type } from "./ui/preview-theme";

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

type PreviewProps = { body: string; styles: TextViewStyles; office?: boolean; workbook?: boolean; zh: boolean;
  openingSize: Bounds["size"]; onReady: (plain: boolean) => void; onActionFocus: (focused: boolean) => void };

export function MarkdownPreview(props: PreviewProps) {
  if (props.workbook) {
    const sheets = worksheetPreview(props.body);
    if (sheets.length) return <WorkbookPreview sheets={sheets} zh={props.zh} openingSize={props.openingSize}
      onReady={props.onReady} onActionFocus={props.onActionFocus}/>;
  }
  return <ReadingPreview {...props}/>;
}

function ReadingPreview(props: PreviewProps) {
  const source = props.body;
  const options = props.office ? officeOptions : markdownOptions;
  const first = firstMarkdownFrame(source, props.openingSize.height);
  const links = props.office ? "report" : "open";
  const mode = signal<"first" | "short" | "source" | "formatted">("first");
  const sections = signal<Section[]>([]);
  const outline = signal<OutlineEntry[]>([]);
  let plainBlocks: Parameters<typeof plainBlockText>[0] = [];
  let tables: TextViewTable[] = [];
  let list: ListRef | undefined;
  let offset = 0, firstOffset = 0;
  let stages: ReturnType<typeof stageMarkdownPreview> | undefined;
  let reported: boolean | undefined;
  let frame: number | undefined;
  cleanup(() => cancelAnimationFrame(frame));
  function ready({ bounds }: { bounds: Bounds }) {
    const plain = mode() === "source";
    if (bounds.size.width <= 0 || reported === plain) return;
    const firstPaint = reported === undefined;
    reported = plain;
    if (frame !== undefined) cancelAnimationFrame(frame);
    frame = requestAnimationFrame(() => {
      frame = undefined;
      props.onReady(plain);
      if (firstPaint) frame = requestAnimationFrame(hydrate);
    });
  }
  function hydrate() {
    frame = undefined;
    stages ??= stageMarkdownPreview(source, TextView.parse, options, !props.office &&
      documentExceedsTwoViewports({body:source, markdown:true, lineNumbers:false}, props.openingSize));
    const deadline = Date.now() + 5;
    const append: Section[] = [];
    for (let i = 0; i < 128; i++) {
      const step = stages.next();
      if (step.done) {
        if (step.value.kind === "source") {
          mode.set("source");
          return;
        }
        if (step.value.kind === "formatted") {
          publish(append);
          outline.set(step.value.outline);
        } else if (!first.complete) {
          firstOffset = offset;
          mode.set("short");
        }
        return;
      }
      if (step.value) {
        ({plainBlocks, tables} = step.value);
        append.push(step.value.section);
      }
      if (Date.now() >= deadline) break;
    }
    publish(append);
    frame = requestAnimationFrame(hydrate);
  }
  function publish(append: Section[]) {
    if (!append.length) return;
    if (mode() === "first") firstOffset = offset;
    batch(() => {
      sections.update(current => current.concat(append));
      mode.set("formatted");
    });
  }
  const renderCustom = (node: TextViewCustomNode) => {
    if (typeof node.data !== "number") return null;
    const id = node.data;
    if (node.name === plainBlockName)
      return <PlainBlock readText={() => plainBlockText(plainBlocks, id, TextView.plainText)}
        onFailure={() => { cancelAnimationFrame(frame); mode.set("source"); }}/>;
    const table = node.name === tableBlockName ? tables[id] : undefined;
    if (!table) return null;
    const rows = table.rows ?? [];
    function columns(cells: TextViewTable["head"], window?: ColumnWindow) {
      const values: string[] = [];
      for (const cell of cells) {
        if (window && values.length >= window.end) break;
        values.push(!window || values.length >= window.start ? inlineLabel(cell.content) : "");
        values.push(...Array<string>(Math.min(128, Math.max(0, (cell.colspan ?? 1) - 1))).fill(""));
      }
      return values;
    }
    return <PreviewGrid grid={{ headers:columns(table.head), rowCount:rows.length, readRow:(i, window) => columns(rows[i], window) }}
      label={props.zh ? "表格" : "Table"} height={embeddedGridHeight(rows.length)}
      openingWidth={props.openingSize.width - readingInset * 2} onActionFocus={props.onActionFocus}/>;
  };
  function render(current: ReturnType<typeof mode>) {
    if (current === "source" || (current === "first" && first.plain))
      return <View style={{ ...viewport, paddingTop: chrome.height + space.xs, paddingHorizontal: space.sm }}>
        <Editor value={current === "source" ? source : first.text}
          style={{ ...viewport, backgroundColor: palette.canvas }} onLayout={ready}
          readOnly softWrap highlighting={false} activeLine={false} scrollBeyondLastLine={false}/>
      </View>;
    if (current === "first" || current === "short")
      return <Scroll style={viewport} contentOffset={{y:firstOffset}} onScroll={e => { offset = e.offset.y; }}
        contentStyle={{ ...verticalInsets, paddingHorizontal: readingInset, alignItems: "center" }}>
        <TextView markdown={current === "short" ? source : first.text} options={options}
          links={current === "short" || first.complete ? links : "report"} selectable style={column}
          styles={props.styles} onLayout={ready}/>
      </Scroll>;
    return <View style={viewport} selectable>
      <List ref={ref => { list = ref; }} each={sections()} estimatedItemSize={sectionSize * 24}
        contentOffset={{ y:firstOffset }} style={viewport} contentStyle={verticalInsets}>
        {section => <View style={{ alignItems: "center", paddingHorizontal: readingInset, paddingTop: section().inset }}>
          <TextView document={section().document} links={links} selectable style={column}
            styles={props.styles} renderCustom={renderCustom}/>
        </View>}
      </List>
      <If when={outline().length > 0}>
        <MarkdownOutline entries={outline()} zh={props.zh} onActionFocus={props.onActionFocus}
          onJump={index => list?.scrollToIndex({ index, animated:!reduceMotion(), viewPosition:0,
            viewOffset:chrome.height + space.sm })}/>
      </If>
    </View>;
  }
  return <>{() => render(mode())}</>;
}

function MarkdownOutline(props: { entries: OutlineEntry[]; zh: boolean; onJump: (section: number) => void;
  onActionFocus: (focused: boolean) => void }) {
  const open = signal(false);
  const label = props.zh ? "大纲" : "Outline";
  const base = Math.min(...props.entries.map(entry => entry.level));
  const fade = () => ({ transitionProperty:"opacity", transitionDuration:reduceMotion() ? 0 : motion.hide } as const);
  return <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
    style={{position:"absolute",bottom:space.md,left:space.md,zIndex:1}}>
    <Popover open={open()} onOpenChange={event => open.set(event.open)} placement="top" align="start"
      popupStyle={{width:236,maxHeight:284,backgroundColor:palette.frosted,backdropFilter:`blur(${chrome.blur}px)`,
        borderWidth:1,borderColor:palette.glassEdge,borderRadius:radius.control,...fade()}}
      popupStartingStyle={{opacity:0}} popupEndingStyle={{opacity:0}}
      trigger={<ChromeButton label={label} icon="outline" scrim/>}>
      <List each={props.entries} estimatedItemSize={30}
        style={{height:Math.min(272, props.entries.length * 30 + space.sm)}} contentStyle={{padding:space.xs}}>
        {entry => <Button accessibilityLabel={entry().label} onPress={() => {
          props.onJump(entry().section);
          open.set(false);
        }} style={{height:30,paddingRight:space.sm,paddingLeft:space.sm + (entry().level - base) * space.sm,
          justifyContent:"center",borderRadius:radius.control}}
          hoverStyle={{backgroundColor:palette.hover}} focusVisibleStyle={{backgroundColor:palette.hover}}>
          <Text style={{color:palette.fg,fontSize:type.chrome,numberOfLines:1}}>{entry().label}</Text>
        </Button>}
      </List>
    </Popover>
  </View>;
}

function WorkbookPreview(props: { sheets: Worksheet[]; zh: boolean; openingSize: Bounds["size"]; onReady: (plain: boolean) => void;
  onActionFocus: (focused: boolean) => void }) {
  const index = signal(0);
  const current = () => props.sheets[index()];
  let frame: number | undefined;
  cleanup(() => cancelAnimationFrame(frame));
  return <View style={{...viewport,paddingTop:chrome.height + space.sm,paddingHorizontal:space.md,paddingBottom:space.md,gap:space.sm}}
    onLayout={({bounds}) => {
      if (frame === undefined && bounds.size.width > 0) frame = requestAnimationFrame(() => props.onReady(false));
    }}>
    <View style={{flexDirection:"row",alignItems:"center",gap:space.sm}}>
      <View style={{flex:1,minWidth:0,gap:space.xs}}>
        <Text style={{color:palette.fg,fontSize:type.h3,fontWeight:"600",numberOfLines:1}}>{current().name}</Text>
        <Text style={{color:palette.fg,fontSize:type.chrome,numberOfLines:2}}>{current().caption}</Text>
      </View>
      {props.sheets.length > 1 ? <View style={{flexDirection:"row",alignItems:"center",gap:space.xs}}
        onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}>
        <ChromeButton icon="previous" label={props.zh ? "上一张工作表" : "Previous sheet"} disabled={index() === 0}
          onPress={() => index.update(i => Math.max(0, i - 1))}/>
        <Text style={{color:palette.fg,fontSize:type.chrome}}>{`${index() + 1} / ${props.sheets.length}`}</Text>
        <ChromeButton icon="next" label={props.zh ? "下一张工作表" : "Next sheet"} disabled={index() + 1 === props.sheets.length}
          onPress={() => index.update(i => Math.min(props.sheets.length - 1, i + 1))}/>
      </View> : null}
    </View>
    <Each of={[index()]} key={value => value}>
      {sheet => props.sheets[sheet()].grid ? <PreviewGrid grid={props.sheets[sheet()].grid!} label={props.sheets[sheet()].name}
        worksheet openingWidth={props.openingSize.width - space.md * 2}
        openingHeight={props.openingSize.height - chrome.height - 76} onActionFocus={props.onActionFocus}/> : null}
    </Each>
  </View>;
}
