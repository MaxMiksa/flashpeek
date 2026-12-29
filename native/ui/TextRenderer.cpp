#include "TextRenderer.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <cwctype>
#if defined(_M_X64)
#include <bit>
#include <emmintrin.h>
#endif

namespace fp::ui {
namespace {
bool monospaced(const PreviewDocument& doc) noexcept {
    return doc.lineNumbers || doc.kind == PreviewKind::Graphviz ||
        (doc.kind == PreviewKind::Image && doc.extension == L"svg");
}
float baseFontSize(const DesignTokens& tokens, const PreviewDocument& doc) noexcept {
    return doc.kind == PreviewKind::Markdown ? tokens.typography.markdownBodySize : tokens.typography.textSize;
}

constexpr size_t noRow = static_cast<size_t>(-1);
constexpr size_t maxDraftUnits = 512u * 1024u;

bool printableAscii(std::wstring_view text) noexcept {
#if defined(_M_X64)
    while (text.size() >= 8) {
        const auto chars = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data()));
        const auto outside = _mm_or_si128(_mm_cmplt_epi16(chars, _mm_set1_epi16(32)),
                                          _mm_cmpgt_epi16(chars, _mm_set1_epi16(126)));
        if (_mm_movemask_epi8(outside)) return false;
        text.remove_prefix(8);
    }
#endif
    return std::all_of(text.begin(), text.end(), [](wchar_t c) { return c >= 32 && c <= 126; });
}

bool highSurrogate(wchar_t c) noexcept { return c >= 0xd800 && c <= 0xdbff; }
bool lowSurrogate(wchar_t c) noexcept { return c >= 0xdc00 && c <= 0xdfff; }
size_t prevChar(std::wstring_view body, size_t at) noexcept {
    if (at && lowSurrogate(body[--at]) && at && highSurrogate(body[at - 1])) --at;
    return at;
}
size_t nextChar(std::wstring_view body, size_t at) noexcept {
    if (at < body.size() && highSurrogate(body[at++]) && at < body.size() && lowSurrogate(body[at])) ++at;
    return at;
}

std::wstring normalize(std::wstring_view value) {
    std::wstring result;
    result.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        const auto c = value[i];
        if (c == L'\r') {
            if (i + 1 < value.size() && value[i + 1] == L'\n') ++i;
            result += L'\n';
        } else if (highSurrogate(c)) {
            if (i + 1 < value.size() && lowSurrogate(value[i + 1])) {
                result += c;
                result += value[++i];
            }
        } else if (c == L'\t' || c == L'\n' ||
                   (c >= 0x20 && !(c >= 0x7f && c <= 0x9f) && !lowSurrogate(c) && c < 0xfffe)) {
            result += c;
        }
    }
    return result;
}

class Clipboard {
public:
    explicit Clipboard(HWND window) : open_(OpenClipboard(window) != FALSE) {}
    ~Clipboard() { if (open_) CloseClipboard(); }
    explicit operator bool() const noexcept { return open_; }
private:
    bool open_;
};
}  // namespace

void TextRenderer::indexLines(std::wstring_view value) {
    units_ = static_cast<uint32_t>(value.size());
    dirtyFirst_ = noRow; dirtyEnd_ = 0;
    lines_.clear();
    lines_.push_back(0);
    uint32_t i = 0;
#if defined(_M_X64)
    for (; units_ - i >= 8; i += 8) {
        const auto chars = _mm_loadu_si128(reinterpret_cast<const __m128i*>(value.data() + i));
        unsigned mask = _mm_movemask_epi8(_mm_cmpeq_epi16(chars, _mm_set1_epi16(L'\n'))) & 0x5555u;
        for (; mask; mask &= mask - 1)
            lines_.push_back(i + std::countr_zero(mask) / 2 + 1);
    }
#endif
    for (; i < units_; ++i)
        if (value[i] == L'\n') lines_.push_back(i + 1);
}

TextRenderer::Row TextRenderer::logicalRow(size_t index) const noexcept {
    return {lines_[index], index + 1 < lines_.size() ? lines_[index + 1] - 1 : units_,
            static_cast<uint32_t>(index)};
}

void TextRenderer::load(const PreviewDocument& doc) {
    reset();
    indexLines(doc.textBody);
}

void TextRenderer::reset() noexcept {
    releaseDevice();
    clearSearch();
    std::vector<size_t>().swap(matches_);
    std::vector<uint32_t>().swap(lines_);
    std::vector<Row>().swap(rows_);
    units_ = 0;
    dirtyFirst_ = noRow; dirtyEnd_ = 0;
    indexLaidOut_ = false;
    draft_.reset();
    outcome_.reset();
    std::wstring().swap(pageLabel_);
    caret_ = anchor_ = 0;
    preferredRow_ = noRow;
    desiredX_ = -1.0f;
    scroll_ = targetScroll_ = 0.0f;
    zoom_ = 1.0f;
    editing_ = vetoed_ = reveal_ = false;
    viewport_ = pagingBar_ = pagingLabel_ = {};
}

void TextRenderer::releaseDevice() noexcept {
    width_ = measuredPixelDip_ = 0.0f;
}

std::wstring_view TextRenderer::body(const PreviewDocument& doc) const noexcept {
    return draft_ ? std::wstring_view(*draft_) : std::wstring_view(doc.textBody);
}

