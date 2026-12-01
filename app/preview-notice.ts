export type Notice = { kind: "unsupported" | "limit" | "failed"; code?: string };

const readOnlyReasons = {
  "directory-link": ["Opened through a directory link or junction; read-only preview.", "此文件通过目录联接或符号链接打开，当前仅支持只读预览。"],
  "non-utf8": ["Converted from {encoding} for preview. The original is not edited.", "已从 {encoding} 转码预览，不修改原文件。"],
  truncated: ["Only the beginning is shown; editing is disabled.", "仅显示文件开头，不可编辑。"],
  "mixed-line-endings": ["Mixed line endings; editing is disabled to preserve the file.", "文件混用换行符，为保留原格式，不可编辑。"],
  "cr-line-endings": ["This file uses CR line endings; editing is disabled.", "文件使用 CR 换行符，不可编辑。"],
  "hard-link": ["This file has hard links; editing is disabled.", "文件存在硬链接，不可编辑。"],
  "requested-read-only": ["Opened in read-only mode.", "以只读模式打开。"],
  "unsupported-extension": ["This file type can be previewed, but not edited.", "此文件类型仅支持预览，不可编辑。"],
  "file-read-only": ["The file is marked read-only.", "文件具有只读属性。"],
  "write-unavailable": ["FlashPeek doesn’t have permission to write this file.", "FlashPeek 没有此文件的写入权限。"],
  "snapshot-changed": ["The file changed while opening. Reopen it to edit the latest version.", "文件在打开时已变更，请重新打开后再编辑。"],
  unknown: ["This file is available as a read-only preview.", "此文件仅支持只读预览。"],
} as const;

export type ReadOnlyReason = keyof typeof readOnlyReasons;

export function isReadOnlyReason(value: unknown): value is ReadOnlyReason {
  return typeof value === "string" && Object.prototype.hasOwnProperty.call(readOnlyReasons, value);
}

export function readOnlyLabel(reason: ReadOnlyReason, zh: boolean, encoding?: string) {
  return readOnlyReasons[reason][zh ? 1 : 0].replace("{encoding}",
    encoding?.toUpperCase() ?? (zh ? "非 UTF-8 编码" : "a non-UTF-8 encoding"));
}

export function readOnlyFrom(value: {readOnly?: unknown; readOnlyReason?: unknown; encoding?: string; truncated?: boolean}): ReadOnlyReason | undefined {
  const nested = value.readOnly as {readOnlyReason?: unknown} | undefined;
  const reason = nested?.readOnlyReason ?? value.readOnlyReason;
  if (isReadOnlyReason(reason)) return reason;
  if (value.readOnly !== undefined || reason !== undefined) return "unknown";
  if (value.encoding && value.encoding !== "utf-8") return "non-utf8";
  return value.truncated === true ? "truncated" : undefined;
}

export function isNotice(value: unknown): value is Notice {
  if (!value || typeof value !== "object") return false;
  const {kind, code} = value as Partial<Notice>;
  return (kind === "unsupported" || kind === "limit" || kind === "failed") &&
    (code === undefined || typeof code === "string" && code.length <= 64);
}

const reasons = {
  unsupported: ["FlashPeek doesn’t support this file type.", "暂不支持预览此文件类型。"],
  limit: ["This file exceeds the preview limits.", "此文件超出预览限制。"],
  failed: ["This file couldn’t be previewed.", "无法预览此文件。"],
  "too-large": ["This file is too large to preview.", "文件太大，无法预览。"],
  "too-many-pixels": ["This file’s dimensions exceed the preview limit.", "文件的尺寸超出预览限制。"],
  "invalid-text": ["This file isn’t valid UTF-8 text.", "此文件不是有效的 UTF-8 文本。"],
  "invalid-notebook": ["This isn’t a valid Jupyter Notebook (v4).", "这不是有效的 Jupyter Notebook（v4）。"],
  "notebook-limit": ["Preview needs a complete notebook within the 4 MiB and JSON complexity limits.", "需要完整的 Notebook，且不得超过 4 MiB 或 JSON 复杂度上限。"],
  "invalid-image": ["This image couldn’t be decoded.", "无法解码此图片。"],
  "raw-preview-unavailable": ["A preview of this RAW image isn’t available.", "无法预览此 RAW 图像。"],
  "font-preview-disabled": ["Font previews are off by default to keep FlashPeek responsive. To enable them, right-click the FlashPeek tray icon.", "为保持响应速度，字体预览默认关闭。可右键单击 FlashPeek 托盘图标开启。"],
  "image-codec-unavailable": ["Windows lacks a decoder for this image.", "Windows 缺少此图片所需的解码器。"],
  "invalid-pdf": ["The first page of this PDF couldn’t be displayed.", "无法显示此 PDF 的第一页。"],
  "media-failed": ["This media couldn’t be played or previewed.", "无法播放或预览此媒体。"],
  "video-track-unavailable": ["Windows couldn’t read a video track. The file may be audio-only or use an unsupported codec. Try opening it in another media player.", "Windows 未能读取视频轨道。文件可能只有音频，或使用了不受支持的编码。请尝试用其他媒体播放器打开。"],
  "invalid-zip": ["This ZIP archive is damaged or incomplete.", "此 ZIP 压缩包已损坏或不完整。"],
  "zip-limit": ["This ZIP catalog is too large to preview.", "此 ZIP 压缩包的目录超出预览上限。"],
  "invalid-archive": ["This archive is damaged or incomplete.", "此压缩包已损坏或不完整。"],
  "archive-encrypted": ["The archive is encrypted and its entry list couldn’t be read.", "此压缩包已加密，无法读取条目清单。"],
  "archive-unavailable": ["Windows can’t list this archive format or compression method.", "当前 Windows 无法列出此压缩包格式或压缩方式的条目。"],
  "folder-limit": ["The complete folder listing exceeds the temporary index limit.", "完整目录清单超出临时索引上限。"],
  "archive-limit": ["This archive’s entry list exceeds the preview limit.", "此压缩包的条目清单超出预览上限。"],
  "invalid-office": ["This Office document is damaged or isn’t valid Open XML.", "此 Office 文档已损坏，或不是有效的 Open XML 文件。"],
  "sqlite-unavailable": ["This SQLite database couldn’t be read safely. It may be damaged, locked, or awaiting recovery.", "无法安全读取此 SQLite 数据库。它可能已损坏、被锁定或需要恢复。"],
  "office-protected": ["This Office document is password-protected or uses a legacy binary format.", "此 Office 文档受密码保护，或使用旧版二进制格式。"],
  "office-legacy": ["Couldn’t read text from this file. Try saving a copy as DOCX, XLSX, or PPTX.", "无法读取此文件中的文本。可尝试另存为 DOCX、XLSX 或 PPTX。"],
  "office-limit": ["This Office document exceeds the safe preview limit.", "此 Office 文档超出安全预览上限。"],
  timeout: ["Preparing this preview took too long.", "准备预览超时。"],
  "cloud-only": ["Download this cloud file before previewing it.", "请先将此云端文件下载到本机。"],
  "file-unavailable": ["FlashPeek couldn’t safely read this file.", "无法安全读取此文件。"],
} as const;

export function noticeReason(notice: Notice, zh: boolean) {
  const key = notice.code && Object.prototype.hasOwnProperty.call(reasons, notice.code)
    ? notice.code as keyof typeof reasons : notice.kind;
  return reasons[key][zh ? 1 : 0];
}
