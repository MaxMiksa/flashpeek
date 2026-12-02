import { readingStyles } from "./markdown-reading-styles";
import { batch, cleanup, computed, effect, keymap, Image, List, openUrl, reduceMotion, Scroll, signal, Text, View } from "nsh";
import type { Bounds, ListRef, ScrollEvent, ViewRef } from "nsh";
import { Button, Editor, TextView } from "nsh/base";
import type { EditorRef, TextViewCustomNode, TextViewImage, TextViewStyles, TextViewTable } from "nsh/base";
import { autoOpenOutline, firstMarkdownFrame, hasMarkdownHeadingSyntax, inlineLabel, markdownOptions, plainBlockName, plainBlockText,
  sectionSize, stageMarkdownPreview, tableBlockName, type MarkdownPlan, type OutlineEntry, type Section } from "./markdown-preview-plan";
import { markdownLineCount, markdownRowAt, markdownRowLines, placeMarkdownEditor, type MarkdownPositionReader } from "./markdown-reading-position";
import { activeMarkdownSection, buildMarkdownOutline, markdownAtMeasuredEnd, markdownReadingEdge } from "./markdown-outline-tree";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { diagramBlock, prepareRichMarkdown, slideSections } from "./markdown-rich";
import { hasTableBreak, parseMarkdownTables } from "./markdown-table-breaks";
import { fitMarkdownColumns, sampleMarkdownColumns } from "./markdown-column-widths";
import type { OfficeImage, OfficeSheet, OfficeSlide } from "./preview-content";
import type { OfficeDirectory } from "./office-directory";
import { OfficeSessionPreview } from "./ui/OfficeSessionPreview";
import { documentExceedsViewports, embeddedGridHeight, inlineTableLimit, inlineTableRows, markdownOutlineWidth, tallTableViewport } from "./preview-layout";
import { worksheetPreview, type ColumnWindow, type Worksheet } from "./worksheet-preview";
import { runnerBudget } from "./load-budget";
import { ChromeButton } from "./ui/PreviewChrome";
import type { OutlineAction } from "./ui/PreviewChrome";
import { PreviewGrid } from "./ui/PreviewGrid";
import { TallMarkdownTable } from "./ui/TallMarkdownTable";
import { MarkdownOutline } from "./ui/MarkdownOutline";
import { chrome, radius, space, type } from "./ui/preview-theme";
import { palette } from "./ui/preview-colors";

const stack = {flexDirection:"column",width:"100%"} as const;
const viewport = { ...stack,flex:1,minHeight:0 };
const readingInset = space.xl;
const outlineJumpQuietMs = 160;
const column = { width: "100%" } as const;
const plainViewport = { ...column, minWidth: 0, height: 200 };
const officeOptions = { ...markdownOptions, links: false, math: false };

type MarkdownStages = ReturnType<typeof stageMarkdownPreview>;
type FormattedMarkdown = Extract<MarkdownPlan,{kind:"formatted"}>;
type MarkdownSeed = Pick<FormattedMarkdown,"sections" | "plainBlocks" | "tables"> & {outline?:OutlineEntry[]};
export type MarkdownOpening = {
  width: number;
  stages?: MarkdownStages;
  seed?: MarkdownSeed;
};

export function prepareMarkdownOpening(source: string, size: Bounds["size"], trackPosition: boolean,
    restoreOpen?: boolean, restoreLine?: number): MarkdownOpening {
  if (restoreOpen === false || !hasMarkdownHeadingSyntax(source)) return {width:0};
  const options = {...markdownOptions,math:source.includes("$")};
  const parse:typeof TextView.parse = options.math || source.includes("mermaid") ?
    (body,opts) => prepareRichMarkdown(parseMarkdownTables(body,opts),false) : parseMarkdownTables;
  let width = 0;
  const stages = stageMarkdownPreview(source,parse,options,true,trackPosition,headings => {
    if (!headings.length || !(restoreOpen || autoOpenOutline(headings.length,headings.length <= 5 &&
      documentExceedsViewports({body:source,markdown:true,lineNumbers:false},size,3)))) return;
    width = markdownOutlineWidth(buildMarkdownOutline(headings));
  });
  if (stages.next().done) return {width:0};
  if (!width) return {width,stages};
  // Build enough of the actual virtual list for the opening viewport. The
  // continuation appends to these same rows; it never swaps a prefix TextView
  // for a differently measured document or changes the rail's width.
  const sections:Section[] = [];
  let budget = restoreLine ? Infinity : Math.ceil(size.height / 16);
  for (;;) {
    const step = stages.next();
    if (step.done) return step.value.kind === "formatted" ? {width,seed:step.value} : {width:0};
    if (!step.value) continue;
    const {section,plainBlocks,tables} = step.value;
    sections.push(section);
    budget -= section.document.blocks.length + (section.document.footnotes?.length ?? 0);
    if (budget <= 0) return {width,stages,seed:{sections,plainBlocks,tables}};
  }
}