void TextRenderer::reflow(D2DContext& gfx, const PreviewDocument& doc, float width) {
    width = std::max(1.0f, width);
    const bool sameMetrics = width_ == width && measuredPixelDip_ == gfx.pixelDip();
    if (sameMetrics && dirtyFirst_ == noRow) return;
    const size_t first = sameMetrics ? dirtyFirst_ : 0;
    const size_t endLine = sameMetrics ? dirtyEnd_ : lines_.size();
    const bool hadRows = indexLaidOut_;
    const size_t oldTop = hadRows ?
        visualRow(std::min(rowCount() - 1, static_cast<size_t>(scroll_ / lineHeight_))).begin : 0;
    const float baseSize = baseFontSize(tokens_, doc);
    const float fontSize = baseSize * zoom_;
    gfx.selectFont(gfx.bodyFont(monospaced(doc), zoom_, baseSize));
    TEXTMETRICW tm{};
    GetTextMetricsW(gfx.dc(), &tm);
    lineHeight_ = std::max(std::ceil(fontSize * tokens_.typography.textLineHeightScale), static_cast<float>(tm.tmHeight) * gfx.pixelDip());
    textTop_ = std::max(0, (gfx.px(lineHeight_) - static_cast<int>(tm.tmHeight)) / 2);
    const bool mono = monospaced(doc);
    tabPx_ = std::max(1, gfx.px(fontSize * (mono ? 2.45f : 2.0f)));
    monoPx_ = mono && (tm.tmPitchAndFamily & TMPF_FIXED_PITCH) == 0 ? tm.tmAveCharWidth : 0;

    const auto value = body(doc);
    if (lines_.empty()) indexLines(value);
    std::array<int, 95> advance{};
    advance.fill(gfx.px(fontSize * (mono ? 0.62f : 0.66f)));
    {
        wchar_t ascii[95];
        for (int i = 0; i < 95; ++i) ascii[i] = static_cast<wchar_t>(32 + i);
        int extents[95]{};
        SIZE sz{};
        if (GetTextExtentExPointW(gfx.dc(), ascii, 95, 0, nullptr, extents, &sz)) {
            int prev = 0;
            for (int i = 0; i < 95; ++i) {
                advance[i] = std::max(1, extents[i] - prev);
                prev = extents[i];
            }
        }
    }
    float cjkAdvance = 0;
    const float maxAscii = static_cast<float>(*std::max_element(advance.begin(), advance.end())) * gfx.pixelDip();
    std::vector<Row> patch;
    if (!sameMetrics) rows_.clear();
    const float tab = static_cast<float>(tabPx_) * gfx.pixelDip();
    // Code wraps by character. Count columns once with the same floating-point
    // additions as the general path, only if all measured ASCII advances agree.
    size_t columns = 0;
    if (doc.lineNumbers && std::all_of(advance.begin(), advance.end(), [&](int n) { return n == advance.front(); })) {
        float used = 0;
        do {
            ++columns;
            used += maxAscii;
        } while (columns < 512 && used + maxAscii <= width);
    }
    for (size_t index = first; index < endLine; ++index) {
        const auto logical = logicalRow(index);
        size_t start = logical.begin;
        const size_t end = logical.end;
        // Short printable lines cannot wrap even at the widest measured ASCII
        // advance. Leave slack for floating point accumulation near a boundary.
        const bool ascii = (columns || (end - start <= 512 && static_cast<float>(end - start) * maxAscii < width * .999f)) &&
            printableAscii(value.substr(start, end - start));
        if (ascii && (!columns || end - start <= columns)) {
            if (!rows_.empty() || !patch.empty()) patch.push_back(logical);
            continue;
        }
        while (start < end) {
            float used = 0.0f;
            size_t pos = start, wordBreak = start;
            if (ascii) pos = std::min(end, start + columns);
            else for (; pos < end && pos - start < 512;) {
                const wchar_t c = value[pos];
                if (!cjkAdvance && c != L'\t' && (c < 32 || c > 126)) {
                    SIZE cjk{};
                    cjkAdvance = GetTextExtentPoint32W(gfx.dc(), L"\u6c49", 1, &cjk) && cjk.cx > 0
                        ? static_cast<float>(cjk.cx) * gfx.pixelDip() : fontSize * 1.05f;
                }
                const float amount = c == L'\t' ? tab - std::fmod(used, tab) :
                    (c >= 32 && c <= 126 ? static_cast<float>(advance[c - 32]) * gfx.pixelDip() :
                    (highSurrogate(c) ? cjkAdvance * 1.35f : cjkAdvance));
                if (pos > start && used + amount > width) break;
                used += amount;
                pos = nextChar(value, pos);
                if (c == L' ' || c == L'\t' || c == L'-') wordBreak = pos;
            }
            if (pos < end && !doc.lineNumbers && wordBreak > start &&
                wordBreak - start >= (pos - start) / 2) pos = wordBreak;
            if (pos < end && rows_.empty() && patch.empty()) {
                // First wrap: materialize previously implicit one-row lines only once.
                for (size_t prior = 0; prior < index; ++prior) patch.push_back(logicalRow(prior));
            }
            if (pos < end || !rows_.empty() || !patch.empty())
                patch.push_back({static_cast<uint32_t>(start), static_cast<uint32_t>(pos), logical.line});
            start = pos;
        }
        if ((!rows_.empty() || !patch.empty()) && logical.begin == logical.end) patch.push_back(logical);
    }
    if (rows_.empty()) {
        if (!patch.empty()) {
            for (size_t i = endLine; i < lines_.size(); ++i) patch.push_back(logicalRow(i));
            rows_.swap(patch);
        }
    } else {
        const auto before = [](Row r, size_t line) { return r.line < line; };
        const auto from = std::lower_bound(rows_.begin(), rows_.end(), first, before);
        const auto to = std::lower_bound(from, rows_.end(), endLine, before);
        if (static_cast<size_t>(to - from) == patch.size()) std::copy(patch.begin(), patch.end(), from);
        else rows_.insert(rows_.erase(from, to), patch.begin(), patch.end());
        if (rows_.size() == lines_.size()) rows_.clear();
    }
    dirtyFirst_ = noRow;
    dirtyEnd_ = 0;
    indexLaidOut_ = true;
    width_ = width;
    measuredPixelDip_ = gfx.pixelDip();
    if (hadRows) {
        scroll_ = static_cast<float>(rowAt(oldTop)) * lineHeight_;
        targetScroll_ = scroll_;
    }
    preferredRow_ = noRow;
}

