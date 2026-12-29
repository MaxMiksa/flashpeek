#include "RenderBudget.h"
#include "PdfRenderer.h"
#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <numeric>
#include <thread>
#include <utility>

namespace fp::ui {
namespace {
constexpr float thumbPitch = 128.0f, thumbInset = 5.0f, numberHeight = 18.0f;
constexpr uint32_t thumbWidth = 128, thumbHeight = 152;
constexpr size_t maxQuery = 256, maxLineRun = 512;

float height(D2D1_RECT_F r) noexcept { return r.bottom - r.top; }
float width(D2D1_RECT_F r) noexcept { return r.right - r.left; }

D2D1_RECT_F scrollbar(D2D1_RECT_F track, double extent, double scroll, double maximum) noexcept {
    if (maximum <= 0 || height(track) <= 0) return {};
    const auto h = std::min(height(track), std::max(24.0f,
        height(track) * static_cast<float>(extent / (maximum + extent))));
    const auto top = track.top + (height(track) - h) * static_cast<float>(scroll / maximum);
    return {track.left, top, track.right, top + h};
}

size_t safeBoundary(std::wstring_view text, size_t at) noexcept {
    if (at && at < text.size() && text[at] >= 0xdc00 && text[at] <= 0xdfff &&
        text[at - 1] >= 0xd800 && text[at - 1] <= 0xdbff) return at - 1;
    return at;
}

std::wstring_view displayRun(std::wstring_view text, std::array<wchar_t, maxLineRun>& buffer) noexcept {
    if (text.find(L'\t') == text.npos) return text;
    std::replace_copy(text.begin(), text.end(), buffer.begin(), L'\t', L' ');
    return {buffer.data(), text.size()};
}

bool textExtents(D2DContext& gfx, std::wstring_view line, std::array<int, maxLineRun>& extents) noexcept {
    int fit = 0;
    SIZE size{};
    return !line.empty() && GetTextExtentExPointW(gfx.dc(), line.data(), static_cast<int>(line.size()),
        INT_MAX, &fit, extents.data(), &size) && fit == static_cast<int>(line.size());
}

void drawThumbnail(D2DContext& gfx, const void* pixels, const SharedBitmapHeader& frame,
                   D2D1_RECT_F bounds, float radius) {
    if (!frame.width || !frame.height || width(bounds) <= 0 || height(bounds) <= 0) return;
    // Bottom-align the fitted page so its number stays directly beneath it, even in landscape.
    const float w = static_cast<float>(frame.width), h = static_cast<float>(frame.height);
    const auto scale = std::min(width(bounds) / w, height(bounds) / h);
    const auto x = (bounds.left + bounds.right - w * scale) / 2;
    const D2D1_RECT_F fitted{x, bounds.bottom - h * scale, x + w * scale, bounds.bottom};
    RasterView{}.draw(gfx, pixels, frame.width, frame.height, fitted, radius);
}
} // namespace

struct PdfRenderer::Job {
    Task task;
    WorkerCancellation cancellation;
    std::atomic_bool ready = false;
    WorkerResult result;
};

PdfRenderer::~PdfRenderer() {
    if (running_) running_->cancellation.cancel();
}

void PdfRenderer::reset(bool keepFrame) noexcept {
    if (keepFrame) cache_.idle();
    else cache_.reset();
    ++documentVersion_;
    if (running_) {
        running_->cancellation.cancel();
        if (running_->ready.load(std::memory_order_acquire)) running_.reset();
    }
    sourceIdentity_ = {};
    std::wstring().swap(sourcePath_);
    thumbnails_ = {};
    thumbClock_ = 0;
    thumbsOpen_ = false;
    revealThumb_ = false;
    thumbScroll_ = 0;
    rail_ = thumbViewport_ = thumbTrack_ = {};
    pointer_ = {-1, -1};
    searchOpen_ = false;
    std::wstring().swap(query_);
    clearPageText(true);
    textPanel_ = textViewport_ = {};
    page_ = pages_ = requested_ = 0;
    pending_ = failed_ = false;
    raster_.reset();
    content_ = pill_ = {};
    std::wstring().swap(jumpLabel_);
}

void PdfRenderer::bind(const FileIdentity& identity) noexcept {
    if (sameIdentity(sourceIdentity_, identity)) return;
    ++documentVersion_;
    if (running_) running_->cancellation.cancel();
    sourceIdentity_ = identity;
    std::wstring().swap(sourcePath_);
    thumbnails_ = {};
    thumbClock_ = 0;
    thumbScroll_ = 0;
    revealThumb_ = true;
    clearPageText(true);
}

void PdfRenderer::sync(PreviewDocument& doc) noexcept {
    const auto& header = cache_.header();
    if (!pages_) thumbsOpen_ = header.pageCount > 1;
    doc.pdfPage = page_ = header.pageIndex;
    doc.pdfPageCount = pages_ = header.pageCount;
    raster_.setRequestSize(cache_.requestSize());
    pending_ = failed_ = false;
}

bool PdfRenderer::reuse(const WorkerRequest& request, PreviewDocument& doc) noexcept {
    if (!cache_.reuse(request)) return false;
    bind(request.identity);
    sync(doc);
    return true;
}

bool PdfRenderer::accept(WorkerPayload& payload, PreviewDocument& doc, const WorkerRequest& request) {
    const bool refining = !pending_ && request.page == page_ && cache_.pixels();
    pending_ = false;
    failed_ = !refining;
    if (!payload.result || !cache_.store(std::move(payload.result.frame), request)) return false;
    bind(request.identity);
    sync(doc);
    return true;
}

void PdfRenderer::requested(uint32_t page) noexcept {
    if (page != page_) clearPageText(false);
    if (running_ && running_->task.kind == Work::Thumbnail && running_->task.page == page)
        running_->cancellation.cancel();
    requested_ = page;
    pending_ = true;
    failed_ = false;
    revealThumb_ = true;
}

uint32_t PdfRenderer::turn(int direction) const noexcept {
    const auto current = page();
    if (direction < 0 && current > 1) return current - 1;
    if (direction > 0 && current && current < pages_) return current + 1;
    return 0;
}

uint32_t PdfRenderer::jumpPage(std::wstring_view input) const noexcept {
    const auto first = input.find_first_not_of(L" \t\r\n");
    if (!pages_ || first == input.npos) return 0;
    input = input.substr(first, input.find_last_not_of(L" \t\r\n") - first + 1);
    uint64_t number = 0;
    for (const auto c : input) {
        if (c < L'0' || c > L'9') return 0;
        number = number * 10 + static_cast<unsigned>(c - L'0');
        if (number > pages_) return 0;
    }
    return static_cast<uint32_t>(number);
}

void PdfRenderer::toggleThumbs() noexcept {
    if (!pages_) return;
    thumbsOpen_ = !thumbsOpen_;
    if (thumbsOpen_) revealThumb_ = true;
    else if (running_ && running_->task.kind == Work::Thumbnail)
        running_->cancellation.cancel();
}

double PdfRenderer::maxThumbScroll() const noexcept {
    return std::max(0.0, static_cast<double>(pages_) * thumbPitch - height(thumbViewport_));
}

D2D1_RECT_F PdfRenderer::thumbViewport() const noexcept {
    return thumbs() ? D2D1_RECT_F{rail_.left, thumbViewport_.top, rail_.right, thumbViewport_.bottom} : D2D1_RECT_F{};
}

bool PdfRenderer::scrollThumbs(float dip) noexcept {
    if (!thumbs() || height(thumbViewport_) <= 0 || !std::isfinite(dip)) return false;
    const auto prior = thumbScroll_;
    thumbScroll_ = std::clamp(thumbScroll_ + dip, 0.0, maxThumbScroll());
    if (prior != thumbScroll_ && running_ && running_->task.kind == Work::Thumbnail &&
        !visibleThumbs(true).includes(running_->task.page)) running_->cancellation.cancel();
    return prior != thumbScroll_;
}

PdfRenderer::PageRange PdfRenderer::visibleThumbs(bool bounded) const noexcept {
    if (!thumbs() || height(thumbViewport_) <= 0) return {};
    const auto first = static_cast<uint64_t>(thumbScroll_ / thumbPitch) + 1;
    auto last = static_cast<uint64_t>(std::ceil((thumbScroll_ + height(thumbViewport_)) / thumbPitch));
    if (first > pages_) return {};
    if (bounded) last = std::min(last, first + thumbCapacity - 1);
    return {static_cast<uint32_t>(first), static_cast<uint32_t>(std::min<uint64_t>(pages_, last))};
}

D2D1_RECT_F PdfRenderer::thumbCard(uint32_t n) const noexcept {
    const auto top = thumbViewport_.top + thumbInset +
        static_cast<float>((static_cast<double>(n) - 1) * thumbPitch - thumbScroll_);
    const auto inset = std::min(tokens_.spacing.md, width(thumbViewport_) * .15f);
    return {thumbViewport_.left + inset, top, thumbViewport_.right - inset,
        top + thumbPitch - 2 * thumbInset};
}

uint32_t PdfRenderer::thumbPage(D2D1_POINT_2F point) const noexcept {
    if (!thumbs() || !contains(thumbViewport_, point)) return 0;
    const auto n = static_cast<uint64_t>((thumbScroll_ + point.y - thumbViewport_.top) / thumbPitch) + 1;
    if (n > pages_ || !contains(thumbCard(static_cast<uint32_t>(n)), point)) return 0;
    return static_cast<uint32_t>(n);
}

bool PdfRenderer::seekThumbs(D2D1_POINT_2F point) noexcept {
    if (!thumbs() || !contains(thumbTrack_, point)) return false;
    const auto maximum = maxThumbScroll();
    if (maximum <= 0) return false;
    const auto thumb = scrollbar(thumbTrack_, height(thumbViewport_), thumbScroll_, maximum);
    const auto travel = height(thumbTrack_) - height(thumb);
    if (travel <= 0) return false;
    const auto fraction = std::clamp((point.y - thumbTrack_.top - height(thumb) / 2) / travel, 0.0f, 1.0f);
    thumbScroll_ = fraction * maximum;
    return true;
}

bool PdfRenderer::setPointer(D2D1_POINT_2F point) noexcept {
    const auto prior = pointer_;
    pointer_ = point;
    return (thumbs() && (thumbPage(prior) != thumbPage(point) || contains(rail_, prior) != contains(rail_, point))) ||
        (searchOpen_ && contains(textViewport_, prior) != contains(textViewport_, point));
}

PdfRenderer::Thumb* PdfRenderer::findThumb(uint32_t n) noexcept {
    return const_cast<Thumb*>(std::as_const(*this).findThumb(n));
}

const PdfRenderer::Thumb* PdfRenderer::findThumb(uint32_t n) const noexcept {
    const auto it = std::find_if(thumbnails_.begin(), thumbnails_.end(), [n](const Thumb& t) { return t.page == n; });
    return it == thumbnails_.end() ? nullptr : &*it;
}

PdfRenderer::Task PdfRenderer::nextTask() const noexcept {
    if (pending_ || sourcePath_.empty() || !page_) return {};
    if (textPending()) return {Work::Text, page_, documentVersion_, textVersion_};
    const auto range = visibleThumbs(true);
    if (!range.first) return {};
    // drawThumbs already uses the current full-size raster.
    for (uint64_t n = range.first; n <= range.last; ++n) {
        const auto candidate = static_cast<uint32_t>(n);
        if (candidate != page_ && !findThumb(candidate)) return {Work::Thumbnail, candidate, documentVersion_};
    }
    return {};
}

bool PdfRenderer::hasPendingWork() const noexcept { return running_ || nextTask().kind != Work::None; }

bool PdfRenderer::poll() {
    bool changed = false;
    if (running_) {
        if (!running_->ready.load(std::memory_order_acquire)) return false;
        auto done = std::exchange(running_, {});
        if (!done->cancellation.cancelled()) changed = apply(done->task, std::move(done->result));
    }
    const auto task = nextTask();
    if (task.kind == Work::None) return changed;
    // One request in flight (including stale work), no prefetched queue and no HWND.
    // Snapshot the key so a detached job never reads the renderer after reset/destruction.
    try {
        auto job = std::make_shared<Job>();
        job->task = task;
        auto request = std::thread([job, path = sourcePath_, identity = sourceIdentity_] {
            try {
                if (!job->cancellation.cancelled()) {
                    const auto input = LocalInput::open(path, identity);
                    if (input && !job->cancellation.cancelled()) {
                        const auto n = job->task.page;
                        job->result = job->task.kind == Work::Thumbnail ?
                            WorkerClient::requestPdfThumbnail(input.path, n, thumbWidth, thumbHeight, 4000, job->cancellation.event) :
                            WorkerClient::requestPdfPageText(input.path, n, 3000, job->cancellation.event);
                    }
                }
            } catch (...) {
                job->result = {};
            }
            if (job->cancellation.cancelled()) job->result = {};
            job->ready.store(true, std::memory_order_release);
        });
        request.detach();
        running_ = std::move(job);
    } catch (...) {
        return apply(task, {}) || changed;
    }
    return changed;
}

bool PdfRenderer::apply(const Task& task, WorkerResult result) {
    if (task.document != documentVersion_) return false;
    if (task.kind == Work::Text) {
        if (!textPending() || task.text != textVersion_ || task.page != page_) return false;
        if (result) {
            const auto& frame = result.frame;
            textStatus_ = frame.pdfTextStatus();
            if (textStatus_ == PdfTextStatus::Ok || textStatus_ == PdfTextStatus::NoText) {
                if (frame.header().pageCount != pages_) textStatus_ = PdfTextStatus::Invalid;
                else if (textStatus_ == PdfTextStatus::Ok) {
                    pageText_.assign(frame.text());
                    refreshMatches();
                }
            }
        }
        textAttempted_ = true;
        textWanted_ = false;
        return true;
    }
    const auto range = visibleThumbs(true);
    if (!range.includes(task.page)) return false;
    if (result && result.frame.header().pageCount != pages_) result = {};
    auto* slot = &thumbnails_.front();
    for (auto& entry : thumbnails_) {
        if (!entry.page) { slot = &entry; break; }
        const bool visible = range.includes(entry.page), slotVisible = range.includes(slot->page);
        if ((slotVisible && !visible) || (slotVisible == visible && entry.used < slot->used)) slot = &entry;
    }
    *slot = {task.page, ++thumbClock_, std::move(result)};
    return true;
}

void PdfRenderer::arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F r) {
    if (sourcePath_.empty() && sameIdentity(sourceIdentity_, doc.identity)) sourcePath_ = doc.sourcePath;
    const auto& m = tokens_.metrics;
    const float bodyTop = std::min(r.bottom, std::max(r.top, m.topBarHeight));
    rail_ = thumbViewport_ = thumbTrack_ = {};
    const D2D1_RECT_F body{r.left, bodyTop, r.right, r.bottom};
    const float railWidth = thumbs() && width(r) >= 260 && height(body) > 34 ?
        std::clamp(width(r) - 116.0f, std::min(m.pdfThumbRailMinWidth, m.pdfThumbRailWidth),
                   m.pdfThumbRailWidth) : 0.0f;
    const auto& panes = split_.get({LayoutBox(body), railWidth, gfx.dpi()}, [&] { return splitRail(body, railWidth, gfx.dpi()); });
    const auto main = panes.main;
    if (width(panes.rail) > 0) {
        const auto right = panes.rail.right;
        const float trackWidth = std::min(m.scrollbarHotWidth, width(panes.rail) * .25f);
        rail_ = {panes.rail.left, r.top, right, r.bottom};
        thumbViewport_ = {rail_.left, bodyTop, right - trackWidth - 3, r.bottom};
        thumbTrack_ = {right - trackWidth - 2, bodyTop + 6, right - 2, r.bottom - 6};
        if (revealThumb_ && page()) {
            const auto top = (static_cast<double>(page()) - 1) * thumbPitch;
            if (top < thumbScroll_) thumbScroll_ = top;
            else if (top + thumbPitch > thumbScroll_ + height(thumbViewport_))
                thumbScroll_ = top + thumbPitch - height(thumbViewport_);
            revealThumb_ = false;
        }
        thumbScroll_ = std::clamp(thumbScroll_, 0.0, maxThumbScroll());
    }

    const auto room = std::max(0.0f, width(main) - tokens_.spacing.md);
    constexpr std::array<float, maxPillButtons> widths{34.0f, 93.0f, 34.0f, 34.0f, 34.0f, 34.0f};
    constexpr float controlsWidth = std::accumulate(widths.begin(), widths.end(), 0.0f);
    const auto pillWidth = std::min(room, controlsWidth + 2.0f * m.pillPadX + 5.0f * m.pillGap);
    pill_ = {};
    dividers_ = {};
    if (room >= 118 && height(main) >= m.pillHeight + m.pillBottomMargin) {
        const PillKey key{LayoutBox(main), gfx.dpi(), pillWidth, m.pillHeight, m.pillBottomMargin,
            m.pillPadX, m.pillGap, tokens_.spacing.xs, tokens_.spacing.xs, widths, 6};
        const auto& layout = pillLayout_.get(key, [&] { return arrangePill(main, key); });
        pill_ = layout.bounds;
        jumpLabel_ = pages_ ? std::to_wstring(page()) + L" / " + std::to_wstring(pages_) : L"—";
        if (pages_ && width(layout.buttons[1]) >= 83) {
            jumpLabel_.insert(0, doc.zh ? L"第 " : L"Page ");
            if (doc.zh) jumpLabel_ += L" 页";
        }
        if (pending_ && pages_) jumpLabel_ += L" …";
        if (failed_ && page_) jumpLabel_ += doc.zh ? L" 页面不可用" : L" Page unavailable";
        size_t index = 0;
        const auto add = [&](Action action, const wchar_t* label, const wchar_t* glyph,
                             const wchar_t* en, const wchar_t* zh, bool enabled, bool active = false) {
            const auto bounds = layout.buttons[index++];
            if (width(bounds) >= 4)
                buttons.add({action, bounds, label, doc.zh ? zh : en, glyph, enabled, active});
        };
        add(Action::PdfPrev, L"‹", L"\uE76B", L"Previous page", L"上一页", turn(-1) != 0);
        add(Action::PdfJump, jumpLabel_.c_str(), nullptr, L"Go to page", L"跳转到页", pages_ != 0);
        add(Action::PdfNext, L"›", L"\uE76C", L"Next page", L"下一页", turn(1) != 0);
        dividers_[0] = (layout.buttons[2].right + layout.buttons[3].left) * .5f;
        add(Action::PdfZoomOut, L"−", L"\uE71F", L"Zoom out", L"缩小", page_ != 0 && raster_.scale() > .35f);
        add(Action::PdfZoomIn, L"+", L"\uE8A3", L"Zoom in", L"放大", page_ != 0 && raster_.scale() < 5.0f);
        dividers_[1] = (layout.buttons[4].right + layout.buttons[5].left) * .5f;
        add(Action::PdfSearch, L"Search", L"\uE721", L"Find on this page (Ctrl+F)", L"在当前页查找 (Ctrl+F)",
            page_ != 0, searchOpen_);
    }

    content_ = {main.left + 6, main.top, main.right - 6, main.bottom};
    textPanel_ = textViewport_ = {};
    if (searchOpen_ && width(main) >= 135 && height(main) > 86) {
        const auto bottom = width(pill_) > 0 ? pill_.top - 8 : main.bottom - 6;
        const auto top = std::max(main.top + 16, bottom - std::clamp(height(main) * .35f, 75.0f, 220.0f));
        if (bottom > top + 26) {
            textPanel_ = {main.left + 8, top, main.right - 8, bottom};
            textViewport_ = {textPanel_.left + 10, top + 30, textPanel_.right - (m.scrollbarHotWidth + 4), bottom - 6};
            textScroll_ = std::clamp(textScroll_, 0.0f, maxTextScroll());
            content_.bottom = top - 4;
        }
    }
}

