import { lstat, readFile } from "fs/promises";
import { dirname, join } from "path";
import { archivePageOffer, isFontSpecimen, isOfficeMarkdown, isOverview, isPlayback, isRaster, isTextPaging, isVisualSource,
  stagedTextLimit as textLimit, validFolderPages, validOfficeFields, whole, type FolderPages, type FontSpecimen,
  type OfficeImage, type OfficeSheet, type OfficeSlide, type Overview, type Playback, type TextPaging, type VisualSource } from "./preview-content";
import { explorerSelectionFrom, isNavigable, type ExplorerSelection, type Navigable } from "./preview-interaction";
import { isNotice, readOnlyFrom, type Notice, type ReadOnlyReason } from "./preview-notice";
import { optionalStat } from "./request-files";
import { partOffer, type PartOffer } from "./session-parts";
import { officeDirectory, type OfficeDirectory } from "./office-directory";
import type { inertSvg } from "./visual-source";
import type { graphvizSource } from "./graphviz.ts";
import { requireCurrent } from "./load-generation";
import { checkOfficeAssets } from "./office-assets";
import { isSqlitePreview, type SqlitePreview } from "./sqlite-preview.ts";
import type { Notebook } from "./notebook-preview.ts";

export type Item = {
  request: string; name: string; size: number; openable: boolean; zh: boolean;
  image?: string; width?: number; height?: number; body?: string; ext?: string; truncated?: boolean;
  bodyFormat?: "office-markdown";
  graphviz?: ReturnType<typeof graphvizSource>["graphviz"];
  notebook?: true; notebookContent?: Notebook;
  imageWidth?: number; imageHeight?: number; poster?: boolean; pageCount?: number; page?: number;
  pdfText?: true; pdfTextPage?: true;
  sessionParts?: PartOffer;
  playbackPending?: true;
  officeParts?: OfficeDirectory;
  overview?: Overview; media?: Playback; sqlite?: SqlitePreview; folderPages?: FolderPages; archiveEntry?: true; archiveFormat?: string;
  editable?: boolean; saveMode?: "manual"; notice?: Notice; noticeDetail?: string;
  readOnlyReason?: ReadOnlyReason; encoding?: string; visualSource?: VisualSource; locatable?: boolean;
  fileActionHost?: number;
  childWindow?: "markdown" | "folder";
  navigable?: Navigable; explorerSelection?: ExplorerSelection; reloadable?: true; supersedes?: string;
  sourceChanges?: true;
  textPaging?: TextPaging; videoFrame?: true; font?: FontSpecimen;
  officeImages?: OfficeImage[]; officeSheets?: OfficeSheet[]; officeSlides?: OfficeSlide[];
  svgPreview?: ReturnType<typeof inertSvg>;
};