void TextRenderer::arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc,
                           D2D1_RECT_F viewport) {
    pagingBar_ = pagingLabel_ = {};
    const float right = viewport.right;
    if (doc.textPaging) {
        const bool narrow = right < 530.0f;
        const float bottom = viewport.bottom;
        const float top = bottom - (narrow ? 58.0f : 36.0f);
        pagingBar_ = {0, top, right, bottom};
        viewport.bottom = top;
        const auto& pg = *doc.textPaging;
        const float btnWidth = narrow ? std::min(58.0f, (right - 16.0f) / 4.0f) : 62.0f;
        const float first = right - btnWidth * 4 - 8;
        pagingLabel_ = {12, top + 1, narrow ? right - 12 : first - 5, narrow ? top + 23 : bottom - 1};
        const auto add = [&](Action a, int offset, const wchar_t* en, const wchar_t* zh, bool enabled) {
            const float x = first + static_cast<float>(offset) * btnWidth;
            buttons.add({a, {x + 1, bottom - 33, x + btnWidth - 1, bottom - 4}, doc.zh ? zh : en,
                         doc.zh ? zh : en, nullptr, enabled});
        };
        add(Action::Head, 0, L"Head", L"开头", pg.hasPrevious);
        add(Action::PrevPage, 1, L"Prev", L"上一页", pg.hasPrevious);
        add(Action::NextPage, 2, L"Next", L"下一页", pg.hasNext);
        add(Action::Tail, 3, L"Tail", L"末尾", pg.hasNext);
        if (pageLabel_.empty())
            pageLabel_ = (doc.zh ? L"字节 " : L"Bytes ") + std::to_wstring(pg.chunkStart) + L"–" +
                         std::to_wstring(pg.chunkEnd) + L" / " + std::to_wstring(pg.totalBytes);
    }
    viewport.top += doc.kind == PreviewKind::Markdown ? tokens_.spacing.md : 8.0f;
    viewport.bottom = std::max(viewport.top, viewport.bottom - 8);
    viewport_ = viewport;
    gutter_ = doc.lineNumbers ? std::max(38.0f, 14.0f + 8.0f * zoom_ *
                                         static_cast<float>(std::to_wstring(lines_.size()).size())) : 0.0f;
    float contentWidth = viewport.right - viewport.left - 31.0f - gutter_;
    if (doc.kind == PreviewKind::Markdown && !doc.lineNumbers) {
        const float paneWidth = std::max(0.0f, viewport.right - viewport.left);
        const float margin = std::min(tokens_.metrics.markdownPadX, paneWidth * .15f);
        contentWidth = std::max(1.0f, std::min(tokens_.metrics.markdownMaxWidth, paneWidth - 2.0f * margin));
        leftInset_ = std::max(margin, (paneWidth - contentWidth) * .5f);
    } else {
        leftInset_ = 15.0f;
    }
    reflow(gfx, doc, contentWidth);
    targetScroll_ = std::clamp(targetScroll_, 0.0f, maxScroll());
    scroll_ = std::clamp(scroll_, 0.0f, maxScroll());
    if (reveal_) {
        reveal_ = false;
        revealCaret();
    }
    if (revealMatch_) {
        revealMatch_ = false;
        if (activeMatch_ < matches_.size()) revealOffset(matches_[activeMatch_]);
    }
}

void TextRenderer::positions(D2DContext& gfx, std::wstring_view row, Advances& out) const {
    out[0] = 0;
    size_t start = 0;
    while (start < row.size()) {
        const auto tab = row.find(L'\t', start);
        const auto end = tab == row.npos ? row.size() : tab;
        const int base = out[start];
        if (end != start) {
            if (monoPx_ > 0 && printableAscii(row.substr(start, end - start))) {
                for (size_t i = start + 1; i <= end; ++i) out[i] = base + static_cast<int>(i - start) * monoPx_;
            } else {
                SIZE size{};
                auto* lengths = out.data() + start + 1;
                if (!GetTextExtentExPointW(gfx.dc(), row.data() + start, static_cast<int>(end - start),
                                           INT_MAX, nullptr, lengths, &size))
                    std::fill(lengths, out.data() + end + 1, 0);
                for (size_t i = start + 1; i <= end; ++i) out[i] += base;
            }
        }
        if (tab == row.npos) break;
        out[tab + 1] = out[tab] + tabPx_ - out[tab] % tabPx_;
        start = tab + 1;
    }
}