void PdfRenderer::drawThumbs(D2DContext& gfx, const ThemePalette& p) {
    const auto range = visibleThumbs();
    if (!range.first) return;
    gfx.fill(rail_, p.rail);
    gfx.fill({rail_.right - gfx.pixelDip(), rail_.top, rail_.right, rail_.bottom}, p.codeBorder);
    if (!gfx.intersectsBand(thumbViewport_.top, thumbViewport_.bottom)) return;
    const DcClip clip(gfx.dc(), gfx.pixels(thumbViewport_));
    const auto hot = thumbPage(pointer_);
    const auto radius = tokens_.radius.md;
    const auto dip = gfx.pixelDip();
    for (uint64_t n = range.first; n <= range.last; ++n) {
        const auto index = static_cast<uint32_t>(n);
        const auto aligned = gfx.pixels(thumbCard(index));
        const D2D1_RECT_F card{static_cast<float>(aligned.left) * dip, static_cast<float>(aligned.top) * dip,
                               static_cast<float>(aligned.right) * dip, static_cast<float>(aligned.bottom) * dip};
        if (!gfx.intersectsBand(card.top, card.bottom)) continue;
        const bool active = page() == index;
        if (active) gfx.rounded(card, radius, &p.selected, &p.accent, 2);
        else if (hot == index) gfx.rounded(card, radius, &p.hover);
        const auto pad = std::max(tokens_.spacing.xs, 2.0f * dip);
        const D2D1_RECT_F image{card.left + pad, card.top + pad, card.right - pad, card.bottom - numberHeight};
        auto* cached = findThumb(index);
        if (cached) cached->used = ++thumbClock_;
        if (cached && cached->result) {
            const auto& frame = cached->result.frame;
            drawThumbnail(gfx, frame.pixels().data(), frame.header(), image, radius);
        } else if (page_ == index && cache_.pixels()) {
            drawThumbnail(gfx, cache_.pixels(), cache_.header(), image, radius);
        } else {
            const auto mid = (image.left + image.right) / 2;
            const auto halfWidth = std::min(height(image) * .33f, width(image) / 2);
            gfx.rounded({mid - halfWidth, image.top, mid + halfWidth, image.bottom}, radius, &p.codePanel, &p.codeBorder);
        }
        drawLabel(gfx, UiFont::Meta, std::to_wstring(index),
            {card.left, image.bottom, card.right, card.bottom - dip}, p.mutedForeground, true);
    }
}

