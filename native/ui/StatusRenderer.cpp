#include "StatusRenderer.h"
#include "../core/YogaLayout.h"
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

void StatusRenderer::arrange(D2DContext& gfx, Buttons& buttons, D2D1_RECT_F viewport, const PreviewDocument& doc) {
    const auto& t = tokens_.typography;
    const Key key{LayoutBox(viewport), gfx.dpi(), tokens_.metrics.cardPadding, tokens_.spacing.xs,
                  t.uiIconSize, t.uiHeadingSize, t.uiMetaSize, t.uiNormalSize};
    current_ = &layout_.get(key, [&] {
        Layout layout{};
        const float availableWidth = boxWidth(viewport), availableHeight = boxHeight(viewport);
        const float w = std::min(386.0f, availableWidth - 24);
        const float h = std::min(availableHeight - 12, 2 * key.pad + 4 * key.gap + key.iconSize +
                                 key.titleSize + key.metaSize + key.bodySize + 56);
        if (w < 24 || h < 24) return layout;
        const float pad = std::min({key.pad, w * .25f, h * .15f});
        const float gap = std::min(key.gap, h * .04f);
        FlexTree tree(key.dpi);
        const auto root = tree.root().column().justifyContent(YGJustifyCenter).alignItems(YGAlignCenter);
        const auto card = root.child().column().width(w).height(h).padding(pad).gap(gap);
        const auto icon = card.child().height(key.iconSize + 5).flexShrink(1);
        const auto title = card.child().height(key.titleSize + 6).flexShrink(1);
        const auto meta = card.child().height(key.metaSize + 4).flexShrink(1);
        const auto message = card.child().height(key.bodySize + 8).flexShrink(1);
        const auto row = card.child().row().height(h >= 100 ? 32.0f : 0.0f)
            .justifyContent(YGJustifyCenter).gap(std::min(gap * 2, w * .1f));
        const auto open = row.child().width(90).flexShrink(1);
        const auto locate = row.child().width(90).flexShrink(1);
        tree.compute(availableWidth, availableHeight);
        const auto at = [&](NodeId node) {
            auto rect = tree.rect(node);
            return D2D1_RECT_F{rect.left + viewport.left, rect.top + viewport.top,
                               rect.right + viewport.left, rect.bottom + viewport.top};
        };
        return Layout{at(card.id()), at(icon.id()), at(title.id()), at(meta.id()), at(message.id()),
                      at(open.id()), at(locate.id())};
    });
    if (boxHeight(current_->open) < 8 || boxWidth(current_->open) < 8) return;
    buttons.add({Action::StatusOpen, current_->open, doc.zh ? L"打开" : L"Open",
                 doc.zh ? L"打开文件" : L"Open file", nullptr, doc.openable});
    buttons.add({Action::StatusLocate, current_->locate, doc.zh ? L"定位" : L"Locate",
                 doc.zh ? L"在资源管理器中显示" : L"Show in Explorer", nullptr, doc.locatable});
}

void StatusRenderer::draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc,
                          std::wstring_view size) const {
    if (!current_ || boxWidth(current_->card) <= 0) return;
    gfx.rounded(current_->card, tokens_.metrics.cardRadius, &palette.noticeSurface, &palette.border);
    drawIconLabel(gfx, L"\uE946", L"ⓘ", current_->icon, palette.accent);
    drawLabel(gfx, UiFont::Heading, doc.displayName, current_->title, palette.foreground, true);
    drawLabel(gfx, UiFont::Meta, size, current_->detail, palette.mutedForeground, true);
    drawLabel(gfx, UiFont::Normal, reason(doc), current_->message, palette.secondaryForeground, true);
}
}  // namespace fp::ui
