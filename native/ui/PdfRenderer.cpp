#include "PdfRenderer.h"

namespace fp::ui {
void PdfRenderer::reset(bool keepFrame) noexcept {
    if (keepFrame) cache_.idle();
    else cache_.reset();
    page_ = pages_ = requested_ = 0;
    pending_ = failed_ = false;
    raster_.reset();
}
void PdfRenderer::sync(PreviewDocument& doc) noexcept {
    doc.pdfPage = page_ = cache_.frame.pageIndex;
    doc.pdfPageCount = pages_ = cache_.frame.pageCount;
    pending_ = failed_ = false;
}
bool PdfRenderer::reuse(const WorkerRequest& request, PreviewDocument& doc) noexcept {
    if (!cache_.reuse(request)) return false;
    sync(doc);
    return true;
}
bool PdfRenderer::accept(WorkerPayload& payload, PreviewDocument& doc, const WorkerRequest& request) {
    pending_ = false;
    failed_ = true;
    if (!payload.result || !cache_.store(payload.result.frame, request)) return false;
    sync(doc);
    return true;
}
uint32_t PdfRenderer::turn(int direction) const noexcept {
    const auto page = pending_ ? requested_ : page_;
    if (direction < 0 && page > 1) return page - 1;
    if (direction > 0 && page < pages_) return page + 1;
    return 0;
}
void PdfRenderer::arrange(Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F r) {
    const auto mid = (r.left + r.right) / 2, top = r.bottom - 38;
    content_ = {r.left, r.top, r.right, top};
    footer_ = {r.left, top, r.right, r.bottom};
    label_ = {mid - 65, top, mid + 65, r.bottom};
    buttons.add({Action::PdfPrev, {mid - 109, top + 4, mid - 69, r.bottom - 4}, doc.zh ? L"上页" : L"Prev",
        doc.zh ? L"上一页" : L"Previous page", nullptr, turn(-1) != 0});
    buttons.add({Action::PdfNext, {mid + 69, top + 4, mid + 109, r.bottom - 4}, doc.zh ? L"下页" : L"Next",
        doc.zh ? L"下一页" : L"Next page", nullptr, turn(1) != 0});
}
void PdfRenderer::draw(D2DContext& gfx, const ThemePalette& p, const PreviewDocument& doc) {
    gfx.fill(content_, p.mediaMatte);
    const auto* bitmap = cache_.pixels();
    raster_.draw(gfx, bitmap, cache_.frame.width, cache_.frame.height, content_);
    if (!bitmap) {
        const auto message = failed_ ? (doc.zh ? L"无法预览此 PDF" : L"Could not preview this PDF")
                                     : (doc.zh ? L"正在加载 PDF…" : L"Loading PDF…");
        drawLabel(gfx, UiFont::Heading, message, content_, p.foreground, true);
    }
    gfx.fill(footer_, p.noticeSurface);
    gfx.fill({footer_.left, footer_.top, footer_.right, footer_.top + gfx.pixelDip()}, p.border);
    auto label = pages_ ? (doc.zh ? L"页 " : L"Page ") + std::to_wstring(pending_ ? requested_ : page_) +
        L" / " + std::to_wstring(pages_) : L"—";
    if (pending_ && pages_) label += L" …";
    if (failed_ && bitmap) label = doc.zh ? L"无法加载该页" : L"Page unavailable";
    drawLabel(gfx, UiFont::Meta, label, label_, p.secondaryForeground, true);
}
} // namespace fp::ui