export async function previewPayload(value: unknown, request: string, supersedes?: string, nested = false,
    current:() => boolean = () => true, prepare?:(checked:Item) => void | Promise<void>): Promise<Item> {
  requireCurrent(current);
  let data = value as Item;
  if (!data || typeof data !== "object" || Array.isArray(data)) throw Error("Invalid request");
  if (data.playbackPending === true) {
    // prepareFirst never contains a playable reference. Derive an expected
    // basename for validating the later acknowledgement; isPlayback still
    // checks the full extension allowlist, duration, dimensions and byte cap.
    if (!data.media || typeof data.media !== "object" || Array.isArray(data.media) ||
        data.media.asset !== undefined || typeof data.name !== "string" || data.name.length > 255) throw Error("Invalid pending media");
    const ext = /\.([a-z0-9]+)$/i.exec(data.name)?.[1].toLowerCase();
    data = {...data,media:{...data.media,asset:"media." + ext}};
  }
  const has = (key: keyof Item) => data[key] !== undefined;
  const dot = typeof data.name === "string" && /\.(?:dot|gv)$/i.test(data.name) && data.overview?.kind !== "folder";
  if (typeof data.name !== "string" || data.name.length > 255 ||
      has("graphviz") || (dot && ((!has("body") && !has("notice")) || has("visualSource") || has("textPaging") ||
        has("saveMode") || data.editable === true || (has("truncated") && typeof data.truncated !== "boolean"))) ||
      !validOfficeFields(data) || has("notebookContent") ||
      !Number.isSafeInteger(data.size) || data.size < 0 ||
      Number(has("notice")) + Number(has("image")) + Number(has("body")) + Number(has("overview")) +
        Number(has("media")) + Number(has("sqlite")) + Number(has("notebook")) !== 1 ||
      (has("notebook") && (data.notebook !== true || nested || !/\.ipynb$/i.test(data.name))) ||
      ((has("notebook") || has("body") && /\.ipynb$/i.test(data.name)) &&
        (has("visualSource") || has("textPaging") || has("saveMode") || data.editable === true)) ||
      (has("encoding") && (typeof data.encoding !== "string" || !/^[a-z\d-]{1,24}$/i.test(data.encoding))) ||
      (has("locatable") && typeof data.locatable !== "boolean") ||
      (has("navigable") && !isNavigable(data.navigable)) ||
      (has("reloadable") && data.reloadable !== true && data.reloadable !== false) ||
      (!nested && has("sourceChanges") && (data.sourceChanges !== true || data.reloadable !== true)) ||
      (has("noticeDetail") && (typeof data.noticeDetail !== "string" || data.noticeDetail.length > 1000)) ||
      (has("pageCount") && (!has("image") || data.poster === true || !whole(data.pageCount, 1, 0x7fffffff))) ||
      (has("page") && (!has("pageCount") || !whole(data.page, 1, data.pageCount))) ||
      (has("pdfText") && (data.pdfText !== true || !has("page"))) ||
      (has("pdfTextPage") && (data.pdfTextPage !== true || !has("page"))) ||
      (has("visualSource") && (!isVisualSource(data.visualSource, has("body"), has("image")) || has("page"))) ||
      (has("textPaging") && (!has("body") || isOfficeMarkdown(data) || has("visualSource") ||
        data.editable === true || has("saveMode") || !isTextPaging(data.textPaging, data.size))) ||
      (has("videoFrame") && (data.videoFrame !== true || data.media?.kind !== "video")) ||
      (has("font") && (!has("image") || has("pageCount") || has("visualSource") || data.poster === true || !isFontSpecimen(data.font))) ||
      (has("folderPages") && !validFolderPages(data.folderPages, data.overview)) ||
      (has("archiveEntry") && (data.archiveEntry !== true || !has("overview") || data.overview?.kind === "folder")) ||
      (has("archiveFormat") && (!has("overview") || typeof data.archiveFormat !== "string" ||
        !/^(?:zip|rar|7z|tar|gz|tgz|bz2|xz)$/.test(data.archiveFormat))) ||
      (has("notice") ? !isNotice(data.notice) : has("image") ? !isRaster(data) :
        has("overview") ? !isOverview(data.overview) : has("media") ? !isPlayback(data.media, data.size) :
          has("sqlite") ? nested || !/\.(?:sqlite3?|db)$/i.test(data.name) || !isSqlitePreview(data.sqlite) ||
            data.editable === true || has("saveMode") :
          !has("notebook") && (typeof data.body !== "string" || data.body.length > textLimit))) throw Error("Invalid request");
  if (dot && typeof data.body === "string") {
    if (/[\x00-\x08\x0b\x0e-\x1f\x7f-\x9f\ufffe\uffff]/.test(data.body)) {
      data = {...data,body:undefined,notice:{kind:"failed",code:"invalid-text"}};
    } else {
      const {graphvizSource} = await import("./graphviz.ts");
      requireCurrent(current);
      data = {...data,...graphvizSource(data.body,data.size,!!data.truncated),ext:"dot"};
    }
  }
  if (data.notebook || !nested && has("body") && /\.ipynb$/i.test(data.name)) {
    const { parseNotebook, notebookBytes } = await import("./notebook-preview.ts");
    let result:ReturnType<typeof parseNotebook> = {code:"notebook-limit"};
    if (data.size <= notebookBytes && !data.truncated) {
      let source = data.body;
      if (data.notebook) {
        const path = join(dirname(request),"notebook.json");
        const info = await lstat(path);
        if (!info.isFile() || info.size !== data.size) throw Error("Invalid staged notebook");
        requireCurrent(current);
        const bytes = await readFile(path);
        if (bytes.length !== info.size) throw Error("Notebook changed while reading");
        try { source = new TextDecoder("utf-8",{fatal:true}).decode(bytes); } catch { source = ""; }
      }
      requireCurrent(current);
      result = parseNotebook(source!);
    }
    data = {...data,body:undefined,ext:"ipynb",truncated:undefined,notebook:undefined,
      ...("content" in result ? {notebookContent:result.content} :
        {notice:{kind:result.code === "notebook-limit" ? "limit" : "failed",code:result.code} as Notice})};
  }
  if (data.visualSource?.kind === "svg" && data.visualSource.staged) {
    if (data.body !== "" || data.truncated || data.size > 2 * 1024 * 1024) throw Error("Invalid SVG request");
    const path = join(dirname(request), "source.txt");
    const info = await lstat(path);
    if (!info.isFile() || info.size > 3 * data.size) throw Error("Invalid SVG source");
    const body = await readFile(path, "utf8");
    if (body.length > 2 * 1024 * 1024) throw Error("Invalid SVG source");
    data = {...data, body};
  }
  const readOnlyReason = data.notice || data.textPaging ? undefined : readOnlyFrom({...data, encoding:data.encoding?.toLowerCase()});
  const canEdit = !dot && !nested && !data.textPaging && !isOfficeMarkdown(data) && !readOnlyReason && data.visualSource?.kind !== "svg" &&
    typeof data.body === "string" && !data.truncated;
  const manual = canEdit && data.saveMode === "manual";
  const svg = data.visualSource?.kind === "svg" && !data.truncated ? await import("./visual-source") : undefined;
  requireCurrent(current);
  const directory = !nested && data.officeParts !== undefined ? officeDirectory(data) : undefined;
  const sessionParts = nested ? undefined : partOffer(data.sessionParts,request,
    archivePageOffer(data.overview) ? "archive" : data.media && data.playbackPending === true ? "media" :
      directory ? "office" : data.sqlite ? "sqlite" : data.overview?.kind === "folder" ? "folder" : data.page !== undefined ? "pdf" : undefined);
  if (has("playbackPending") && (data.playbackPending !== true || !data.media || sessionParts?.kind !== "media"))
    throw Error("Invalid pending playback");
  if (data.sqlite && data.sqlite.tables.length > 1 && sessionParts?.kind !== "sqlite")
    throw Error("Missing SQLite table session");
  const explorerSelection = explorerSelectionFrom(data.explorerSelection, request, nested);
  const next: Item = { ...data, request, readOnlyReason, saveMode: manual ? "manual" : undefined,
    childWindow:!nested && (data.childWindow === "folder" && data.overview?.kind === "folder" ||
      data.childWindow === "markdown" && typeof data.body === "string" && !isOfficeMarkdown(data) && !data.textPaging)
      ? data.childWindow : undefined,
    sessionParts, officeParts: sessionParts?.kind === "office" ? directory : undefined,
    zh:data.zh === true, openable:!nested && data.openable === true,
    // Omission keeps the legacy Open/Locate action (and its "open" reply).
    locatable:nested ? false : data.locatable, explorerSelection,
    navigable:explorerSelection ? {previous:true,next:true} : nested ? undefined : data.navigable,
    reloadable:!nested && data.reloadable === true ? true : undefined, supersedes,
    sourceChanges:!nested && data.sourceChanges === true ? true : undefined,
    svgPreview:svg?.inertSvg(data.body!),
    editable: canEdit && (manual || data.editable === true) };
  const preparation = prepare?.(next);
  const staged = next.image || next.media || next.officeParts || next.officeSlides || next.officeImages ||
    next.visualSource && next.visualSource.kind !== "svg" ? checkStagedAssets(next,request,current) : undefined;
  if (preparation && staged) await Promise.all([preparation,staged]);
  else if (preparation || staged) await (preparation || staged);
  if (nested && !(next.media || next.page !== undefined || next.image && (next.poster === true || /\.pdf$/i.test(next.name)) ||
      next.overview && next.overview.kind !== "folder" && !next.archiveEntry && !next.folderPages &&
        !next.overview.entries.some(row => row.extractable) || isOfficeMarkdown(next) || next.notice))
    throw Error("Invalid nested preview");
  requireCurrent(current);
  return next;
}