void PdfRenderer::draw(D2DContext& gfx, const ThemePalette& p, const PreviewDocument& doc) {
    const auto* bitmap = cache_.pixels();
    gfx.fill(content_, p.mediaMatte);
    raster_.draw(gfx, bitmap, cache_.header().width, cache_.header().height, content_);
    if (!bitmap) {
        const auto message = failed_ ? (doc.zh ? L"无法预览此 PDF" : L"Could not preview this PDF")
                                     : (doc.zh ? L"正在加载 PDF…" : L"Loading PDF…");
        drawLabel(gfx, UiFont::Heading, message, content_, p.foreground, true);
    }
    drawThumbs(gfx, p);
    if (const auto maximum = maxThumbScroll(); height(thumbTrack_) > 0 && maximum > 0)
        gfx.thinScrollbar(thumbTrack_, scrollbar(thumbTrack_, height(thumbViewport_), thumbScroll_, maximum),
            p, contains(rail_, pointer_));
    if (searchOpen_) drawPageText(gfx, p, doc.zh);
    if (width(pill_) > 0) {
        gfx.frostedCapsule(pill_, p.pill, p.pillEdge, tokens_.elevation.pillShadowAlpha);
        for (const auto x : dividers_)
            gfx.pillDivider(pill_, x, p.secondaryForeground);
    }
}