void TextRenderer::draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc,
                        bool focused) {
    const auto* const foreground = &palette.foreground;
    if (rowCount() && page() > 0.0f) {
        const size_t visible = std::min(rowCount() - 1, static_cast<size_t>(scroll_ / lineHeight_));
        const size_t limit = std::min(rowCount(), visible + static_cast<size_t>(std::ceil(page() / lineHeight_)) + 1);
        // Keep an overlap row for fractional positioning and glyph overhang.
        const auto rowFor = [&](UINT y) {
            return static_cast<size_t>(std::max(0.0f, static_cast<float>(y) * gfx.pixelDip() - viewport_.top + scroll_) / lineHeight_);
        };
        const size_t bandRow = rowFor(gfx.bandTop());
        const size_t first = std::clamp(bandRow ? bandRow - 1 : 0, visible, limit - 1);
        const size_t end = std::min(limit, rowFor(gfx.bandBottom()) + 1);
        const size_t selStart = std::min(anchor_, caret_), selEnd = std::max(anchor_, caret_);
        const size_t caretRow = !editing_ || !focused ? noRow :
            preferredRow_ < rowCount() && caret_ >= visualRow(preferredRow_).begin &&
            caret_ <= visualRow(preferredRow_).end ? preferredRow_ : rowAt(caret_);
        const auto value = body(doc);
        const auto x = textX();
        const int pixelX = gfx.px(x);
        const auto font = gfx.bodyFont(monospaced(doc), zoom_, baseFontSize(tokens_, doc));
        const HFONT gutterFont = doc.lineNumbers ? gfx.font(UiFont::Meta) : nullptr;
        const RECT clip = gfx.pixels(viewport_);
        DcClip clipped(gfx.dc(), clip);
        if (gutterFont) {
            gfx.selectFont(gutterFont);
            const int gutterX = gfx.px(5), gutterTop = textTop_ + gfx.px(2);
            for (size_t i = first; i < end; ++i) {
                const auto row = visualRow(i);
                if (row.begin != lines_[row.line]) continue;
                wchar_t number[24];
                const auto finish = number + ARRAYSIZE(number);
                auto at = finish;
                for (size_t n = row.line + 1; n; n /= 10)
                    *--at = static_cast<wchar_t>(L'0' + n % 10);
                const float y = viewport_.top + static_cast<float>(i) * lineHeight_ - scroll_;
                gfx.text(gutterX, gfx.px(y) + gutterTop,
                         std::wstring_view(at, static_cast<size_t>(finish - at)), palette.mutedForeground);
            }
        }
        const std::array<const D2D1_COLOR_F*, 6> colors{foreground, &palette.synKeyword, &palette.synString,
                                                       &palette.synComment, &palette.synNumber, &palette.synType};
        auto span = draft_ ? doc.syntaxSpans.end() :
            std::lower_bound(doc.syntaxSpans.begin(), doc.syntaxSpans.end(), visualRow(first).begin,
                [](const SyntaxSpan& t, size_t at) { return static_cast<size_t>(t.start) + t.length <= at; });
        auto match = matches_.empty() ? matches_.end() :
            std::lower_bound(matches_.begin(), matches_.end(), visualRow(first).begin,
                             [&](size_t pos, size_t at) { return pos + query_.size() <= at; });
        gfx.selectFont(font);
        for (size_t i = first; i < end; ++i) {
            const auto row = visualRow(i);
            const auto line = value.substr(row.begin, row.end - row.begin);
            const float y = viewport_.top + static_cast<float>(i) * lineHeight_ - scroll_;
            const int pixelY = gfx.px(y) + textTop_;
            while (span != doc.syntaxSpans.end() && static_cast<size_t>(span->start) + span->length <= row.begin) ++span;
            while (match != matches_.end() && *match + query_.size() <= row.begin) ++match;
            const bool colored = span != doc.syntaxSpans.end() && span->start < row.end;
            const bool found = match != matches_.end() && *match < row.end;
            const bool selected = selStart != selEnd && selEnd > row.begin && selStart <= row.end;
            const bool tabbed = line.find(L'\t') != line.npos;
            if (!colored && !found && !selected && !tabbed && caretRow != i) {
                gfx.text(pixelX, pixelY, line, *foreground);
                continue;
            }

            Advances offsets;
            positions(gfx, line, offsets);
            const auto dipAt = [&](size_t offset) { return x + static_cast<float>(offsets[offset]) * gfx.pixelDip(); };
            const auto mark = [&](size_t left, size_t right, D2D1_COLOR_F bg, float top, float bottom) {
                if (right > left) gfx.fill({dipAt(left), top, dipAt(right), bottom}, bg);
            };
            for (auto it = match; it != matches_.end() && *it < row.end; ++it) {
                const size_t start = std::max<size_t>(row.begin, *it) - row.begin;
                const size_t finish = std::min<size_t>(row.end, *it + query_.size()) - row.begin;
                mark(start, finish, palette.warningSurface, y, y + lineHeight_);
                if (static_cast<size_t>(it - matches_.begin()) == activeMatch_)
                    mark(start, finish, palette.warningBorder, y + lineHeight_ - 2, y + lineHeight_);
            }
            if (selected) {
                mark(std::max<size_t>(row.begin, selStart) - row.begin, std::min<size_t>(row.end, selEnd) - row.begin,
                     palette.selected, y, y + lineHeight_);
                if (selEnd > row.end && (i + 1 == rowCount() || visualRow(i + 1).line != row.line)) {
                    const float right = dipAt(line.size());
                    gfx.fill({right, y, right + 5, y + lineHeight_}, palette.selected);
                }
            }
            const auto paint = [&](size_t a, size_t b, D2D1_COLOR_F ink) {
                while (a < b) {
                    auto stop = tabbed ? line.find(L'\t', a) : line.npos;
                    stop = std::min(stop, b);
                    // Positions are absolute and the body font has no underline.
                    // A separator made only of spaces has no ink to submit.
                    if (a != stop && (line[a] != L' ' || line.substr(a, stop - a).find_first_not_of(L' ') != line.npos))
                        gfx.text(pixelX + offsets[a], pixelY, line.substr(a, stop - a), ink);
                    a = stop == b ? b : stop + 1;
                }
            };
            size_t pos = 0;
            for (auto it = span; it != doc.syntaxSpans.end() && it->start < row.end; ++it) {
                const auto start = std::max<size_t>(row.begin, it->start) - row.begin;
                const auto finish = std::min<size_t>(row.end, static_cast<size_t>(it->start) + it->length) - row.begin;
                if (pos < start) paint(pos, start, *foreground);
                const size_t kind = static_cast<size_t>(it->kind);
                paint(start, finish, kind < colors.size() ? *colors[kind] : *foreground);
                pos = finish;
            }
            paint(pos, line.size(), *foreground);
            if (caretRow == i) {
                const float at = dipAt(std::clamp<size_t>(caret_, row.begin, row.end) - row.begin);
                gfx.fill({at, y + 2, at + std::max(gfx.pixelDip(), 1.0f), y + lineHeight_ - 2}, palette.ring);
            }
        }
        const float maximum = maxScroll();
        if (maximum > 0.0f && page() > 18.0f) {
            const float thumb = std::clamp(page() * page() / (maximum + page()), 18.0f, page());
            const float y = viewport_.top + (page() - thumb) * scroll_ / maximum;
            gfx.rounded({viewport_.right - 6, y, viewport_.right - 3, y + thumb}, 1.5f, &palette.border);
        }
    }
    if (doc.textPaging) {
        gfx.fill(pagingBar_, palette.noticeSurface);
        auto rule = pagingBar_;
        rule.bottom = rule.top + gfx.pixelDip();
        gfx.fill(rule, palette.border);
        drawLabel(gfx, UiFont::Meta, pageLabel_, pagingLabel_, palette.secondaryForeground);
    }
}

