export type Notice = { kind: "unsupported" | "limit" | "failed"; code?: string };

export function isNotice(value: unknown): value is Notice {
  if (!value || typeof value !== "object") return false;
  const {kind, code} = value as Partial<Notice>;
  return (kind === "unsupported" || kind === "limit" || kind === "failed") &&
    (code === undefined || typeof code === "string" && code.length <= 64);
}

const reasons = {
  unsupported: ["Preview doesn’t support this file type.", "暂不支持预览此文件类型。"],
  limit: ["This file exceeds the preview limits.", "此文件超出预览限制。"],
  failed: ["This file couldn’t be previewed.", "无法预览此文件。"],
  "too-large": ["This file is too large to preview.", "文件太大，无法预览。"],
  "too-many-pixels": ["This file’s dimensions exceed the preview limit.", "文件的尺寸超出预览限制。"],
  "invalid-text": ["This file isn’t valid UTF-8 text.", "此文件不是有效的 UTF-8 文本。"],
  "invalid-image": ["This image couldn’t be decoded.", "无法解码此图片。"],
  "invalid-pdf": ["The first page of this PDF couldn’t be displayed.", "无法显示此 PDF 的第一页。"],
  "media-failed": ["A poster couldn’t be extracted from this video.", "无法提取此视频的封面。"],
  timeout: ["Preparing this preview took too long.", "准备预览超时。"],
  "cloud-only": ["Download this cloud file before previewing it.", "请先将此云端文件下载到本机。"],
  "file-unavailable": ["Preview couldn’t safely read this file.", "无法安全读取此文件。"],
} as const;

export function noticeReason(notice: Notice, zh: boolean) {
  const key = notice.code && Object.prototype.hasOwnProperty.call(reasons, notice.code)
    ? notice.code as keyof typeof reasons : notice.kind;
  return reasons[key][zh ? 1 : 0];
}