void PdfRenderer::clearPageText(bool release) noexcept {
    ++textVersion_;
    if (running_ && running_->task.kind == Work::Text) running_->cancellation.cancel();
    textWanted_ = textAttempted_ = revealMatch_ = false;
    textStatus_ = PdfTextStatus::Invalid;
    if (release) {
        std::wstring().swap(pageText_);
        std::vector<TextLine>().swap(lines_);
        std::vector<uint32_t>().swap(matches_);
    } else {
        pageText_.clear();
        lines_.clear();
        matches_.clear();
    }
    textWidthPx_ = 0;
    textScroll_ = 0;
    activeMatch_ = 0;
    selectionAnchor_ = selectionEnd_ = 0;
}

void PdfRenderer::setSearchOpen(bool open) noexcept {
    if (searchOpen_ == open) return;
    searchOpen_ = open;
    if (open) return;
    std::wstring().swap(query_);
    std::vector<uint32_t>().swap(matches_);
    std::vector<TextLine>().swap(lines_);
    activeMatch_ = 0;
    selectionAnchor_ = selectionEnd_ = 0;
    textWidthPx_ = 0;
    textScroll_ = 0;
    revealMatch_ = false;
    if (!textAttempted_ && !textWanted_) clearPageText(true);
}

bool PdfRenderer::requestText() noexcept {
    if (!page_ || pending_ || sourcePath_.empty() || textAttempted_) return false;
    textWanted_ = true;
    return true;
}