std::wstring_view TextRenderer::editStatus(bool zh) const noexcept {
    if (!dirty()) return outcome_ == SaveOutcome::Saved ? (zh ? L"已保存" : L"Saved") : L"";
    if (outcome_ == SaveOutcome::Conflict) return zh ? L"冲突：文件已更改" : L"Conflict: file changed";
    if (outcome_ == SaveOutcome::Limit) return zh ? L"未保存：超过限制" : L"Unsaved: size limit";
    if (outcome_ == SaveOutcome::Invalid) return zh ? L"未保存：编码不支持" : L"Unsaved: encoding";
    if (outcome_ == SaveOutcome::Error) return zh ? L"未保存：保存失败" : L"Unsaved: save failed";
    if (vetoed_) return zh ? L"请先保存或放弃" : L"Save or discard";
    return zh ? L"未保存" : L"Unsaved";
}

float TextRenderer::maxScroll() const noexcept {
    return std::max(0.0f, static_cast<float>(rowCount()) * lineHeight_ - page());
}
bool TextRenderer::scroll(float dip, bool smooth) noexcept {
    const float next = std::clamp(targetScroll_ + dip, 0.0f, maxScroll());
    if (next == targetScroll_) return false;
    targetScroll_ = next;
    if (!smooth) scroll_ = next;
    return true;
}
bool TextRenderer::tick() noexcept {
    const float remaining = targetScroll_ - scroll_;
    if (remaining == 0.0f) return false;
    scroll_ += std::abs(remaining) < 0.6f ? remaining : remaining * 0.34f;
    return true;
}
void TextRenderer::scrollTo(bool end) noexcept { scroll_ = targetScroll_ = end ? maxScroll() : 0.0f; }
void TextRenderer::zoom(int direction) noexcept {
    const float nextZoom = direction == 0 ? 1.0f :
        std::clamp(zoom_ * (direction > 0 ? 1.15f : 1.0f / 1.15f), 0.6f, 3.0f);
    if (nextZoom != zoom_) {
        zoom_ = nextZoom;
        width_ = 0.0f;
        reveal_ = editing_;
    }
}

bool TextRenderer::toggleEdit(const PreviewDocument& doc) {
    if (!doc.editable || doc.readOnly) return false;
    if (dirty()) { veto(); return false; }
    editing_ = !editing_;
    if (editing_ && anchor_ == caret_ && indexLaidOut_)
        anchor_ = caret_ = visualRow(std::min(rowCount() - 1, static_cast<size_t>(scroll_ / lineHeight_))).begin;
    reveal_ = editing_;
    return true;
}
bool TextRenderer::canAutosave(const PreviewDocument& doc) const noexcept {
    return editing_ && dirty() && !doc.manualSave && !outcome_;
}

