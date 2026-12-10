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

void StatusRenderer::arrange(Buttons& buttons, D2D1_RECT_F viewport, const PreviewDocument& doc) {
    const float w = std::max(0.0f, std::min(386.0f, viewport.right - viewport.left - 24.0f));
    const float h = std::max(0.0f, std::min(132.0f, viewport.bottom - viewport.top - 12.0f));
    const float x = (viewport.left + viewport.right - w) * 0.5f;
    const float y = (viewport.top + viewport.bottom - h) * 0.5f;
    card_ = {x, y, x + w, y + h};
    const float middle = x + w * 0.5f;
    const float btn = std::min(90.0f, (w - 24.0f) * 0.5f);
    if (btn <= 0.0f || h < 108.0f) return;
    buttons.add({Action::StatusOpen, {middle - btn - 4, y + h - 44, middle - 4, y + h - 12},
                 doc.zh ? L"打开" : L"Open", doc.zh ? L"打开文件" : L"Open file", nullptr, doc.openable});
    buttons.add({Action::StatusLocate, {middle + 4, y + h - 44, middle + btn + 4, y + h - 12},
                 doc.zh ? L"定位" : L"Locate", doc.zh ? L"在资源管理器中显示" : L"Show in Explorer", nullptr, doc.locatable});
}

void StatusRenderer::draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc,
                          std::wstring_view size) const {
    constexpr auto m = design_tokens::metrics;
    gfx.rounded(card_, m.cardRadius, &palette.noticeSurface, &palette.border);
    const float x = card_.left + m.cardPadding, right = card_.right - m.cardPadding, y = card_.top;
    drawLabel(gfx, UiFont::Heading, doc.displayName, {x, y + 10, right, y + 34}, palette.foreground, true);
    drawLabel(gfx, UiFont::Meta, size, {x, y + 33, right, y + 51}, palette.mutedForeground, true);
    drawLabel(gfx, UiFont::Normal, reason(doc), {x, y + 52, right, y + 80}, palette.secondaryForeground, true);
}
}  // namespace fp::ui