bool PdfRenderer::textPending() const noexcept {
    return page_ && !pending_ && !sourcePath_.empty() && !textAttempted_ && (textWanted_ || searchOpen_);
}

std::wstring_view PdfRenderer::copyCurrentPageData() const noexcept {
    return !pending_ && textStatus_ == PdfTextStatus::Ok ? std::wstring_view(pageText_) : std::wstring_view{};
}

void PdfRenderer::search(std::wstring_view query) {
    query = query.substr(0, safeBoundary(query, std::min(maxQuery, query.size())));
    if (query_ == query) return;
    query_.assign(query);
    selectionAnchor_ = selectionEnd_ = 0;
    refreshMatches();
}

void PdfRenderer::refreshMatches() {
    matches_.clear();
    activeMatch_ = 0;
    for (size_t start = 0; !query_.empty() && start + query_.size() <= pageText_.size();) {
        const auto at = FindStringOrdinal(FIND_FROMSTART, pageText_.data() + start,
            static_cast<int>(pageText_.size() - start), query_.data(), static_cast<int>(query_.size()), TRUE);
        if (at < 0) break;
        const auto found = start + static_cast<size_t>(at);
        matches_.push_back(static_cast<uint32_t>(found));
        start = found + query_.size();
    }
    revealMatch_ = !matches_.empty();
}