void TextRenderer::invalidateIndex() noexcept {
    dirtyFirst_ = noRow; dirtyEnd_ = 0;
    lines_.clear();
    rows_.clear();
    indexLaidOut_ = false;
    width_ = 0.0f;
    preferredRow_ = noRow;
    desiredX_ = -1.0f;
}

void TextRenderer::discard(const PreviewDocument& doc) {
    draft_.reset();
    outcome_.reset();
    vetoed_ = false;
    caret_ = anchor_ = std::min(caret_, doc.textBody.size());
    invalidateIndex();
    indexLines(doc.textBody);
    reveal_ = true;
}

void TextRenderer::save(PreviewDocument& doc) {
    if (!dirty() || !doc.editable || doc.readOnly) return;
    outcome_ = saveTextDocument(doc, *draft_);
    if (outcome_ == SaveOutcome::Saved) {
        // Keep the renderer correct even if the core saver only updates identity.
        if (doc.textBody != *draft_) {
            doc.textBody = std::move(*draft_);
            tokenizeSyntax(doc.textBody, doc.extension, doc.syntaxSpans);
        }
        draft_.reset();
        vetoed_ = false;
    }
}

namespace {
bool copyText(HWND window, std::wstring_view value) {
    if (value.empty()) return false;
    const size_t newlines = static_cast<size_t>(std::count(value.begin(), value.end(), L'\n'));
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (value.size() + newlines + 1) * sizeof(wchar_t));
    if (!memory) return false;
    auto* out = static_cast<wchar_t*>(GlobalLock(memory));
    if (!out) { GlobalFree(memory); return false; }
    for (const wchar_t c : value) {
        if (c == L'\n') *out++ = L'\r';
        *out++ = c;
    }
    *out = L'\0';
    GlobalUnlock(memory);
    const Clipboard clipboard(window);
    if (clipboard && EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory)) return true;
    GlobalFree(memory);
    return false;
}
} // namespace

bool TextRenderer::copy(HWND window, const PreviewDocument& doc) const {
    const auto text = body(doc);
    size_t first = std::min(anchor_, caret_), last = std::max(anchor_, caret_);
    if (first == last) {
        if (editing_) return false;
        first = 0;
        last = text.size();
    }
    if (last <= first) return false;
    return copyText(window, text.substr(first, last - first));
}
bool TextRenderer::copyDraft(HWND window) const {
    return draft_ && copyText(window, *draft_);
}

void TextRenderer::restore(Position prior, const PreviewDocument& doc) noexcept {
    scroll_ = targetScroll_ = prior.scroll;
    zoom_ = prior.zoom;
    caret_ = anchor_ = std::min(prior.caret, doc.textBody.size());
    editing_ = prior.editing && doc.editable && !doc.readOnly;
}

bool TextRenderer::paste(HWND window, const PreviewDocument& doc) {
    if (!editing_) return false;
    std::wstring insertion;
    {
        const Clipboard clipboard(window);
        if (!clipboard) return false;
        const auto memory = GetClipboardData(CF_UNICODETEXT);
        const auto* data = memory ? static_cast<const wchar_t*>(GlobalLock(memory)) : nullptr;
        if (!data) return false;
        const auto available = GlobalSize(memory) / sizeof(wchar_t);
        const size_t length = wcsnlen_s(data, std::min(available, maxDraftUnits + 1));
        try {
            if (length <= maxDraftUnits) insertion = normalize({data, length});
        } catch (...) {
            GlobalUnlock(memory);
            throw;
        }
        GlobalUnlock(memory);
    }
    return !insertion.empty() && insert(doc, insertion);
}

void TextRenderer::spliceLines(size_t first, size_t last, std::wstring_view inserted) {
    const auto begin = std::upper_bound(lines_.begin(), lines_.end(), first);
    const auto end = std::upper_bound(begin, lines_.end(), last);
    const auto line = static_cast<size_t>(begin - lines_.begin() - 1);
    const auto oldEnd = static_cast<size_t>(end - lines_.begin());
    const auto delta = static_cast<int>(inserted.size()) - static_cast<int>(last - first);
    std::vector<uint32_t> added;
    for (size_t i = 0; i < inserted.size(); ++i)
        if (inserted[i] == L'\n') added.push_back(static_cast<uint32_t>(first + i + 1));
    const auto newEnd = line + 1 + added.size();
    const auto lineDelta = static_cast<int>(newEnd) - static_cast<int>(oldEnd);
    if (delta) for (auto it = end; it != lines_.end(); ++it) *it += delta;
    if (begin != end || !added.empty()) lines_.insert(lines_.erase(begin, end), added.begin(), added.end());
    units_ = static_cast<uint32_t>(draft_->size());
    if (!rows_.empty()) {
        const auto before = [](Row r, size_t n) { return r.line < n; };
        auto tail = std::lower_bound(rows_.begin(), rows_.end(), oldEnd, before);
        if (delta || lineDelta) for (auto it = tail; it != rows_.end(); ++it) {
            it->begin += delta;
            it->end += delta;
            it->line += lineDelta;
        }
        // Discard only the stale visual runs. Reflow will insert the new ones.
        auto from = std::lower_bound(rows_.begin(), tail, line, before);
        rows_.erase(from, tail);
    }
    dirtyFirst_ = std::min(dirtyFirst_, line);
    dirtyEnd_ = dirtyEnd_ > oldEnd ? dirtyEnd_ - oldEnd + newEnd : newEnd;
    indexLaidOut_ = false;
    preferredRow_ = noRow;
    desiredX_ = -1;
}