function LazyMermaid(props:Parameters<typeof import("./ui/MermaidPreview").MermaidPreview>[0]) {
  const renderer = signal<typeof import("./ui/MermaidPreview").MermaidPreview | undefined>(undefined);
  let live = true;
  cleanup(() => { live = false; });
  void import("./ui/MermaidPreview").then(module => {
    if (live) renderer.set(module.MermaidPreview);
  }).catch(() => {});
  return <>{() => {
    const Mermaid = renderer();
    return Mermaid ? <Mermaid {...props}/> : props.fallback();
  }}</>;
}

function PlainBlock(props: { readText: () => string; onFailure: () => void; scale:number }) {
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
  return <View style={{...plainViewport,height:plainViewport.height * props.scale,backgroundColor:palette.codeBlock}} onLayout={load}>
    {() => text() === undefined ? null :
      <Editor value={text()} fontSize={13 * props.scale} lineHeight={20 * props.scale} style={{ ...viewport, backgroundColor: palette.codeBlock }}
        readOnly highlighting={false} lineNumbers={false} folding={false} indentGuides={false}
        activeLine={false} scrollBeyondLastLine={false}/>}
  </View>;
}

type PreviewProps = { keyboard?:()=>boolean; headerInset?:number; railWidth?:number; onSidebar?:(width:number, restoring?:boolean) => void; body: string; styles: TextViewStyles; office?: boolean; workbook?: boolean; worksheets?:Worksheet[]; zh: boolean;
  onFileLink?:(url:string) => void;
  openingSize: Bounds["size"]; scale:number; request:string;
  officeImages?:OfficeImage[]; officeSheets?:OfficeSheet[]; officeSlides?:OfficeSlide[];
  officeParts?:OfficeDirectory; onOfficeBody?:(body:string) => void;
  onOutline?: (action:OutlineAction | null) => void;
  initialOutlineOpen?: boolean;
  takeOpening?: () => MarkdownOpening | undefined;
  readingPosition?: { line?:number; register:(reader:MarkdownPositionReader) => void };
  onReady: (plain: boolean) => void; onActionFocus: (focused: boolean) => void };

// Keep NSH's rich cells, but override its minmax(rem, auto) tracks: auto
// otherwise gives a short label spare room that the prose beside it needs.
function InlineMarkdownTable(props:{table:TextViewTable; styles:TextViewStyles; links:"open" | "report";
    onLinkPress?:(event:{url:string}) => void;
    height:number; openingWidth:number; scale:number; renderImage?:(image:TextViewImage) => import("nsh").JSX.Element}) {
  const measured = signal(0);
  const width = signal(0);
  const ideal = computed(() => sampleMarkdownColumns(props.table));
  const tracks = computed(() => {
    const count = Math.max(props.table.align?.length ?? 0,
      props.table.head.reduce((n,cell) => n + Math.max(1,cell.colspan ?? 1),0));
    if (ideal().length !== count) return {}; // Keep native tracks if the bounded estimator truncated a wide grid.
    const columns = fitMarkdownColumns(ideal(),Math.max(0,(width() || props.openingWidth) - 1),props.scale);
    return {width:1 + columns.reduce((a,b) => a+b,0),minWidth:0,gridTemplateColumns:columns.map(w => w.toFixed(3) + "px").join(" ")};
  });
  const document = {blocks:[{...props.table,type:"table" as const}]};
  const tall = () => measured() > inlineTableLimit(props.height / props.scale) * props.scale;
  const height = () => tall() ? tallTableViewport(props.height / props.scale) * props.scale :
    measured() || embeddedGridHeight(props.table.rows?.length ?? 0,props.height / props.scale) * props.scale;
  return <Scroll testID="markdown-table-viewport" scrollable={tall()} bounces={false} style={{...column,height:height()}} contentStyle={stack}
    onLayout={({bounds}) => { if (bounds.size.width > 0) width.set(bounds.size.width); }}>
    <TextView testID="markdown-table-content" document={document} selectable links={props.links} onLinkPress={props.onLinkPress}
      styles={{...props.styles,tableGrid:[props.styles.tableGrid,tracks()],
        tableCell:[props.styles.tableCell,{paddingHorizontal:space.sm * props.scale}]}}
      renderImage={props.renderImage} style={{...column,flexShrink:0}}
      onLayout={({bounds}) => { if (bounds.size.height > 0) measured.set(Math.ceil(bounds.size.height)); }}/>
  </Scroll>;
}