void PdfRenderer::stepSearch(int direction) noexcept {
    if (matches_.empty() || !direction) return;
    activeMatch_ = (activeMatch_ + (direction < 0 ? matches_.size() - 1 : 1)) % matches_.size();
    selectionAnchor_ = selectionEnd_ = 0;
    revealMatch_ = true;
}

std::wstring PdfRenderer::searchCount(bool zh) const {
    if (pending_ || textPending()) return L"…";
    if (!textAttempted_) return L"—";
    if (textStatus_ == PdfTextStatus::NoText) return zh ? L"无文本" : L"No text";
    if (textStatus_ != PdfTextStatus::Ok) return zh ? L"不可用" : L"N/A";
    return std::to_wstring(matches_.empty() ? 0 : activeMatch_ + 1) + L" / " + std::to_wstring(matches_.size());
}

std::wstring_view PdfRenderer::copyText() const noexcept {
    if (!searchOpen_ || pending_) return {};
    if (selectionAnchor_ != selectionEnd_) {
        const auto [first, last] = std::minmax(selectionAnchor_, selectionEnd_);
        return std::wstring_view(pageText_).substr(first, last - first);
    }
    return {};
}

bool PdfRenderer::selectAllText() noexcept {
    if (!searchOpen_ || pending_ || pageText_.empty()) return false;
    selectionAnchor_ = 0;
    selectionEnd_ = static_cast<uint32_t>(pageText_.size());
    return true;
}

float PdfRenderer::maxTextScroll() const noexcept {
    return std::max(0.0f, static_cast<float>(lines_.size()) * tokens_.typography.pdfLineHeight - std::max(0.0f, height(textViewport_)));
}

bool PdfRenderer::scrollText(float dip) noexcept {
    if (!searchOpen_ || lines_.empty() || !std::isfinite(dip)) return false;
    const auto prior = textScroll_;
    revealMatch_ = false;
    textScroll_ = std::clamp(textScroll_ + dip, 0.0f, maxTextScroll());
    return prior != textScroll_;
}