// Preserve non-overlapping ordinal search semantics. A match crossing the edit
// can change the phase of repeated matches; stop at the first aligned suffix.
void TextRenderer::spliceMatches(size_t first, size_t last, size_t inserted) {
    const size_t length = query_.size();
    size_t start = first >= length ? first - length + 1 : 0;
    auto begin = std::lower_bound(matches_.begin(), matches_.end(), start);
    if (begin != matches_.begin()) start = std::max(start, begin[-1] + length);
    auto tail = std::lower_bound(begin, matches_.end(), last);
    for (auto it = tail; it != matches_.end(); ++it) *it = *it - last + first + inserted;
    std::vector<size_t> found;
    const auto& value = *draft_;
    // A removed match crossing the splice may have hidden a suffix match.
    size_t boundary = first + inserted;
    if (tail != begin && tail[-1] + length > last) boundary += tail[-1] + length - last;
    while (start + length <= value.size()) {
        while (tail != matches_.end() && *tail < start) {
            boundary = *tail + length;
            ++tail;
        }
        if (start >= boundary) break;
        const size_t stop = std::min(value.size(), boundary + length - 1);
        const int at = FindStringOrdinal(FIND_FROMSTART, value.data() + start, static_cast<int>(stop - start),
            query_.data(), static_cast<int>(length), TRUE);
        if (at < 0) break;
        start += static_cast<size_t>(at);
        found.push_back(start);
        start += length;
    }
    matches_.insert(matches_.erase(begin, tail), found.begin(), found.end());
    activeMatch_ = matches_.empty() ? 0 : std::min(activeMatch_, matches_.size() - 1);
    revealMatch_ = false;
}

bool TextRenderer::replace(const PreviewDocument& doc, size_t first, size_t last, std::wstring_view text) {
    if (!editing_ || !doc.editable || doc.readOnly || (first == last && text.empty())) return false;
    const auto old = body(doc);
    if (old.size() - (last - first) + text.size() > maxDraftUnits) return false;
    if (!draft_) draft_.emplace(old);
    draft_->replace(first, last - first, text);
    caret_ = anchor_ = first + text.size();
    if (outcome_ != SaveOutcome::Conflict) outcome_.reset();
    vetoed_ = false;
    spliceLines(first, last, text);
    if (!query_.empty()) spliceMatches(first, last, text.size());
    reveal_ = true;
    return true;
}
bool TextRenderer::insert(const PreviewDocument& doc, std::wstring_view value) {
    return replace(doc, std::min(anchor_, caret_), std::max(anchor_, caret_), value);
}
bool TextRenderer::erase(const PreviewDocument& doc, bool backwards) {
    size_t start = std::min(anchor_, caret_), end = std::max(anchor_, caret_);
    if (start == end) {
        const auto text = body(doc);
        if (backwards) start = prevChar(text, start);
        else end = nextChar(text, end);
    }
    return replace(doc, start, end, {});
}
void TextRenderer::selectAll(const PreviewDocument& doc) noexcept {
    anchor_ = 0;
    caret_ = body(doc).size();
    preferredRow_ = noRow;
    desiredX_ = -1.0f;
}

