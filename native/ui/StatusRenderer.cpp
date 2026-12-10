#include "StatusRenderer.h"
#include <algorithm>

namespace fp::ui {
namespace {
const wchar_t* reason(const PreviewDocument& doc) {
    const auto& code = doc.noticeCode;
    if (code == L"clipboard-empty")
        return doc.zh ? L"剪贴板为空或内容不受支持。" : L"Clipboard is empty or unsupported.";
    if (code == L"clipboard-busy")
        return doc.zh ? L"剪贴板正忙，请重试。" : L"Clipboard is busy. Try again.";
    if (code == L"cloud-only")
        return doc.zh ? L"文件仅在云端，请先下载到本机。" : L"Online-only file. Download it first.";
    if (code == L"too-large")
        return doc.zh ? L"文件超过预览大小限制。" : L"This file exceeds the preview size limit.";
    if (code == L"invalid-text")
        return doc.zh ? L"无法将此文件读取为文本。" : L"This file could not be read as text.";
    if (code == L"office-legacy")
        return doc.zh ? L"不支持旧版 Office 格式。" : L"This legacy Office format cannot be previewed.";
    if (code == L"office-protected")
        return doc.zh ? L"此 Office 文件受密码或加密保护。" : L"This Office file is password-protected or encrypted.";
    if (code == L"invalid-office")
        return doc.zh ? L"无法读取此 Office 文件。" : L"This Office file could not be read.";
    if (code == L"office-limit")
        return doc.zh ? L"此 Office 文件超过预览限制。" : L"This Office file exceeds the preview limit.";
    if (code == L"timeout")
        return doc.zh ? L"读取超时。" : L"The preview timed out.";
    if (code == L"notebook-limit")
        return doc.zh ? L"此笔记本超过预览限制。" : L"This notebook exceeds the preview limit.";
    if (code == L"invalid-notebook")
        return doc.zh ? L"无法读取此 Jupyter 笔记本。" : L"This Jupyter notebook could not be read.";
    if (code == L"sqlite-unavailable")
        return doc.zh ? L"无法读取此 SQLite 数据库。" : L"This SQLite database could not be read.";
    if (code == L"missing" || code == L"not-found")
        return doc.zh ? L"找不到此文件。" : L"This file could not be found.";
    if (code == L"access-denied")
        return doc.zh ? L"没有权限读取此文件。" : L"FlashPeek cannot read this file.";
    if (code == L"file-unavailable")
        return doc.zh ? L"文件不可用或无法打开。" : L"This file is unavailable or cannot be opened.";
    if (code == L"decode-failed" || code == L"invalid-image")
        return doc.zh ? L"无法解码此图像。" : L"This image could not be decoded.";
    if (doc.noticeKind == NoticeKind::Failed)
        return doc.zh ? L"无法加载此文件。" : L"This file could not be loaded.";
    if (doc.noticeKind == NoticeKind::Limit)
        return doc.zh ? L"此文件超过预览限制。" : L"This file exceeds a preview limit.";
    return doc.zh ? L"暂不支持预览此文件类型。" : L"This file type is not supported yet.";
}
}  // namespace

void StatusRenderer::draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc,
                          D2D1_RECT_F viewport) const {
    const float x = (viewport.left + viewport.right) * .5f;
    const float y = viewport.top + boxHeight(viewport) * .43f;
    const float left = viewport.left + 16, right = viewport.right - 16;
    const bool warning = doc.noticeKind == NoticeKind::Failed;
    const auto& ink = palette.mutedForeground;
    gfx.rounded({x - 20, y - 49, x + 20, y - 9}, 20, nullptr, &ink,
                static_cast<unsigned>(std::max(1, gfx.px(2.0f))));
    const float dot = warning ? y - 19 : y - 37;
    gfx.rounded({x - 1.5f, dot - 1.5f, x + 1.5f, dot + 1.5f}, 1.5f, &ink);
    const float stroke = warning ? y - 38 : y - 31;
    gfx.rounded({x - 1.5f, stroke, x + 1.5f, stroke + 12}, 1.5f, &ink);
    drawLabel(gfx, UiFont::Heading, doc.displayName, {left, y + 5, right, y + 33}, palette.foreground, true);
    drawLabel(gfx, UiFont::Normal, reason(doc), {left, y + 38, right, y + 62}, ink, true);
}
}  // namespace fp::ui