void PdfRenderer::layoutText(D2DContext& gfx) {
    if (pageText_.empty() || width(textViewport_) <= 0 || height(textViewport_) <= 0) return;
    const auto textWidth = std::max(1, gfx.px(width(textViewport_)));
    if (textWidthPx_ != textWidth || textDpiDip_ != gfx.pixelDip()) {
        gfx.selectFont(gfx.font(UiFont::Normal));
        const auto topLine = static_cast<size_t>(textScroll_ / tokens_.typography.pdfLineHeight);
        const auto anchor = topLine < lines_.size() ? lines_[topLine].begin : 0u;
        lines_.clear();
        const std::wstring_view text(pageText_);
        std::array<wchar_t, maxLineRun> buffer;
        for (size_t start = 0; start < text.size();) {
            const auto eol = text.find(L'\n', start);
            const auto end = eol == text.npos ? text.size() : eol;
            if (start == end) lines_.push_back({static_cast<uint32_t>(start), static_cast<uint32_t>(end)});
            while (start < end) {
                const auto count = safeBoundary(text, std::min(start + maxLineRun, end)) - start;
                const auto value = displayRun(text.substr(start, count), buffer);
                int fit = 0;
                SIZE measured{};
                if (!GetTextExtentExPointW(gfx.dc(), value.data(), static_cast<int>(value.size()), textWidth,
                    &fit, nullptr, &measured)) fit = static_cast<int>(count);
                auto next = safeBoundary(text, start + static_cast<size_t>(std::max(0, fit)));
                if (next == start) next = start + (safeBoundary(text, start + 1) == start ? 2u : 1u);
                if (next < end) {
                    const auto lookback = std::min(next - start, size_t{16});
                    const auto word = text.substr(next - lookback, lookback).find_last_of(L" \t");
                    if (word != text.npos && next - lookback + word > start) next = next - lookback + word + 1;
                }
                lines_.push_back({static_cast<uint32_t>(start), static_cast<uint32_t>(next)});
                start = next;
            }
            start = end + 1;
        }
        textWidthPx_ = textWidth;
        textDpiDip_ = gfx.pixelDip();
        const auto anchored = std::upper_bound(lines_.begin(), lines_.end(), anchor,
            [](uint32_t offset, const TextLine& line) { return offset < line.begin; });
        if (anchored != lines_.begin()) textScroll_ = static_cast<float>(anchored - lines_.begin() - 1) * tokens_.typography.pdfLineHeight;
    }
    if (revealMatch_) {
        const auto current = matches_[activeMatch_];
        const auto line = std::upper_bound(lines_.begin(), lines_.end(), current,
            [](uint32_t offset, const TextLine& row) { return offset < row.begin; });
        if (line != lines_.begin()) {
            const auto y = static_cast<float>(line - lines_.begin() - 1) * tokens_.typography.pdfLineHeight;
            if (y < textScroll_) textScroll_ = y;
            else if (y + tokens_.typography.pdfLineHeight > textScroll_ + height(textViewport_))
                textScroll_ = y + tokens_.typography.pdfLineHeight - height(textViewport_);
        }
        revealMatch_ = false;
    }
    textScroll_ = std::clamp(textScroll_, 0.0f, maxTextScroll());
}

uint32_t PdfRenderer::textOffset(D2DContext& gfx, D2D1_POINT_2F point) const noexcept {
    if (lines_.empty()) return 0;
    const auto row = static_cast<size_t>(std::max(0.0f, point.y - textViewport_.top + textScroll_) / tokens_.typography.pdfLineHeight);
    if (row >= lines_.size()) return static_cast<uint32_t>(pageText_.size());
    const auto line = lines_[row];
    std::array<wchar_t, maxLineRun> buffer;
    const auto value = displayRun(std::wstring_view(pageText_).substr(line.begin, line.end - line.begin), buffer);
    const auto x = gfx.px(point.x - textViewport_.left);
    if (x <= 0 || value.empty()) return line.begin;
    gfx.selectFont(gfx.font(UiFont::Normal));
    std::array<int, maxLineRun> extents;
    if (!textExtents(gfx, value, extents)) return line.end;
    int before = 0;
    for (size_t n = 0; n < value.size(); ++n) {
        const auto after = extents[n];
        if (safeBoundary(value, n + 1) == n) continue;
        if (x < before + (after - before) / 2)
            return line.begin + static_cast<uint32_t>(safeBoundary(value, n));
        before = after;
    }
    return line.end;
}

bool PdfRenderer::beginTextSelection(D2DContext& gfx, D2D1_POINT_2F point) {
    if (!searchOpen_ || pending_ || pageText_.empty() || !contains(textViewport_, point)) return false;
    layoutText(gfx);
    selectionAnchor_ = selectionEnd_ = textOffset(gfx, point);
    return true;
}