size_t TextRenderer::rowAt(size_t offset) const noexcept {
    if (rows_.empty()) {
        const auto it = std::upper_bound(lines_.begin(), lines_.end(), offset);
        return it == lines_.begin() ? 0 : static_cast<size_t>(it - lines_.begin() - 1);
    }
    const auto it = std::upper_bound(rows_.begin(), rows_.end(), offset,
        [](size_t at, const Row& row) { return at < row.begin; });
    return it == rows_.begin() ? 0 : static_cast<size_t>(it - rows_.begin() - 1);
}
size_t TextRenderer::hitOffset(D2DContext& gfx, const PreviewDocument& doc, size_t index, float x) {
    const auto row = visualRow(index);
    const auto line = body(doc).substr(row.begin, row.end - row.begin);
    gfx.selectFont(gfx.bodyFont(monospaced(doc), zoom_, baseFontSize(tokens_, doc)));
    Advances offsets;
    positions(gfx, line, offsets);
    const int at = gfx.px(x);
    for (size_t pos = 0; pos < line.size();) {
        const size_t next = nextChar(line, pos);
        if (at < offsets[pos] + (offsets[next] - offsets[pos]) / 2) return row.begin + pos;
        pos = next;
    }
    return row.end;
}
float TextRenderer::caretX(D2DContext& gfx, const PreviewDocument& doc, size_t index) {
    const auto row = visualRow(index);
    gfx.selectFont(gfx.bodyFont(monospaced(doc), zoom_, baseFontSize(tokens_, doc)));
    Advances offsets;
    positions(gfx, body(doc).substr(row.begin, row.end - row.begin), offsets);
    return static_cast<float>(offsets[std::clamp<size_t>(caret_, row.begin, row.end) - row.begin]) * gfx.pixelDip();
}
bool TextRenderer::moveCaret(D2DContext& gfx, const PreviewDocument& doc, WPARAM key, bool extend, bool ctrl) {
    if (!editing_ || !indexLaidOut_) return false;
    const auto text = body(doc);
    size_t index = preferredRow_ < rowCount() && caret_ >= visualRow(preferredRow_).begin &&
        caret_ <= visualRow(preferredRow_).end ? preferredRow_ : rowAt(caret_);
    switch (key) {
    case VK_LEFT:
    case VK_RIGHT: {
        const bool left = key == VK_LEFT;
        if (!extend && anchor_ != caret_ && !ctrl)
            caret_ = left ? std::min(anchor_, caret_) : std::max(anchor_, caret_);
        else if (ctrl && left) {
            while (caret_ && iswspace(text[prevChar(text, caret_)])) caret_ = prevChar(text, caret_);
            while (caret_ && !iswspace(text[prevChar(text, caret_)])) caret_ = prevChar(text, caret_);
        } else if (ctrl) {
            while (caret_ < text.size() && !iswspace(text[caret_])) caret_ = nextChar(text, caret_);
            while (caret_ < text.size() && iswspace(text[caret_])) caret_ = nextChar(text, caret_);
        } else caret_ = left ? prevChar(text, caret_) : nextChar(text, caret_);
        preferredRow_ = noRow;
        desiredX_ = -1.0f;
        break;
    }
    case VK_HOME:
    case VK_END:
        caret_ = key == VK_HOME ? (ctrl ? 0 : visualRow(index).begin) : (ctrl ? text.size() : visualRow(index).end);
        preferredRow_ = ctrl ? noRow : index;
        desiredX_ = -1.0f;
        break;
    case VK_UP:
    case VK_DOWN:
    case VK_PRIOR:
    case VK_NEXT: {
        if (desiredX_ < 0.0f) desiredX_ = caretX(gfx, doc, index);
        const size_t distance = key == VK_PRIOR || key == VK_NEXT ?
            std::max<size_t>(1, static_cast<size_t>(page() / lineHeight_)) : 1;
        if (key == VK_UP || key == VK_PRIOR) index = index > distance ? index - distance : 0;
        else index = std::min(rowCount() - 1, index + distance);
        caret_ = hitOffset(gfx, doc, index, desiredX_);
        preferredRow_ = index;
        break;
    }
    default: return false;
    }
    if (!extend) anchor_ = caret_;
    revealCaret();
    return true;
}

void TextRenderer::pointCaret(D2DContext& gfx, const PreviewDocument& doc, D2D1_POINT_2F point, bool extend) {
    if (!indexLaidOut_) return;
    if (point.y < viewport_.top) scroll(-lineHeight_, false);
    else if (point.y >= viewport_.bottom) scroll(lineHeight_, false);
    const auto row = std::min(rowCount() - 1, static_cast<size_t>(
        std::max(0.0f, scroll_ + std::clamp(point.y, viewport_.top, viewport_.bottom) - viewport_.top) / lineHeight_));
    caret_ = hitOffset(gfx, doc, row, point.x - textX());
    preferredRow_ = row;
    desiredX_ = -1.0f;
    if (!extend) anchor_ = caret_;
}

void TextRenderer::revealCaret() noexcept {
    if (!indexLaidOut_) return;
    const size_t row = preferredRow_ < rowCount() ? preferredRow_ : rowAt(caret_);
    const float y = static_cast<float>(row) * lineHeight_;
    if (y < scroll_) scroll_ = y;
    else if (y + lineHeight_ > scroll_ + page()) scroll_ = y + lineHeight_ - page();
    scroll_ = targetScroll_ = std::clamp(scroll_, 0.0f, maxScroll());
}
void TextRenderer::search(const PreviewDocument& doc, std::wstring_view query) {
    query_.assign(query);
    activeMatch_ = 0;
    refreshSearch(doc);
}

void TextRenderer::refreshSearch(const PreviewDocument& doc) {
    const auto value = body(doc);
    matches_.clear();
    if (!query_.empty()) {
        const auto count = static_cast<int>(query_.size());
        size_t start = 0;
        while (start + query_.size() <= value.size()) {
            const int at = FindStringOrdinal(FIND_FROMSTART, value.data() + start,
                static_cast<int>(value.size() - start), query_.data(), count, TRUE);
            if (at < 0) break;
            const size_t offset = start + static_cast<size_t>(at);
            matches_.push_back(offset);
            start = offset + query_.size();
        }
    }
    activeMatch_ = matches_.empty() ? 0 : std::min(activeMatch_, matches_.size() - 1);
    revealMatch_ = !matches_.empty();
}

void TextRenderer::stepSearch(int direction) noexcept {
    if (matches_.empty()) return;
    activeMatch_ = (activeMatch_ + (direction < 0 ? matches_.size() - 1 : 1)) % matches_.size();
    revealMatch_ = true;
}

void TextRenderer::clearSearch() noexcept {
    std::wstring().swap(query_);
    matches_.clear();
    activeMatch_ = 0;
    revealMatch_ = false;
}

void TextRenderer::revealOffset(size_t offset) noexcept {
    if (!indexLaidOut_) return;
    const float y = static_cast<float>(rowAt(offset)) * lineHeight_;
    if (y < scroll_) scroll_ = y;
    else if (y + lineHeight_ > scroll_ + page()) scroll_ = y + lineHeight_ - page();
    scroll_ = targetScroll_ = std::clamp(scroll_, 0.0f, maxScroll());
}
}  // namespace fp::ui
