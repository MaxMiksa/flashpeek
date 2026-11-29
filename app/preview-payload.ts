import { lstat, readFile } from "fs/promises";
import { dirname, join } from "path";
import { isFontSpecimen, isOfficeMarkdown, isOverview, isPlayback, isRaster, isTextPaging, isVisualSource,
  stagedTextLimit as textLimit, validFolderPages, validOfficeFields, whole, type FolderPages, type FontSpecimen,
  type OfficeImage, type OfficeSheet, type OfficeSlide, type Overview, type Playback, type TextPaging, type VisualSource } from "./preview-content";
import { isNavigable, type Navigable } from "./preview-interaction";
import { isNotice, readOnlyFrom, type Notice, type ReadOnlyReason } from "./preview-notice";
import { optionalStat } from "./request-files";
import type { inertSvg } from "./visual-source";

export type Item = {
  request: string; name: string; size: number; openable: boolean; zh: boolean;
  image?: string; width?: number; height?: number; body?: string; ext?: string; truncated?: boolean;
  bodyFormat?: "office-markdown";
  imageWidth?: number; imageHeight?: number; poster?: boolean; pageCount?: number; page?: number;
  pdfText?: true; pdfTextPage?: true;
  overview?: Overview; media?: Playback; folderPages?: FolderPages; archiveEntry?: true; archiveFormat?: string;
  editable?: boolean; saveMode?: "manual"; notice?: Notice; noticeDetail?: string;
  readOnlyReason?: ReadOnlyReason; encoding?: string; visualSource?: VisualSource; locatable?: boolean;
  navigable?: Navigable; reloadable?: true; supersedes?: string;
  textPaging?: TextPaging; videoFrame?: true; font?: FontSpecimen;
  officeImages?: OfficeImage[]; officeSheets?: OfficeSheet[]; officeSlides?: OfficeSlide[];
  svgPreview?: ReturnType<typeof inertSvg>;
};

export async function previewPayload(value: unknown, request: string, supersedes?: string, nested = false): Promise<Item> {
  let data = value as Item;
  if (!data || typeof data !== "object" || Array.isArray(data)) throw Error("Invalid request");
  const has = (key: keyof Item) => data[key] !== undefined;
  if (typeof data.name !== "string" || data.name.length > 255 ||
      !validOfficeFields(data) ||
      !Number.isSafeInteger(data.size) || data.size < 0 ||
      Number(has("notice")) + Number(has("image")) + Number(has("body")) + Number(has("overview")) + Number(has("media")) !== 1 ||
      (has("encoding") && (typeof data.encoding !== "string" || !/^[a-z\d-]{1,24}$/i.test(data.encoding))) ||
      (has("locatable") && typeof data.locatable !== "boolean") ||
      (has("navigable") && !isNavigable(data.navigable)) ||
      (has("reloadable") && data.reloadable !== true && data.reloadable !== false) ||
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
          typeof data.body !== "string" || data.body.length > textLimit)) throw Error("Invalid request");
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
  const canEdit = !nested && !data.textPaging && !isOfficeMarkdown(data) && !readOnlyReason && data.visualSource?.kind !== "svg" &&
    typeof data.body === "string" && !data.truncated;
  const manual = canEdit && data.saveMode === "manual";
  const next: Item = { ...data, request, readOnlyReason, saveMode: manual ? "manual" : undefined,
    zh:data.zh === true, openable:!nested && data.openable === true,
    locatable:!nested && data.locatable === true, navigable:nested ? undefined : data.navigable,
    reloadable:!nested && data.reloadable === true ? true : undefined, supersedes,
    svgPreview:data.visualSource?.kind === "svg" && !data.truncated ?
      (await import("./visual-source")).inertSvg(data.body!) : undefined,
    editable: canEdit && (manual || data.editable === true) };
  if (next.image) {
    const info = await lstat(join(dirname(dirname(request)), next.image));
    if (!info.isFile() || info.size < 1 || info.size > 12 * 1024 * 1024) throw Error("Invalid staged image");
  }
  if (next.media) {
    const [info, cover] = await Promise.all([lstat(join(dirname(request), next.media.asset)),
      next.media.cover ? lstat(join(dirname(request),"media-cover.jpg")) : undefined]);
    if (!info.isFile() || info.size !== next.size) throw Error("Invalid staged media");
    if (cover && (!cover.isFile() || !cover.size || cover.size > 12 * 1024 * 1024)) throw Error("Invalid video cover");
  }
  if (next.officeSlides?.some(page => page.frame)) {
    const root = dirname(dirname(request));
    next.officeSlides = await Promise.all(next.officeSlides.map(async page => {
      if (!page.frame) return page;
      const info = await optionalStat(join(root, page.frame.asset)).catch(() => null);
      return info?.isFile() && info.size > 0 && info.size <= 4 * 1024 * 1024 ? page : {...page,frame:undefined};
    }));
  }
  if (next.officeImages) {
    const root = dirname(dirname(request));
    const allowed = await Promise.all(next.officeImages.map(async image => {
      const info = await optionalStat(join(root, image.asset));
      return info?.isFile() && info.size > 0 && info.size <= 12 * 1024 * 1024 ? image : undefined;
    }));
    next.officeImages = allowed.filter((image): image is OfficeImage => image !== undefined);
  }
  if (next.visualSource && next.visualSource.kind !== "svg") {
    const info = await optionalStat(join(dirname(request), next.visualSource.asset));
    if (!info?.isFile() || info.size < 1 || info.size > 32 * 1024 * 1024) next.visualSource = undefined;
  }
  if (nested && !(next.media || next.page !== undefined || next.image && (next.poster === true || /\.pdf$/i.test(next.name)) ||
      next.overview && next.overview.kind !== "folder" && !next.archiveEntry && !next.folderPages &&
        !next.overview.entries.some(row => row.extractable) || isOfficeMarkdown(next) || next.notice))
    throw Error("Invalid nested preview");
  return next;
}