bool PdfRenderer::extendTextSelection(D2DContext& gfx, D2D1_POINT_2F point) {
    if (!searchOpen_ || pending_ || pageText_.empty() || height(textViewport_) <= 0) return false;
    layoutText(gfx);
    const auto scrolled = point.y < textViewport_.top ? scrollText(-tokens_.typography.pdfLineHeight) :
        point.y >= textViewport_.bottom ? scrollText(tokens_.typography.pdfLineHeight) : false;
    point.y = std::clamp(point.y, textViewport_.top, textViewport_.bottom - .01f);
    const auto offset = textOffset(gfx, point);
    const bool changed = scrolled || offset != selectionEnd_;
    selectionEnd_ = offset;
    return changed;
}

void PdfRenderer::drawPageText(D2DContext& gfx, const ThemePalette& p, bool zh) {
    if (width(textPanel_) <= 0 || !gfx.intersectsBand(textPanel_.top, textPanel_.bottom)) return;
    gfx.rounded(textPanel_, 8, &p.background, &p.codeBorder);
    drawLabel(gfx, UiFont::Title, zh ? L"当前页文本" : L"Page text",
        {textViewport_.left, textPanel_.top, textViewport_.right, textViewport_.top}, p.foreground);
    if (pageText_.empty() || pending_) {
        const wchar_t* message;
        if (pending_ || textPending()) message = zh ? L"正在提取文本…" : L"Extracting text…";
        else if (textStatus_ == PdfTextStatus::NoText)
            message = zh ? L"此页没有可选文本" : L"No selectable text on this page";
        else if (textStatus_ == PdfTextStatus::Unsupported || textStatus_ == PdfTextStatus::Limit)
            message = zh ? L"此 PDF 不支持文本提取" : L"Text extraction is not supported for this PDF";
        else message = zh ? L"无法读取页面文本" : L"Could not read page text";
        drawLabel(gfx, UiFont::Normal, message, textViewport_, p.foreground);
        return;
    }
    layoutText(gfx);
    gfx.selectFont(gfx.font(UiFont::Normal));
    const auto clip = gfx.pixels(textViewport_);
    const auto [selFirst, selLast] = std::minmax(selectionAnchor_, selectionEnd_);
    const auto queryLength = static_cast<uint32_t>(query_.size());
    const auto [firstRow, endRow] = bandLines(textViewport_.top, textViewport_.bottom, textScroll_,
        tokens_.typography.pdfLineHeight, static_cast<float>(gfx.bandTop()) * gfx.pixelDip(),
        static_cast<float>(gfx.bandBottom()) * gfx.pixelDip(), lines_.size());
    auto match = firstRow < lines_.size() ? std::lower_bound(matches_.begin(), matches_.end(), lines_[firstRow].begin,
        [queryLength](uint32_t offset, uint32_t begin) { return offset + queryLength <= begin; }) : matches_.end();
    std::array<wchar_t, maxLineRun> buffer;
    for (size_t n = firstRow; n < endRow; ++n) {
        const auto top = textViewport_.top + static_cast<float>(n) * tokens_.typography.pdfLineHeight - textScroll_;
        if (top >= textViewport_.bottom) break;
        const auto row = lines_[n];
        const auto value = displayRun(std::wstring_view(pageText_).substr(row.begin, row.end - row.begin), buffer);
        if (value.empty()) continue;
        std::array<int, maxLineRun> extents;
        const bool selected = selFirst < selLast && selFirst < row.end && selLast > row.begin;
        if ((selected || (match != matches_.end() && *match < row.end)) && textExtents(gfx, value, extents)) {
            const auto fill = [&](uint32_t begin, uint32_t end, D2D1_COLOR_F color) {
                const auto left = std::max(begin, row.begin) - row.begin;
                const auto right = std::min(end, row.end) - row.begin;
                if (left >= right) return;
                const auto x1 = textViewport_.left + static_cast<float>(left ? extents[left - 1] : 0) * gfx.pixelDip();
                const auto x2 = textViewport_.left + static_cast<float>(extents[right - 1]) * gfx.pixelDip();
                gfx.rounded({x1, std::max(textViewport_.top, top + 1), std::min(x2, textViewport_.right),
                    std::min(textViewport_.bottom, top + tokens_.typography.pdfLineHeight - 1)}, 3, &color);
            };
            for (; match != matches_.end() && *match < row.end; ++match) {
                auto ink = p.accent;
                ink.a = static_cast<size_t>(match - matches_.begin()) == activeMatch_ ? .42f : .19f;
                fill(*match, *match + queryLength, ink);
                if (*match + queryLength > row.end) break;
            }
            if (selected) fill(selFirst, selLast, p.selected);
        }
        gfx.text(clip.left, gfx.px(top + 2), value, p.foreground, &clip);
    }
    if (const auto maximum = maxTextScroll(); maximum > 0) {
        const float right = textPanel_.right - 3;
        const D2D1_RECT_F track{right - tokens_.metrics.scrollbarHotWidth, textViewport_.top, right, textViewport_.bottom};
        gfx.thinScrollbar(track, scrollbar(track, height(textViewport_), textScroll_, maximum), p,
            contains(textViewport_, pointer_));
    }
}
} // namespace fp::ui