export function MarkdownPreview(props: PreviewProps) {
  const dir = props.officeParts;
  if (dir) {
    const first = {body:props.body,officeImages:props.officeImages,officeSheets:props.officeSheets,
      officeSlides:props.officeSlides,more:dir.more ?? (dir.kind === "xlsx" || dir.count > 1)};
    return <OfficeSessionPreview directory={dir} first={first} request={props.request} zh={props.zh} scale={props.scale}
      keyboard={props.keyboard} onSidebar={props.onSidebar} railWidth={props.railWidth} headerInset={props.headerInset}
      onReady={props.onReady} onBody={props.onOfficeBody} onActionFocus={props.onActionFocus}
      renderBody={fragment => {
        if (dir.kind === "xlsx") {
          const sheets = fragment === first && props.worksheets ? props.worksheets : worksheetPreview(fragment.body);
          if (sheets.length === 1) return <WorkbookPreview headerInset={0} sheets={sheets} zh={props.zh}
            openingSize={props.openingSize} scale={props.scale} hints={fragment.officeSheets} onReady={props.onReady}
            onActionFocus={props.onActionFocus}/>;
        }
        return <ReadingPreview {...props} headerInset={0} onSidebar={undefined} railWidth={undefined}
          body={fragment.body} officeImages={fragment.officeImages}/>;
      }}/>;
  }
  if (props.officeSlides?.length) return <SlidesPreview {...props} slides={props.officeSlides}/>;
  if (props.workbook) {
    const sheets = props.worksheets ?? worksheetPreview(props.body);
    if (sheets.length) return <WorkbookPreview headerInset={props.headerInset} sheets={sheets} zh={props.zh} openingSize={props.openingSize}
      scale={props.scale} hints={props.officeSheets} onReady={props.onReady} onActionFocus={props.onActionFocus}/>;
  }
  return <ReadingPreview {...props}/>;
}