// Module imports need only the validated request shape; the caller cannot
// mount or show it until these checks and its final cancellation check pass.
async function checkStagedAssets(next:Item, request:string, current:() => boolean) {
  if (next.image) {
    const info = await lstat(join(dirname(dirname(request)), next.image));
    if (!info.isFile() || info.size < 1 || info.size > 12 * 1024 * 1024) throw Error("Invalid staged image");
  }
  if (next.media) {
    const [info, cover] = await Promise.all([next.playbackPending ? undefined : lstat(join(dirname(request), next.media.asset)),
      next.media.cover ? lstat(join(dirname(request),"media-cover.jpg")) : undefined]);
    if (!next.playbackPending && (!info?.isFile() || info.size !== next.size)) throw Error("Invalid staged media");
    if (cover && (!cover.isFile() || !cover.size || cover.size > 12 * 1024 * 1024)) throw Error("Invalid video cover");
  }
  if (next.officeParts) {
    // Outline labels live in the directory. Never stat or retain later
    // frames/sheet grids on the negotiated opening path, even if offered.
    if (next.officeSlides) next.officeSlides = next.officeSlides.slice(0,1);
    if (next.officeSheets) next.officeSheets = next.officeSheets.slice(0,1);
  }
  if (next.officeSlides || next.officeImages) await checkOfficeAssets(next,request,current,!!next.officeParts);
  if (next.visualSource && next.visualSource.kind !== "svg") {
    requireCurrent(current);
    const info = await optionalStat(join(dirname(request), next.visualSource.asset));
    if (!info ? next.visualSource.deferred !== true :
        !info.isFile() || info.size < 1 || info.size > 32 * 1024 * 1024) next.visualSource = undefined;
  }
}