function ReadingPreview(props: PreviewProps) {
  const source = props.body;
  const {width:plannedWidth, seed, stages:preparedStages} = props.takeOpening?.() ?? {};
  const seeded = Boolean(seed);
  const readingPosition = props.readingPosition;
  const targetLine = readingPosition?.line ?? 0;
  const lineCount = readingPosition ? markdownLineCount(source) : 0;
  const zoom = (size:number) => size * props.scale;
  const images = props.officeImages?.length ? new Map(props.officeImages.map(image => ["../" + image.asset,image])) : undefined;
  const resolveImage = (url:string) => {
    const image = images?.get(url);
    if (image) runnerBudget.account("office",join(dirname(dirname(props.request)),image.asset),image.imageWidth,image.imageHeight);
    return image ? {src:pathToFileURL(join(dirname(dirname(props.request)),image.asset)).href,
      width:image.width,height:image.height} : undefined;
  };
  const styles = ():TextViewStyles => readingStyles(props.styles,props.scale);
  function renderImage(image:TextViewImage) {
    const width = typeof image.width === "number" ? image.width : 240;
    const height = typeof image.height === "number" ? image.height : 160;
    return <Image src={image.src} accessibilityLabel={image.alt === "Embedded image"
      ? (props.zh ? "文档内嵌图片" : "Embedded image") : image.alt}
      style={{width:zoom(width),maxWidth:"100%",aspectRatio:width / height,objectFit:"contain"}}/>;
  }
  const first = seed ? {text:"",complete:false,plain:false} : firstMarkdownFrame(source, props.openingSize.height, props.scale);
  let firstDocument: ReturnType<typeof TextView.parse> | undefined;
  if (!targetLine && !first.plain && hasTableBreak(first.text)) {
    try { firstDocument = parseMarkdownTables(first.text, props.office ? officeOptions : {...markdownOptions,math:false}); }
    catch { first.plain = true; }
  }
  // Only a host that owns the source can resolve document-local file links.
  // Do not resolve targets against a staging directory or shell-open local paths.
  const linkPress = !props.office && props.onFileLink ? ({url}:{url:string}) => {
    if (/^https?:\/\//i.test(url)) void openUrl(url).catch(() => {});
    else if (url && !url.startsWith("#")) props.onFileLink?.(url);
  } : undefined;
  const links = props.office || linkPress ? "report" : "open";
  const mode = signal<"first" | "short" | "source" | "formatted">(seed ? "formatted" : "first");
  const shortDocument = signal<ReturnType<typeof TextView.parse> | undefined>(undefined);
  const sections = signal<Section[]>(seed?.sections ?? []);
  const outline = signal<OutlineEntry[]>(seed?.outline ?? []);
  const outlineTree = computed(() => buildMarkdownOutline(outline()));
  const outlineWidth = computed(() => plannedWidth || markdownOutlineWidth(outlineTree()));
  const activeSection = signal<number | undefined>(undefined);
  const open = signal(Boolean(plannedWidth));
  const toggle = (value:boolean, restoring = false) => {
    batch(() => {
      open.set(value);
      if (!value) activeSection.set(undefined);
    });
    if (!value) {
      jumpRevision++;
      releaseOutlineJump();
    }
    props.onSidebar?.(value ? outlineWidth() : 0,restoring);
  };
  cleanup(() => { if (open()) props.onSidebar?.(0); });
  const onOutline = props.onOutline;
  if (onOutline) effect(() => {
    if (mode() !== "formatted" || !outline().length) return;
    onOutline({isOpen:open,toggle:() => toggle(!open())});
    return () => onOutline(null);
  });
  let plainBlocks: Parameters<typeof plainBlockText>[0] = seed?.plainBlocks ?? [];
  let tables: TextViewTable[] = seed?.tables ?? [];
  let list: ListRef | undefined;
  let readingEnd: ViewRef | undefined;
  let plainEditor: EditorRef | undefined;
  let offset = 0, firstOffset = 0;
  let firstScroll: ScrollEvent | undefined;
  let initialRow = seed && targetLine ? markdownRowAt(markdownRowLines(seed.sections,lineCount),targetLine) : undefined;
  let restoreFrame: number | undefined;
  let restored = !targetLine;
  let restoredAt: { index:number; offset:number } | null = null;
  const rowHeights = new WeakMap<Section,number>();
  const headerInset = () => props.headerInset ?? chrome.height;
  // Only the inline fallback needs an extra row. The main preview's toggle lives in PreviewChrome.
  const inlineOutline = () => !onOutline && (open() || outline().length > 0);
  const readerTop = () => headerInset() + (inlineOutline() ? chrome.control : 0);
  const listPaddingTop = () => readerTop() + zoom(space.sm);
  const listPaddingBottom = () => zoom(space.reading);
  const estimatedRowHeight = () => zoom(readingPosition ? 54 : sectionSize * 24);
  let spyFrame: number | undefined;
  const readingHeight = signal(0);
  let spyMeasuring = false, spyQueued = false, disposed = false;
  let jumpTimer: ReturnType<typeof setTimeout> | undefined;
  let jumpRevision = 0;
  function releaseOutlineJump() {
    clearTimeout(jumpTimer);
    jumpTimer = undefined;
  }
  function deferOutlineSpy() {
    clearTimeout(jumpTimer);
    jumpTimer = setTimeout(releaseOutlineJump,outlineJumpQuietMs);
  }
  function spyAllowed() {
    return !disposed && restored && open() && mode() === "formatted" && jumpTimer === undefined;
  }
  function scheduleOutlineSpy() {
    if (!spyAllowed() || spyFrame !== undefined) return;
    if (spyMeasuring) { spyQueued = true; return; }
    spyFrame = requestAnimationFrame(() => {
      spyFrame = undefined;
      const current = list, revision = jumpRevision;
      if (!current || !spyAllowed()) return;
      spyMeasuring = true;
      const marker = readingEnd;
      const rows = sections();
      // Query both views in the same layout turn. An unavailable footer must not
      // suppress the ordinary reading-line update.
      const endMeasure = marker?.measure().catch(() => null);
      const frameMeasure = marker && current.measure().catch(() => null);
      void Promise.all([current.measureScrollPosition(),endMeasure,frameMeasure]).then(([position,end,frame]) => {
        if (!position || list !== current || revision !== jumpRevision || !spyAllowed()) return;
        if (rows !== sections() || !rows[position.index]) return;
        const measuredHeight = (index:number) => rowHeights.get(rows[index]);
        const height = readingHeight();
        const atEnd = marker === readingEnd && end && frame && end.bounds.size.height > 0 &&
          markdownAtMeasuredEnd(position,listPaddingTop(),
            end.pagePosition.y - frame.pagePosition.y + end.bounds.size.height,
            frame.bounds.size.height);
        activeSection.set(atEnd ? outline().at(-1)?.section :
          activeMarkdownSection(outline(),position,markdownReadingEdge(headerInset(),height),rows.length,
            index => measuredHeight(index) || estimatedRowHeight(), index => zoom(rows[index].inset)));
      }).catch(() => {}).finally(() => {
        spyMeasuring = false;
        if (spyQueued) { spyQueued = false; scheduleOutlineSpy(); }
      });
    });
  }
  function onReadingScroll() {
    // A title click selects its destination immediately. Ignore intermediate sections while it scrolls there.
    if (jumpTimer !== undefined) deferOutlineSpy();
    else scheduleOutlineSpy();
  }
  function jumpToSection(index:number) {
    if (!list) return;
    jumpRevision++;
    deferOutlineSpy();
    activeSection.set(index);
    list.scrollToIndex({index,animated:!reduceMotion(),viewPosition:0,
      viewOffset:headerInset() + space.xs - zoom(sections()[index].inset)});
  }
  effect(() => {
    if (!open() || mode() !== "formatted") return;
    // Recheck when the overlay or document scale moves the readable edge without a scroll event.
    headerInset();
    readingHeight();
    estimatedRowHeight();
    outline();
    scheduleOutlineSpy();
  });
  cleanup(() => {
    disposed = true;
    cancelAnimationFrame(spyFrame);
    releaseOutlineJump();
  });
  readingPosition?.register(async () => {
    if (!restored) return targetLine;
    const current = mode();
    if (current === "formatted" && list) {
      const position = await list.measureScrollPosition();
      const rows = sections();
      if (!position || !rows[position.index] || position.index === 0 && position.offset < 0) return 0;
      if (restoredAt?.index === position.index && Math.abs(restoredAt.offset - position.offset) < 0.5) return targetLine;
      // The auto-hiding window bar overlays the list; the readable edge is below it.
      let index = position.index, y = position.offset + (props.headerInset ?? chrome.height);
      let height = rowHeights.get(rows[index]);
      while (height && y >= height && index + 1 < rows.length) {
        y -= height;
        height = rowHeights.get(rows[++index]);
      }
      const lines = markdownRowLines(rows,lineCount);
      const start = lines[index], end = lines[index + 1], inset = zoom(rows[index].inset);
      const fraction = height ? Math.max(0,Math.min(1,(y - inset) / Math.max(1,height - inset))) : 0;
      return start + (end - start) * fraction;
    }
    if (plainEditor) return (await plainEditor.visibleRange()).start.line;
    // Only the bounded first frame is present before the full plan arrives.
    return firstScroll ? Math.max(0,Math.min(1, offset / Math.max(1,firstScroll.contentSize.height))) *
      markdownLineCount(current === "first" ? first.text : source) : 0;
  });
  let stages = preparedStages;
  function hydrationOptions() {
    return props.office ? {...officeOptions,images:!!images} : {...markdownOptions,math:source.includes("$")};
  }
  const parseRich:typeof TextView.parse = (body, options) =>
    prepareRichMarkdown(parseMarkdownTables(body, options), !!props.office, resolveImage);
  let reported: boolean | undefined;
  let frame: number | undefined, readyFrame: number | undefined;
  cleanup(() => { cancelAnimationFrame(frame); cancelAnimationFrame(readyFrame); cancelAnimationFrame(restoreFrame); stages = undefined; });
  if (targetLine && !seed) frame = requestAnimationFrame(hydrate);
  function ready({ bounds }: { bounds: Bounds }) {
    const plain = mode() === "source";
    if (bounds.size.width <= 0 || reported === plain) return;
    const firstPaint = reported === undefined;
    reported = plain;
    cancelAnimationFrame(readyFrame);
    readyFrame = requestAnimationFrame(() => {
      readyFrame = undefined;
      props.onReady(plain);
      if (firstPaint && !targetLine && (!seeded || stages)) frame = requestAnimationFrame(hydrate);
    });
  }
  function plainReady(event: { bounds:Bounds }) {
    ready(event);
    if (mode() !== "source" || !plainEditor || restored || restoreFrame !== undefined || event.bounds.size.height <= 0) return;
    const editor = plainEditor;
    restoreFrame = requestAnimationFrame(() => {
      restoreFrame = undefined;
      if (mode() !== "source" || editor !== plainEditor) return;
      restored = true;
      void placeMarkdownEditor(editor,targetLine,() => mode() === "source" && editor === plainEditor).catch(() => {});
    });
  }
  function recordRow(section: Section, index:number, height:number) {
    if (rowHeights.get(section) !== height) {
      rowHeights.set(section,height);
      scheduleOutlineSpy();
    }
    if (restored || restoreFrame !== undefined || initialRow?.index !== index || height <= 0) return;
    const inset = zoom(section.inset);
    const y = inset + initialRow.fraction * Math.max(1,height - inset);
    // The list starts on the target row; refine the offset when that row is measured.
    restoreFrame = requestAnimationFrame(() => {
      restoreFrame = undefined;
      if (mode() !== "formatted" || !list) return;
      list.scrollToIndex({index,viewOffset:(props.headerInset ?? chrome.height) - y,animated:false});
      void list.measureScrollPosition().then(position => { restoredAt = position; })
        .catch(() => {}).finally(() => { restored = true; scheduleOutlineSpy(); });
    });
  }
  function hydrate() {
    frame = undefined;
    if (!stages) {
      const options = hydrationOptions();
      const rich = !!images || !props.office && (options.math || source.includes("mermaid"));
      stages = stageMarkdownPreview(source, rich ? parseRich : parseMarkdownTables, options,
        hasMarkdownHeadingSyntax(source),!!readingPosition);
    }
    const deadline = Date.now() + 5;
    const append: Section[] = [];
    for (let i = 0; i < 128; i++) {
      const step = stages.next();
      if (step.done) {
        stages = undefined;
        if (step.value.kind === "source") {
          if (props.initialOutlineOpen) toggle(false,true);
          mode.set("source");
          return;
        }
        if (step.value.kind === "formatted") {
          publish(append,true);
          if (!sections().length && targetLine) { restored = true; mode.set("short"); }
          outline.set(step.value.outline);
          const count = step.value.outline.length;
          if (plannedWidth !== undefined) return; // The frame and rail were set together before mounting.
          if (props.initialOutlineOpen !== undefined) toggle(props.initialOutlineOpen && count > 0,true);
          else if (autoOpenOutline(count,count > 0 && count <= 5 && documentExceedsViewports(
            {body:source,markdown:true,lineNumbers:false},props.openingSize,3))) toggle(true);
        } else {
          if (props.initialOutlineOpen) toggle(false,true);
          const options = hydrationOptions(); // The "short" plan fits in 4 KiB.
          const rich = !!images || !props.office && (options.math || source.includes("mermaid"));
          if (!first.complete || rich) {
            firstOffset = offset;
            try {
              batch(() => { shortDocument.set(rich ? parseRich(source, options) :
                hasTableBreak(source) ? parseMarkdownTables(source,options) : undefined); mode.set("short"); });
            } catch { mode.set("source"); }
          }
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
  function publish(append: Section[], done = false) {
    if (!append.length && !done) return;
    batch(() => {
      if (append.length) sections.update(current => current.concat(append));
      if (mode() === "first") {
        if (!sections().length) return;
        if (targetLine) {
          if (!done) return;
          initialRow = markdownRowAt(markdownRowLines(sections(),lineCount),targetLine);
        } else firstOffset = offset;
      }
      mode.set("formatted");
    });
  }
  function fallbackToSource() {
    cancelAnimationFrame(frame);
    stages = undefined;
    if (open()) toggle(false,true);
    mode.set("source");
  }
  const renderCustom = (node: TextViewCustomNode) => {
    if (node.name === diagramBlock && typeof node.data === "string") {
      const code = node.data;
      return <LazyMermaid code={code} zh={props.zh} scale={props.scale} fallback={() =>
        <TextView document={{blocks:[{type:"codeBlock",language:"mermaid",code}]}} style={column} styles={styles()} selectable/>}/>;
    }
    if (typeof node.data !== "number") return null;
    const id = node.data;
    if (node.name === plainBlockName)
      return <PlainBlock scale={props.scale} readText={() => plainBlockText(plainBlocks, id, TextView.plainText)}
        onFailure={fallbackToSource}/>;
    const table = node.name === tableBlockName ? tables[id] : undefined;
    if (!table) return null;
    const rows = table.rows ?? [];
    const frameHeight = () => readingHeight() || props.openingSize.height;
    // Extremely wide grids keep their two-axis window; a short matrix must
    // never switch to a single-line spreadsheet merely for having eight columns.
    const cols = table.head.length;
    if (rows.length <= inlineTableRows && (cols <= 32 || cols <= 64 && cols * (rows.length + 1) <= 512))
      return <InlineMarkdownTable table={table} styles={styles()}
        openingWidth={props.openingSize.width - zoom(readingInset * 2)}
        links={links} onLinkPress={linkPress} scale={props.scale} height={frameHeight()} renderImage={images ? renderImage : undefined}/>;
    if (cols <= 32) {
      return <TallMarkdownTable table={table} styles={styles()} links={links} onLinkPress={linkPress} scale={props.scale}
        label={props.zh ? "表格" : "Table"} height={tallTableViewport(frameHeight() / props.scale) * props.scale}
        openingWidth={props.openingSize.width - zoom(readingInset * 2)} onActionFocus={props.onActionFocus}/>;
    }
    function columns(cells: TextViewTable["head"], window?: ColumnWindow) {
      const values: string[] = [];
      for (const cell of cells) {
        if (window && values.length >= window.end) break;
        values.push(!window || values.length >= window.start ? inlineLabel(cell.content) : "");
        values.push(...Array<string>(Math.min(128, Math.max(0, (cell.colspan ?? 1) - 1))).fill(""));
      }
      return values;
    }
    return <PreviewGrid scale={props.scale} grid={{ headers:columns(table.head), rowCount:rows.length, readRow:(i, window) => columns(rows[i], window) }}
      label={props.zh ? "表格" : "Table"} height={embeddedGridHeight(rows.length,frameHeight() / props.scale)}
      openingWidth={props.openingSize.width - readingInset * 2} onActionFocus={props.onActionFocus}/>;
  };
  function render(current: ReturnType<typeof mode>) {
    if (current === "first" && targetLine) return <View style={viewport}/>;
    if (current === "source" || (current === "first" && first.plain))
      return <View style={{ ...viewport, paddingTop: (props.headerInset ?? chrome.height) + zoom(space.xs), paddingHorizontal: zoom(space.sm) }}>
        <Editor fontSize={zoom(13)} lineHeight={zoom(20)} value={current === "source" ? source : first.text}
          style={{ ...viewport, backgroundColor: palette.canvas }} onLayout={plainReady}
          ref={readingPosition ? ref => { plainEditor = ref; } : undefined}
          readOnly softWrap highlighting={false} activeLine={false} scrollBeyondLastLine={false}/>
      </View>;
    if (current === "first" || current === "short") {
      const document = current === "short" ? shortDocument() : firstDocument;
      const body = current === "short" ? source : first.text;
      return <Scroll style={viewport} contentOffset={{y:firstOffset}} onScroll={e => { offset = e.offset.y; firstScroll = e; }}
        contentStyle={{...stack,paddingTop:(props.headerInset ?? chrome.height) + zoom(space.sm),paddingBottom:zoom(space.reading),paddingHorizontal:zoom(readingInset),alignItems:"center"}}>
        <TextView markdown={document ? undefined : body} document={document}
          options={props.office ? officeOptions : {...markdownOptions,math:false}}
          links={current === "short" || first.complete ? links : "report"}
          onLinkPress={current === "short" || first.complete ? linkPress : undefined} selectable style={column}
          styles={styles()} renderCustom={document ? renderCustom : undefined}
          renderImage={images ? renderImage : undefined} onLayout={ready}/>
      </Scroll>;
    }
    return <View style={{...viewport,flexDirection:"row"}} selectable onLayout={reported === undefined ? ready : undefined}>
      <If when={open() || outline().length > 0}>
        <MarkdownOutline tree={outlineTree()} activeSection={activeSection()} zh={props.zh} onActionFocus={props.onActionFocus}
          open={open()} width={zoom(props.railWidth ?? (open() ? outlineWidth() : 0))} top={readerTop()}
          onJump={jumpToSection}/>
      </If>
      <List ref={ref => { list = ref; }} testID="markdown-reading" each={sections()} estimatedItemSize={estimatedRowHeight()}
        onLayout={({bounds}) => readingHeight.set(bounds.size.height)}
        onScroll={open() ? onReadingScroll : undefined} onWheel={open() ? releaseOutlineJump : undefined}
        onScrollDragStart={open() ? releaseOutlineJump : undefined}
        initialScrollIndex={initialRow?.index}
        contentOffset={initialRow ? undefined : { y:firstOffset }} style={{flex:1,minWidth:0,minHeight:0}}
        contentStyle={{paddingTop:listPaddingTop()}}
        footer={<View testID="markdown-reading-end" ref={ref => { readingEnd = ref; }} accessibilityElementsHidden
          style={{height:listPaddingBottom(),pointerEvents:"none"}}/>}>
        {(section,index) => <View testID={`markdown-section-${index()}`} style={{...stack,alignItems:"center",paddingHorizontal:zoom(readingInset),paddingTop:zoom(section().inset)}}
          onLayout={readingPosition || outline().length ? ({bounds}) => recordRow(section(),index(),bounds.size.height) : undefined}>
          <TextView document={section().document} links={links} onLinkPress={linkPress} selectable style={column}
            styles={section().noteContinuation
              ? {...styles(),root:[styles().root,{color:palette.muted},styles().footnotes,{paddingLeft:zoom(space.md)}]}
              : styles()} renderCustom={renderCustom} renderImage={images ? renderImage : undefined}/>
        </View>}
      </List>
      <If when={inlineOutline() && outline().length > 0}>
        <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
          style={{position:"absolute",zIndex:1,top:headerInset(),left:space.xs}}>
          <ChromeButton icon="outline" label={props.zh ? "大纲" : "Outline"} selected={open()} onPress={() => toggle(!open())}/>
        </View>
      </If>
    </View>;
  }
  return <>{() => render(mode())}</>;
}

function WorkbookPreview(props: { headerInset?:number; sheets: Worksheet[]; zh: boolean; openingSize: Bounds["size"]; scale:number;
  hints?:OfficeSheet[]; onReady: (plain: boolean) => void;
  onActionFocus: (focused: boolean) => void }) {
  const index = signal(0), n = (size:number) => size * props.scale;
  const current = () => props.sheets[index()];
  let frame: number | undefined;
  cleanup(() => cancelAnimationFrame(frame));
  return <View style={{...viewport,paddingTop:(props.headerInset ?? chrome.height) + space.sm,paddingHorizontal:n(space.md),paddingBottom:n(space.md),gap:n(space.sm)}}
    onLayout={({bounds}) => {
      if (frame === undefined && bounds.size.width > 0) frame = requestAnimationFrame(() => props.onReady(false));
    }}>
    <View style={{flexDirection:"row",alignItems:"center",gap:space.sm}}>
      <View style={{flex:1,minWidth:0,flexDirection:"column",gap:space.xs}}>
        <Text style={{color:palette.fg,fontSize:n(type.h3),fontWeight:"600",numberOfLines:1}}>{current().name}</Text>
        <Text style={{color:palette.fg,fontSize:n(type.chrome),numberOfLines:2}}>{current().caption}</Text>
      </View>
      {props.sheets.length > 1 ? <View style={{flexDirection:"row",alignItems:"center",gap:space.xs}}
        onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}>
        <ChromeButton icon="previous" label={props.zh ? "上一张工作表" : "Previous sheet"} disabled={index() === 0}
          onPress={() => index.update(i => Math.max(0, i - 1))}/>
        <Text style={{color:palette.fg,fontSize:n(type.chrome)}}>{`${index() + 1} / ${props.sheets.length}`}</Text>
        <ChromeButton icon="next" label={props.zh ? "下一张工作表" : "Next sheet"} disabled={index() + 1 === props.sheets.length}
          onPress={() => index.update(i => Math.min(props.sheets.length - 1, i + 1))}/>
      </View> : null}
    </View>
    <Each of={[index()]} key={value => value}>
      {sheet => {
        const grid = props.sheets[sheet()].grid;
        return grid ? <PreviewGrid grid={grid} label={props.sheets[sheet()].name} worksheet scale={props.scale}
          sheet={props.hints?.[sheet()]} openingWidth={props.openingSize.width - space.md * 2}
          openingHeight={props.openingSize.height - chrome.height - 76} onActionFocus={props.onActionFocus}/> : null;
      }}
    </Each>
  </View>;
}


function SlidesPreview(props:PreviewProps & {slides:OfficeSlide[]}) {
  const sections = slideSections(props.body), selected = signal(props.slides[0].index);
  const n = (size:number) => size * props.scale;
  let ready:number | undefined;
  const visual = props.slides.some(slide => slide.frame);
  const failed = signal(0);
  let list:ListRef | undefined;
  const turn = (delta:number) => {
    const page = Math.max(1, Math.min(props.slides.length,selected()+delta));
    selected.set(page);
    list?.scrollToIndex({index:page-1,viewPosition:0.5,animated:false});
  };
  effect(() => props.keyboard?.() && props.slides.length > 1 ?
    keymap.bind({left:()=>turn(-1),up:()=>turn(-1),right:()=>turn(1),down:()=>turn(1)}, {when:"always",overFocused:true}) : undefined);
  cleanup(() => { cancelAnimationFrame(ready); if (visual) props.onSidebar?.(0); });
  return <View style={{flex:1,minHeight:0,width:"100%",paddingTop:(props.headerInset ?? chrome.height) + space.xs,flexDirection:"row"}}
    onLayout={({bounds}) => {
      if (ready === undefined && bounds.size.width > 0) ready = requestAnimationFrame(() => {
        props.onReady(false);
        if (visual) props.onSidebar?.(150);
      });
    }}>
    <List ref={ref => { list=ref; }} each={props.slides} keyExtractor={slide => String(slide.index)} estimatedItemSize={n(88)}
      accessibilityLabel={props.zh ? "幻灯片导航" : "Slide navigation"}
      onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
      style={{flexDirection:"column",width:n(visual ? props.railWidth ?? 150 : 150),maxWidth:"40%",borderRightWidth:1,borderColor:palette.line,paddingHorizontal:n(space.xs)}}>
      {slide => <Button accessibilityLabel={`${props.zh ? "幻灯片" : "Slide"} ${slide().index}: ${slide().title}`}
        selected={selected() === slide().index} onPress={() => selected.set(slide().index)}
        style={{...stack,minHeight:n(86),justifyContent:"center",padding:n(space.sm),gap:n(space.xs),
          borderBottomWidth:1,borderColor:palette.line,backgroundColor:selected() === slide().index ? palette.selected : palette.canvas}}
        hoverStyle={{backgroundColor:selected() === slide().index ? palette.selected : palette.hover}}
        focusVisibleStyle={{outlineWidth:2,outlineStyle:"solid",outlineColor:palette.focus,outlineOffset:-2}}>
        <Text style={{color:palette.fg,fontSize:n(type.chrome),fontWeight:selected() === slide().index ? "600" : "400",numberOfLines:2}}>
          {slide().index} · {slide().title}
        </Text>
        {slide().snippet !== slide().title ? <Text style={{color:palette.secondary,fontSize:n(type.small),numberOfLines:2}}>
          {slide().snippet}</Text> : null}
      </Button>}
    </List>
    <Each of={[selected()]} key={index => index}>{index => <>{() => props.slides[index()-1].frame && failed() !== index() ?
      <Image src={pathToFileURL(join(dirname(dirname(props.request)),props.slides[index()-1].frame!.asset)).href}
        onLoad={() => { const frame = props.slides[index()-1].frame!;
          runnerBudget.account("office",join(dirname(dirname(props.request)),frame.asset),frame.width,frame.height); }}
        accessibilityLabel={props.slides[index()-1].title} fadeDuration={0} onError={() => failed.set(index())}
        style={{flex:1,minWidth:0,height:"100%",objectFit:"contain"}}/> : <Scroll style={{flex:1,minWidth:0}}
      contentStyle={{...stack,paddingHorizontal:n(space.lg),paddingVertical:n(space.sm)}}>
      {sections.has(index()) ? <TextView markdown={sections.get(index())!} options={officeOptions}
        links="report" selectable styles={readingStyles(props.styles,props.scale)}/> :
        <Text style={{color:palette.fg,fontSize:n(type.body)}}>{props.zh ? "此页超出正文预览范围。" : "This slide is outside the excerpt."}</Text>}
    </Scroll>}</>}</Each>
  </View>;
}
