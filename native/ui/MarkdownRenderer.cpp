#include "MarkdownRenderer.h"
#include "../core/MarkdownParser.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <numeric>

namespace fp::ui {
namespace {
using Kind = MarkdownBlockKind;
using View = std::wstring_view;
constexpr UINT proseFlags = DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL;
constexpr UINT labelFlags = DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS | DT_VCENTER;
constexpr float railHeader = 42, railIndent = 14;
constexpr size_t noIndex = std::numeric_limits<size_t>::max();
constexpr size_t bodyFont = 0, codeFont = 1, boldFont = 2, italicFont = 9,
    linkFont = 10, inlineFont = 11, mathFont = 12, mathSmall = 13, codeMeta = 14, badgeFont = 15;

int write(D2DContext& gfx, View text, D2D1_RECT_F bounds, UINT flags = proseFlags) {
    if (text.empty() || bounds.right <= bounds.left) return 0;
    auto rect = gfx.pixels(bounds);
    if (flags == proseFlags) {
        if (const int height = gfx.tryPlainLine(text, rect, false)) return height;
    }
    return DrawTextW(gfx.dc(), text.data(), static_cast<int>(text.size()), &rect, flags);
}
float textWidth(D2DContext& gfx, View value) {
    SIZE size{};
    GetTextExtentPoint32W(gfx.dc(), value.data(), static_cast<int>(value.size()), &size);
    return static_cast<float>(size.cx) * gfx.pixelDip();
}
D2D1_COLOR_F blend(D2D1_COLOR_F base, D2D1_COLOR_F tint, float weight) {
    return {std::lerp(base.r, tint.r, weight), std::lerp(base.g, tint.g, weight),
            std::lerp(base.b, tint.b, weight), 1};
}
void roundedCard(D2DContext& gfx, D2D1_RECT_F bounds, float radius, D2D1_COLOR_F fill, D2D1_COLOR_F edge) {
    // Cards are part of the reading surface, not floating overlays; the
    // shared rounded primitive gives them AA without a multi-pass shadow.
    gfx.rounded(bounds, radius, &fill, &edge);
}
void cardHeader(D2DContext& gfx, D2D1_RECT_F card, float bottom, float radius, D2D1_COLOR_F color) {
    const float px = gfx.pixelDip();
    bottom = std::min(bottom, card.bottom - px);
    const float arc = std::max(0.0f, radius - px);
    if (bottom <= card.top + px || card.right <= card.left + 2 * px) return;
    DcClip clip(gfx.dc(), gfx.pixels({card.left, card.top, card.right, bottom}));
    // Extend the rounded fill below the clip; only the frame's top corners round.
    gfx.rounded({card.left + px, card.top + px, card.right - px, bottom + arc}, arc, &color);
}
bool codeCard(Kind kind) { return kind == Kind::CodeBlock || kind == Kind::Mermaid; }
size_t fontIndex(const MarkdownBlock& block) {
    if (block.kind == Kind::Heading) return static_cast<size_t>(2 + std::clamp(block.level, 1, 6));
    return codeCard(block.kind) ? codeFont : bodyFont;
}
float indent(const MarkdownBlock& b, float zoom) {
    if (b.kind == Kind::ListItem)
        return ((b.ordered ? 36.0f : 28.0f) + 14 * static_cast<float>(std::clamp(b.level, 0, 8))) * zoom;
    return b.kind == Kind::BlockQuote ? 14 * zoom : 0;
}
float gap(const MarkdownBlock& block, float zoom) {
    if (block.kind == Kind::Heading) return (block.level == 1 ? 5 : 7) * zoom;
    if (block.kind == Kind::ListItem) return 3 * zoom;
    return (block.kind == Kind::Paragraph ? 12 : 10) * zoom;
}
void line(D2DContext& gfx, D2D1_POINT_2F from, D2D1_POINT_2F to, D2D1_COLOR_F color, bool dotted = false,
          int thickness = 1) {
    const auto pen = dotted || thickness > 1 ? CreatePen(dotted ? PS_DOT : PS_SOLID, thickness, rgb(color)) : nullptr;
    const auto old = SelectObject(gfx.dc(), pen ? pen : GetStockObject(DC_PEN));
    if (!pen) SetDCPenColor(gfx.dc(), rgb(color));
    MoveToEx(gfx.dc(), gfx.px(from.x), gfx.px(from.y), nullptr);
    LineTo(gfx.dc(), gfx.px(to.x), gfx.px(to.y));
    SelectObject(gfx.dc(), old);
    if (pen) DeleteObject(pen);
}
void arrow(D2DContext& gfx, D2D1_POINT_2F from, D2D1_POINT_2F to, D2D1_COLOR_F color, bool dotted) {
    line(gfx, from, to, color, dotted);
    const float angle = std::atan2(to.y - from.y, to.x - from.x);
    for (const float offset : {-.56f, .56f}) {
        const D2D1_POINT_2F wing{to.x - 7 * std::cos(angle + offset), to.y - 7 * std::sin(angle + offset)};
        line(gfx, wing, to, color);
    }
}
D2D1_RECT_F thumbFor(D2D1_RECT_F track, float visible, float total, float scroll) {
    const float length = std::max(0.0f, track.bottom - track.top);
    const float thumbHeight = std::min(length, std::max(20.0f, length * visible / total));
    const float y = track.top + (length - thumbHeight) * std::clamp(scroll / (total - visible), 0.0f, 1.0f);
    return {track.left, y, track.right, y + thumbHeight};
}
bool copyCode(HWND owner, View text) {
    if (!owner) return false;
    // Convert the normalized preview text to the CF_UNICODETEXT CRLF convention.
    std::wstring crlf;
    crlf.reserve(text.size());
    for (const auto ch : text) { if (ch == L'\n') crlf += L'\r'; crlf += ch; }
    const size_t bytes = (crlf.size() + 1) * sizeof(wchar_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return false;
    if (auto* buffer = GlobalLock(memory)) {
        std::memcpy(buffer, crlf.c_str(), bytes);
        GlobalUnlock(memory);
    } else {
        GlobalFree(memory);
        return false;
    }
    bool copied = false;
    if (OpenClipboard(owner)) {
        if (EmptyClipboard()) copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        CloseClipboard();
    }
    if (!copied) GlobalFree(memory);
    return copied;
}
} // namespace

// Keep inline destinations inert. A run's offsets index the normalized display
// string; neither HTML nor embedded resources are fetched or executed.
MarkdownRenderer::RichText MarkdownRenderer::parseInline(std::wstring& text) {
    RichText rich;
    if (text.find_first_of(L"`*[_~\\") == text.npos) return rich;
    std::wstring result;
    result.reserve(text.size());
    const auto append = [&](View part, Style style) {
        if (part.empty()) return;
        if (style != Plain) {
            const auto offset = static_cast<uint32_t>(result.size());
            const auto length = static_cast<uint32_t>(part.size());
            if (!rich.spans.empty() && rich.spans.back().style == style &&
                rich.spans.back().start + rich.spans.back().length == offset && style != Badge && style != InlineCode)
                rich.spans.back().length += length;
            else rich.spans.push_back({offset, length, style});
        }
        result.append(part);
    };
    const auto parse = [&](auto&& self, View value, Style style, int depth) -> void {
        for (size_t i = 0; i < value.size();) {
            if (value[i] == L'\\' && i + 1 < value.size() &&
                View(L"\\*`_[]#!~$").find(value[i + 1]) != value.npos) {
                append(value.substr(i + 1, 1), style);
                i += 2;
                continue;
            }
            const auto tail = value.substr(i, 1024);
            if (depth < 3 && (tail.starts_with(L"[") || tail.starts_with(L"!["))) {
                const bool badge = tail.starts_with(L"![");
                const size_t start = badge ? 2 : 1;
                size_t end = start, brackets = 0;
                for (; end < tail.size() && tail[end] != L'\n'; ++end) {
                    if (tail[end] == L'\\' && end + 1 < tail.size()) { ++end; continue; }
                    if (tail[end] == L'[') ++brackets;
                    if (tail[end] == L']') {
                        if (!brackets) break;
                        --brackets;
                    }
                }
                if (end + 1 < tail.size() && tail[end] == L']' && tail[end + 1] == L'(') {
                    size_t close = end + 2, nested = 0;
                    for (; close < tail.size() && tail[close] != L'\n'; ++close) {
                        if (tail[close] == L'\\' && close + 1 < tail.size()) { ++close; continue; }
                        if (tail[close] == L'(') ++nested;
                        if (tail[close] == L')') {
                            if (!nested) break;
                            --nested;
                        }
                    }
                    if (end > start && close < tail.size() && tail[close] == L')') {
                        const auto label = tail.substr(start, end - start);
                        if (badge && label.find(L'\\') != label.npos) {
                            std::wstring literal;
                            literal.reserve(label.size());
                            for (size_t n = 0; n < label.size(); ++n) {
                                if (label[n] == L'\\' && n + 1 < label.size() &&
                                    View(L"\\[]").find(label[n + 1]) != label.npos) ++n;
                                literal += label[n];
                            }
                            append(literal, Badge);
                        } else if (badge) append(label, Badge);
                        else self(self, label, Link, depth + 1);
                        i += close + 1;
                        continue;
                    }
                }
            }
            View mark;
            Style next = style;
            if (tail.starts_with(L"`")) {
                const size_t n = tail.find_first_not_of(L'`');
                if (n != tail.npos && n <= 8) { mark = tail.substr(0, n); next = InlineCode; }
            } else if (depth < 3) {
                if (tail.starts_with(L"**") || tail.starts_with(L"__")) { mark = tail.substr(0, 2); next = Strong; }
                else if (tail.starts_with(L"~~")) { mark = tail.substr(0, 2); next = Strike; }
                else if (tail.starts_with(L"*") || (tail.starts_with(L"_") && (i == 0 || value[i - 1] == L' '))) {
                    mark = tail.substr(0, 1); next = Emphasis;
                }
            }
            if (!mark.empty() && tail.size() > mark.size() && (next == InlineCode || tail[mark.size()] != L' ')) {
                size_t end = tail.find(mark, mark.size());
                while (end != tail.npos && next == InlineCode &&
                       ((end && tail[end - 1] == L'`') ||
                        (end + mark.size() < tail.size() && tail[end + mark.size()] == L'`')))
                    end = tail.find(mark, end + mark.size());
                if (end != tail.npos && end > mark.size() &&
                    (next == InlineCode || tail[end - 1] != L' ') && tail.substr(0, end).find(L'\n') == tail.npos) {
                    const auto inside = tail.substr(mark.size(), end - mark.size());
                    if (next == InlineCode) append(inside, next);
                    else self(self, inside, next, depth + 1);
                    i += end + mark.size();
                    continue;
                }
            }
            // Consume a literal run, including the current failed delimiter.
            // Stop before '!' too: it can introduce an image badge.
            const auto begin = i++;
            while (i < value.size()) {
                const auto c = value[i];
                if (c == L'\\' || c == L'`' || c == L'*' || c == L'_' ||
                    c == L'~' || c == L'[' || c == L'!') break;
                ++i;
            }
            append(value.substr(begin, i - begin), style);
        }
    };
    parse(parse, text, Plain, 0);
    text.swap(result);
    return rich;
}

MarkdownRenderer::~MarkdownRenderer() { fontsReset(); }

void MarkdownRenderer::fontsReset() noexcept {
    for (auto& font : fonts_) {
        if (font) DeleteObject(font);
        font = nullptr;
    }
    glyphs_.reset();
    fontDpi_ = fontZoom_ = 0;
}
void MarkdownRenderer::reset() noexcept {
    fontsReset();
    model_ = {};
    std::vector<std::unique_ptr<Decor>>().swap(decor_);
    std::vector<BlockLayout>().swap(layout_);
    std::vector<bool>().swap(folded_);
    std::vector<size_t>().swap(outlineRows_);
    std::vector<unsigned>().swap(outlineGuides_);
    std::wstring().swap(path_);
    identity_ = {};
    deadline_ = copiedUntil_ = 0;
    copiedBlock_ = noIndex;
    anchor_.reset();
    anchorInset_ = 0;
    measuredTop_ = measuredBottom_ = -1;
    rowsDirty_ = false;
    width_ = dpiScale_ = scroll_ = outlineScroll_ = total_ = layoutZoom_ = 0;
    article_ = rail_ = articleTrack_ = {};
    zoom_ = 1;
    outline_ = partial_ = false;
}
void MarkdownRenderer::idle() noexcept {
    if (!cacheable()) { reset(); return; }
    deadline_ = GetTickCount64() + 5000;
    copiedUntil_ = 0;
    fontsReset(); // Retain measurements, not the device or its GDI handles.
}
bool MarkdownRenderer::expire() noexcept {
    if (deadline_ && GetTickCount64() >= deadline_) reset();
    return !deadline_;
}
bool MarkdownRenderer::canReuse(const PreviewDocument& doc) const noexcept {
    if (!deadline_ || GetTickCount64() >= deadline_ || doc.kind != PreviewKind::Markdown || doc.truncated) return false;
    const auto& next = doc.identity;
    if (!next.valid || identity_.size != next.size || identity_.lastWriteTime != next.lastWriteTime ||
        identity_.volumeSerial != next.volumeSerial || identity_.fileIndex != next.fileIndex ||
        CompareStringOrdinal(path_.c_str(), -1, doc.sourcePath.c_str(), -1, TRUE) != CSTR_EQUAL) return false;
    return true;
}
bool MarkdownRenderer::reuse(const PreviewDocument& doc) noexcept {
    if (!canReuse(doc)) return false;
    deadline_ = 0;
    return true;
}
void MarkdownRenderer::load(const PreviewDocument& doc, bool preserve) {
    load(parseMarkdownDocument(doc.textBody), doc.truncated, preserve);
    remember(doc, preserve);
}
void MarkdownRenderer::adoptPrepared(const PreviewDocument& doc, MarkdownRenderer& prepared) {
    // Only CPU-side data moves. Device resources and token references stay on their owner thread.
    reset();
    model_ = std::move(prepared.model_);
    decor_ = std::move(prepared.decor_);
    usedFonts_ = prepared.usedFonts_;
    folded_ = std::move(prepared.folded_);
    outlineRows_ = std::move(prepared.outlineRows_);
    outlineGuides_ = std::move(prepared.outlineGuides_);
    partial_ = doc.truncated || model_.truncated;
    remember(doc, false);
}
void MarkdownRenderer::remember(const PreviewDocument& doc, bool preserve) {
    if (!preserve && doc.kind == PreviewKind::Markdown)
        outline_ = hasOutline() && model_.outline.size() >= 6 && model_.blocks.size() >= 18;
    // Keep a single small local Markdown document. Synthetic Markdown from
    // notebooks and Office never enters the cache.
    if (doc.kind == PreviewKind::Markdown && doc.identity.valid && !doc.sourcePath.empty() && !partial_ &&
        doc.textBody.size() <= 256 * 1024 && model_.blocks.size() <= 2048) {
        path_ = doc.sourcePath;
        identity_ = doc.identity;
    }
}
void MarkdownRenderer::load(MarkdownDocument model, bool partial, bool preserve, bool literal) {
    if (!preserve) reset();
    else if (!layout_.empty()) {
        anchor_ = blockAt(scroll_);
        anchorInset_ = scroll_ - layout_[*anchor_].top;
    }
    identity_ = {};
    deadline_ = copiedUntil_ = 0;
    const auto oldFolded = preserve ? std::move(folded_) : std::vector<bool>{};
    model_ = std::move(model);
    partial_ = partial || model_.truncated;
    // Collect styles during parsing. Reopening a cached model needs the same
    // faces, but ordinary prose never needs a math or monospace font probe.
    usedFonts_.fill(false);
    usedFonts_[bodyFont] = true;
    const auto noteStyles = [&](const RichText& rich) {
        for (const auto& span : rich.spans) {
            switch (span.style) {
            case Strong: usedFonts_[boldFont] = true; break;
            case Emphasis: usedFonts_[italicFont] = true; break;
            case InlineCode: usedFonts_[inlineFont] = true; break;
            case Badge: usedFonts_[badgeFont] = true; break;
            case Link: usedFonts_[linkFont] = true; break;
            default: break;
            }
        }
    };
    if (preserve) fontsReset();
    decor_.clear();
    decor_.resize(model_.blocks.size());
    for (size_t i = 0; i < model_.blocks.size(); ++i) {
        auto& b = model_.blocks[i];
        usedFonts_[fontIndex(b)] = true;
        if (codeCard(b.kind)) {
            usedFonts_[codeMeta] = true;
            if (b.kind == Kind::Mermaid && !b.mermaid)
                b.mermaid = std::make_shared<const MermaidDiagram>(parseMermaidDiagram(b.text));
            auto item = std::make_unique<Decor>();
            item->lines.push_back(0);
            for (size_t pos = b.text.find(L'\n'); pos != b.text.npos; pos = b.text.find(L'\n', pos + 1))
                if (pos + 1 < b.text.size()) item->lines.push_back(static_cast<uint32_t>(pos + 1));
            if (b.kind == Kind::CodeBlock && !b.lang.empty() && b.text.size() <= 48 * 1024 &&
                item->lines.size() <= 1000) {
                View lang = b.lang;
                if (lang == L"powershell") lang = L"ps1";
                else if (lang == L"python") lang = L"py";
                else if (lang == L"javascript") lang = L"js";
                else if (lang == L"typescript") lang = L"ts";
                else if (lang == L"rust") lang = L"rs";
                else if (lang == L"csharp" || lang == L"c#") lang = L"cs";
                tokenizeSyntax(b.text, std::wstring(lang), item->syntax);
            }
            decor_[i] = std::move(item);
        } else if (b.kind == Kind::Table) {
            usedFonts_[boldFont] = true;
            if (literal) continue;
            const size_t cols = b.tableHeaders.size();
            for (size_t row = 0; row <= b.tableRows.size(); ++row) {
                auto& cells = row ? b.tableRows[row - 1] : b.tableHeaders;
                for (size_t col = 0; col < std::min(cols, cells.size()); ++col) {
                    auto rich = parseInline(cells[col]);
                    if (rich.spans.empty()) continue;
                    noteStyles(rich);
                    if (!decor_[i]) {
                        decor_[i] = std::make_unique<Decor>();
                        decor_[i]->cells.resize(cols * (b.tableRows.size() + 1));
                    }
                    decor_[i]->cells[row * cols + col] = std::move(rich);
                }
            }
        } else if (b.kind == Kind::Math) {
            usedFonts_[mathFont] = usedFonts_[mathSmall] = true;
        } else {
            auto rich = literal ? RichText{} : parseInline(b.text);
            if (!rich.spans.empty()) {
                noteStyles(rich);
                decor_[i] = std::make_unique<Decor>();
                decor_[i]->prose = std::move(rich);
            }
        }
    }
    if (!literal) for (auto& heading : model_.outline) parseInline(heading.text);
    folded_.assign(model_.outline.size(), false);
    for (size_t i = 0; i < std::min(folded_.size(), oldFolded.size()); ++i) folded_[i] = oldFolded[i];
    outlineRows();
    layout_.clear();
    measuredTop_ = measuredBottom_ = -1;
    rowsDirty_ = false;
    width_ = 0;
}

D2D1_RECT_F MarkdownRenderer::outlineBody() const noexcept {
    return {rail_.left, std::min(rail_.bottom, rail_.top + railHeader), rail_.right, rail_.bottom - 5};
}
void MarkdownRenderer::clampOutline() noexcept {
    const auto body = outlineBody();
    const float visible = std::max(0.0f, body.bottom - body.top);
    outlineScroll_ = std::clamp(outlineScroll_, 0.0f,
        std::max(0.0f, static_cast<float>(outlineRows_.size()) * std::max(1.0f, tokens_.metrics.outlineRowHeight) - visible));
}
void MarkdownRenderer::outlineRows() {
    outlineRows_.clear();
    outlineGuides_.clear();
    unsigned guides = 0;
    for (size_t i = 0; i < model_.outline.size(); ++i) {
        const auto level = static_cast<unsigned>(std::clamp(model_.outline[i].level, 1, 6));
        const unsigned levelBit = 1u << (level - 1);
        guides &= levelBit - 1;
        outlineRows_.push_back(i);
        outlineGuides_.push_back(guides);
        const auto branchLevel = model_.outline[i].level;
        const bool branch = i + 1 < model_.outline.size() && model_.outline[i + 1].level > branchLevel;
        if (!folded_[i]) {
            if (branch) guides |= levelBit;
        } else {
            while (i + 1 < model_.outline.size() && model_.outline[i + 1].level > branchLevel) ++i;
        }
    }
    clampOutline();
}

void MarkdownRenderer::ensureFonts(D2DContext& gfx) {
    if (fontDpi_ == gfx.pixelDip() && fontZoom_ == zoom_ && fonts_[0]) return;
    fontsReset();
    glyphs_ = std::make_unique<GlyphMetrics>();
    auto& ascii = glyphs_->ascii;
    fontDpi_ = gfx.pixelDip();
    fontZoom_ = zoom_;
    const auto& t = tokens_.typography;
    const float sizes[] = {t.markdownBodySize, t.markdownCodeSize, t.markdownBodySize,
        t.markdownH1Size, t.markdownH2Size, t.markdownH3Size, t.markdownH4Size, t.markdownH5Size, t.markdownH6Size,
        t.markdownBodySize, t.markdownBodySize, t.markdownInlineCodeSize, t.markdownFormulaSize,
        t.markdownSmallFormulaSize, t.uiMetaSize, t.markdownBadgeSize};
    DcClip state(gfx.dc(), gfx.pixels(article_));
    LOGFONTW ui{}, mono{};
    GetObjectW(gfx.font(UiFont::Normal), sizeof(ui), &ui);
    if (usedFonts_[codeFont] || usedFonts_[inlineFont])
        GetObjectW(gfx.bodyFont(true, 1), sizeof(mono), &mono);
    for (size_t i = 0; i < fonts_.size(); ++i) {
        if (!usedFonts_[i]) continue;
        const auto* family = i == codeFont || i == inlineFont ? (mono.lfFaceName[0] ? mono.lfFaceName : L"Consolas") :
            i == mathFont || i == mathSmall ? L"Cambria Math" : (ui.lfFaceName[0] ? ui.lfFaceName : L"Segoe UI");
        fonts_[i] = CreateFontW(-std::max(1, gfx.px(sizes[i] * zoom_)), 0, 0, 0,
            i >= 2 && i <= 8 ? (i <= 3 ? FW_BOLD : FW_SEMIBOLD) : FW_NORMAL,
            i == italicFont, i == linkFont, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH, family);
        gfx.selectFont(fonts_[i]);
        TEXTMETRICW tm{};
        GetTextMetricsW(gfx.dc(), &tm);
        // Cambria Math's table of glyphs needs oversized metrics for some
        // symbols. Use a compact baseline step for short reading formulas.
        lineHeights_[i] = i == mathFont || i == mathSmall ? std::max(1, gfx.px((sizes[i] + t.markdownFormulaLineExtra) * zoom_)) :
            std::max(1, static_cast<int>(tm.tmHeight));
        if (i < ascii.size()) {
            ascii[i].fill(0);
            if (!GetCharWidth32W(gfx.dc(), 32, 126, ascii[i].data())) {
                static constexpr wchar_t ascii95[] =
                    L" !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~";
                int extents[95]{};
                SIZE sz{};
                if (GetTextExtentExPointW(gfx.dc(), ascii95, 95, 0, nullptr, extents, &sz)) {
                    int prev = 0;
                    for (int k = 0; k < 95; ++k) {
                        ascii[i][k] = std::max(1, extents[k] - prev);
                        prev = extents[k];
                    }
                }
            }
            SIZE cjk{};
            const wchar_t sampleCjk = L'\u4e2d';
            glyphs_->cjk[i] = GetTextExtentPoint32W(gfx.dc(), &sampleCjk, 1, &cjk) ? cjk.cx : 0;
        }
    }
}
void MarkdownRenderer::arrange(D2DContext& gfx, D2D1_RECT_F viewport) {
    const float available = viewport.right - viewport.left;
    const float railWidth = outline_ && hasOutline() && available >= 380 ?
        std::clamp(available * .29f, tokens_.metrics.outlineRailMinWidth,
                   tokens_.metrics.outlineRailWidth) : 0.0f;
    const float top = std::min(viewport.bottom, std::max(viewport.top, tokens_.metrics.topBarHeight));
    const D2D1_RECT_F body{viewport.left, top, viewport.right, viewport.bottom};
    const auto& panes = split_.get({LayoutBox(body), railWidth, gfx.dpi()}, [&] {
        return splitRail(body, railWidth, gfx.dpi());
    });
    rail_ = panes.rail;
    const float paneWidth = std::max(0.0f, panes.main.right - panes.main.left);
    const float margin = std::min(tokens_.metrics.markdownPadX, paneWidth * .15f);
    const float width = std::max(1.0f, std::min(tokens_.metrics.markdownMaxWidth, paneWidth - 2 * margin));
    const float x = panes.main.left + std::max(margin, (paneWidth - width) * .5f);
    const float contentTop = top + tokens_.spacing.md;
    const float bottom = std::max(contentTop, viewport.bottom - (partial_ ? 28 : 14));
    const float trackRight = panes.main.right - tokens_.spacing.xs;
    article_ = {x, contentTop, x + width, bottom};
    articleTrack_ = {std::max(article_.right, trackRight - tokens_.metrics.scrollbarHotWidth),
        contentTop, trackRight, bottom};
    ensureFonts(gfx);
    if (width_ != article_.right - article_.left || dpiScale_ != gfx.pixelDip() || layoutZoom_ != zoom_ ||
        rowsDirty_ || scroll_ < measuredTop_ || std::min(total_, scroll_ + page()) > measuredBottom_)
        reflow(gfx);
    scroll(0);
    clampOutline();
}

size_t MarkdownRenderer::blockAt(float y) const noexcept {
    const auto next = std::upper_bound(layout_.begin(), layout_.end(), y,
        [](float at, const BlockLayout& block) { return at < block.top; });
    return next == layout_.begin() ? 0 : static_cast<size_t>(next - layout_.begin() - 1);
}
size_t MarkdownRenderer::headingAt(size_t block) const noexcept {
    const auto next = std::upper_bound(model_.outline.begin(), model_.outline.end(), block,
        [](size_t at, const MarkdownHeading& heading) { return at < static_cast<size_t>(heading.blockIndex); });
    return next == model_.outline.begin() ? noIndex : static_cast<size_t>(next - model_.outline.begin() - 1);
}

float MarkdownRenderer::measureRich(D2DContext& gfx, View text, RichText& rich, float width, size_t font) {
    rich.runs.clear();
    float x = 0, y = 0;
    const float step = static_cast<float>(lineHeights_[font]) * dpiScale_ + tokens_.typography.markdownLineGap * zoom_;
    const auto fontFor = [font](Style style) {
        if (style == InlineCode) return inlineFont;
        if (style == Badge) return badgeFont;
        if (style == Strong && font == bodyFont) return boldFont;
        if (style == Emphasis && font == bodyFont) return italicFont;
        if (style == Link && font == bodyFont) return linkFont;
        return font;
    };
    const auto layout = [&](size_t start, size_t end, Style style) {
        if (start == end) return;
        gfx.selectFont(fonts_[fontFor(style)]);
        const bool chip = style == InlineCode || style == Badge;
        const float pad = (style == Badge ? tokens_.spacing.sm : chip ? tokens_.spacing.xs : 0) * zoom_;
        const float trailing = style == Badge ? tokens_.spacing.xs * zoom_ : 0;
        const auto content = text.substr(start, end - start);
        if (!chip && content.size() <= 512 && content.find_first_of(L"\n\t") == text.npos &&
            !(x == 0 && y > 0 && content.front() == L' ')) {
            const float w = textWidth(gfx, content);
            if (x + w <= width) {
                rich.runs.push_back({static_cast<uint32_t>(start), static_cast<uint32_t>(content.size()), x, y, w, style});
                x += w;
                return;
            }
        }
        while (start < end) {
            if (text[start] == L'\n') { x = 0; y += step; ++start; continue; }
            size_t count = end - start;
            if (!chip) {
                count = std::min<size_t>(count, 512);
                if (start + count < end && IS_LOW_SURROGATE(text[start + count])) --count;
                const size_t separator = text.substr(start, count).find_first_of(L" \t\n");
                count = separator == 0 ? 1 : std::min(count, separator);
                if (x == 0 && y > 0 && text[start] == L' ') { ++start; continue; }
            }
            float w = textWidth(gfx, text.substr(start, count)) + 2 * pad;
            if (x && x + w > width) {
                x = 0;
                y += step;
                if (!chip && (text[start] == L' ' || text[start] == L'\t')) { start += count; continue; }
            }
            if (chip) {
                w = std::min(w, width);
            } else if (w > width && count > 1) {
                int fit = 0;
                SIZE size{};
                if (GetTextExtentExPointW(gfx.dc(), text.data() + start, static_cast<int>(count),
                    std::max(1, gfx.px(width)), &fit, nullptr, &size)) {
                    count = static_cast<size_t>(std::max(1, fit));
                    if (start + count < end && IS_LOW_SURROGATE(text[start + count])) {
                        if (count > 1) --count; else ++count;
                    }
                    w = std::min(width, textWidth(gfx, text.substr(start, count)));
                }
            }
            auto* last = rich.runs.empty() ? nullptr : &rich.runs.back();
            if (!chip && last && last->style == style && last->start + last->length == start && last->y == y) {
                last->length += static_cast<uint32_t>(count);
                last->width += w;
            } else rich.runs.push_back({static_cast<uint32_t>(start), static_cast<uint32_t>(count), x, y, w, style});
            x += w + trailing;
            start += count;
        }
    };
    size_t cursor = 0;
    for (const auto& span : rich.spans) {
        layout(cursor, span.start, Plain);
        cursor = static_cast<size_t>(span.start) + span.length;
        layout(span.start, cursor, span.style);
    }
    layout(cursor, text.size(), Plain);
    return y + step;
}

void MarkdownRenderer::paintRich(D2DContext& gfx, const ThemePalette& p, View text, const RichText& rich,
                                 D2D1_RECT_F bounds, size_t font, D2D1_COLOR_F foreground) {
    if (rich.runs.empty()) {
        gfx.selectFont(fonts_[font]);
        SetTextColor(gfx.dc(), rgb(foreground));
        write(gfx, text, bounds);
        return;
    }
    const float step = static_cast<float>(lineHeights_[font]) * dpiScale_ + tokens_.typography.markdownLineGap * zoom_;
    const float bandStart = static_cast<float>(gfx.bandTop()) * gfx.pixelDip();
    const float bandEnd = static_cast<float>(gfx.bandBottom()) * gfx.pixelDip();
    const float clipped = std::max(0.0f, std::max(article_.top, bandStart) - bounds.top - step);
    const auto first = std::lower_bound(rich.runs.begin(), rich.runs.end(), clipped,
        [](const Run& run, float y) { return run.y < y; });
    for (auto it = first; it != rich.runs.end(); ++it) {
        const auto& run = *it;
        const float y = bounds.top + run.y;
        if (y >= std::min(bounds.bottom, article_.bottom) || y > bandEnd) break;
        const float x = bounds.left + run.x;
        size_t family = font;
        auto color = foreground;
        if (run.style == Strong && font == bodyFont) family = boldFont;
        if (run.style == Emphasis && font == bodyFont) family = italicFont;
        if (run.style == Link) {
            if (font == bodyFont) family = linkFont;
            color = p.link;
        }
        const auto content = text.substr(run.start, run.length);
        if (run.style == InlineCode || run.style == Badge) {
            const bool badge = run.style == Badge;
            const float radius = badge ? step * .5f : tokens_.radius.xs * zoom_;
            const float pad = (badge ? tokens_.spacing.sm : tokens_.spacing.xs) * zoom_;
            const auto ink = badge ? blend(p.codePanel, p.accent, .08f) : p.inlineCode;
            const auto edge = badge ? p.codeBorder : ink;
            roundedCard(gfx, {x, y + 1, x + run.width, y + step - 1}, radius, ink, edge);
            gfx.selectFont(fonts_[badge ? badgeFont : inlineFont]);
            SetTextColor(gfx.dc(), rgb(badge ? p.link : color));
            write(gfx, content, {x + pad, y, x + run.width - pad, y + step}, labelFlags);
        } else {
            gfx.selectFont(fonts_[family]);
            const auto clip = gfx.pixels({x, y, bounds.right, y + step});
            gfx.text(gfx.px(x), gfx.px(y), content, color, &clip);
            if (run.style == Strike)
                gfx.fill({x, y + step * .54f, x + run.width, y + step * .54f + gfx.pixelDip()}, color);
        }
    }
}
float MarkdownRenderer::arrangeDiagram(const MarkdownBlock& block, Decor& d) {
    d.diagram = false;
    d.nodes.clear();
    d.wedges.clear();
    if (!block.mermaid) return 0;
    const auto& graph = *block.mermaid;
    const size_t n = graph.nodes.size();
    const float usable = width_ - 24 * zoom_;
    if (graph.partial || !n || n > 24 || graph.edges.size() > 48 || usable < 180 * zoom_ ||
        std::any_of(graph.edges.begin(), graph.edges.end(), [n](const auto& e) { return e.from >= n || e.to >= n; }))
        return 0;
    if (graph.kind == MermaidKind::Pie) {
        if (n > 12) return 0;
        double total = 0;
        for (const auto& node : graph.nodes) {
            double val = 0, multiplier = 0;
            for (const auto ch : node.value) {
                if (ch == L'.') { multiplier = .1; continue; }
                if (ch < L'0' || ch > L'9') return 0;
                if (multiplier) { val += static_cast<double>(ch - L'0') * multiplier; multiplier *= .1; }
                else val = val * 10 + static_cast<double>(ch - L'0');
            }
            total += val;
            d.wedges.push_back(total);
        }
        if (total <= 0) return 0;
        for (auto& angle : d.wedges) angle /= total;
        d.graphHeight = std::max(150.0f, static_cast<float>(n) * 24) * zoom_;
    } else if (graph.kind == MermaidKind::Sequence) {
        if (n > 8 || graph.edges.size() > 20 || usable / static_cast<float>(n) < 64 * zoom_) return 0;
        d.graphHeight = (68 + 34 * static_cast<float>(graph.edges.size())) * zoom_;
    } else if (graph.kind == MermaidKind::Flowchart || graph.kind == MermaidKind::State ||
               graph.kind == MermaidKind::Class || graph.kind == MermaidKind::EntityRelationship) {
        std::array<unsigned, 24> inward{}, rank{}, count{}, used{};
        std::array<bool, 24> done{};
        for (const auto& e : graph.edges) if (e.from != e.to) ++inward[e.to];
        for (size_t step = 0; step < n; ++step) {
            size_t u = 0;
            while (u < n && (done[u] || inward[u] != 0)) ++u;
            if (u == n) {
                // Break a back-edge for layout, not for drawing.
                u = 0;
                while (done[u]) ++u;
            }
            done[u] = true;
            for (const auto& e : graph.edges) if (e.from == u && !done[e.to]) {
                if (inward[e.to]) --inward[e.to];
                rank[e.to] = std::max(rank[e.to], rank[u] + 1);
            }
        }
        const bool horizontal = graph.direction == L"LR" || graph.direction == L"RL";
        for (size_t u = 0; u < n; ++u) ++count[rank[u]];
        const auto tiers = *std::max_element(rank.begin(), rank.end()) + 1;
        const auto spread = *std::max_element(count.begin(), count.end());
        const auto columns = horizontal ? tiers : spread;
        const auto rows = horizontal ? spread : tiers;
        if (usable / static_cast<float>(columns) < (horizontal ? 95 : 66) * zoom_ || rows > 13) return 0;
        for (size_t u = 0; u < n; ++u) {
            const auto tier = rank[u];
            const float a = (static_cast<float>(tier) + .5f) / static_cast<float>(tiers);
            const float b = (static_cast<float>(used[tier]++) + .5f) / static_cast<float>(count[tier]);
            d.nodes.push_back(horizontal ? D2D1_POINT_2F{graph.direction == L"RL" ? 1 - a : a, b} :
                                          D2D1_POINT_2F{b, graph.direction == L"BT" ? 1 - a : a});
        }
        d.graphHeight = (20.0f + 74.0f * static_cast<float>(rows)) * zoom_;
        d.graphColumns = static_cast<float>(columns);
    } else return 0;
    d.diagram = true;
    return d.graphHeight + 32 * zoom_;
}

void MarkdownRenderer::paintDiagram(D2DContext& gfx, const ThemePalette& p, const MarkdownBlock& block,
                                    const Decor& d, D2D1_RECT_F card, bool zh) {
    const auto& graph = *block.mermaid;
    const float z = zoom_;
    const D2D1_RECT_F area{card.left + 12 * z, card.top + 32 * z, card.right - 12 * z, card.bottom - 5 * z};
    const float width = area.right - area.left, height = area.bottom - area.top;
    const auto title = graph.title.empty() ? (zh ? L"Mermaid 图表" : L"Mermaid diagram") : View(graph.title);
    roundedCard(gfx, card, 9 * z, p.codePanel, p.codeBorder);
    drawLabel(gfx, UiFont::Title, title, {area.left, card.top, area.right, area.top}, p.secondaryForeground);
    gfx.fill({card.left + 1, area.top - gfx.pixelDip(), card.right - 1, area.top}, p.codeBorder);
    const auto surface = blend(p.codePanel, p.accent, .10f);
    const auto edgeColor = blend(p.secondaryForeground, p.accent, .42f);
    const auto node = [&](D2D1_RECT_F rect, View label) {
        roundedCard(gfx, rect, 6 * z, surface, p.codeBorder);
        drawLabel(gfx, UiFont::Title, label, {rect.left + 5, rect.top, rect.right - 5, rect.bottom}, p.foreground, true);
    };
    const auto dashed = [](View connector) {
        return connector.starts_with(L"-->>") || connector.find(L'.') != connector.npos;
    };
    if (graph.kind == MermaidKind::Sequence) {
        const float cell = width / static_cast<float>(graph.nodes.size());
        const auto center = [=](size_t i) { return area.left + cell * (static_cast<float>(i) + .5f); };
        for (size_t i = 0; i < graph.nodes.size(); ++i) {
            const float x = center(i);
            line(gfx, {x, area.top + 33 * z}, {x, area.bottom - 8 * z}, p.codeBorder, true);
            const float half = std::min(63 * z, cell / 2 - 5 * z);
            node({x - half, area.top + 6 * z, x + half, area.top + 34 * z}, graph.nodes[i].label);
        }
        for (size_t i = 0; i < graph.edges.size(); ++i) {
            const auto& e = graph.edges[i];
            const float y = area.top + (63 + static_cast<float>(i) * 34) * z, x = center(e.from), to = center(e.to);
            if (e.from != e.to) {
                arrow(gfx, {x, y}, {to, y}, edgeColor, dashed(e.connector));
                drawLabel(gfx, UiFont::Meta, e.label, {std::min(x, to) + 3, y - 21 * z,
                          std::max(x, to) - 3, y}, p.secondaryForeground, true);
            } else {
                const float side = x + (e.from + 1 == graph.nodes.size() ? -1 : 1) * std::min(30 * z, cell * .38f);
                line(gfx, {x, y}, {side, y}, edgeColor, dashed(e.connector));
                line(gfx, {side, y}, {side, y + 9 * z}, edgeColor, dashed(e.connector));
                arrow(gfx, {side, y + 9 * z}, {x, y + 9 * z}, edgeColor, dashed(e.connector));
                drawLabel(gfx, UiFont::Meta, e.label, {x - cell / 2 + 3, y - 21 * z,
                          x + cell / 2 - 3, y}, p.secondaryForeground, true);
            }
        }
    } else if (graph.kind == MermaidKind::Pie) {
        constexpr std::array<D2D1_COLOR_F, 6> palette{rgba(49, 121, 220), rgba(22, 153, 122),
            rgba(142, 93, 214), rgba(222, 150, 50), rgba(208, 86, 135), rgba(75, 153, 199)};
        constexpr double tau = 6.283185307179586;
        const float radius = std::min({74 * z, height / 2 - 6 * z, width * .21f});
        const float cx = area.left + radius + 12 * z, cy = area.top + height * .5f;
        const float labelX = cx + radius + 19 * z;
        double previous = 0;
        for (size_t i = 0; i < d.wedges.size(); ++i) {
            const auto color = palette[i % palette.size()];
            const double angle = d.wedges[i];
            if (angle > previous) {
                const auto oldBrush = SelectObject(gfx.dc(), GetStockObject(DC_BRUSH));
                const auto oldPen = SelectObject(gfx.dc(), GetStockObject(NULL_PEN));
                SetDCBrushColor(gfx.dc(), rgb(color));
                const auto ellipse = gfx.pixels({cx - radius, cy - radius, cx + radius, cy + radius});
                if (angle - previous >= .99999) Ellipse(gfx.dc(), ellipse.left, ellipse.top, ellipse.right, ellipse.bottom);
                else {
                    const auto x = [&](double a) { return gfx.px(cx + radius * static_cast<float>(std::sin(a * tau))); };
                    const auto y = [&](double a) { return gfx.px(cy - radius * static_cast<float>(std::cos(a * tau))); };
                    const int ax = x(angle), ay = y(angle), bx = x(previous), by = y(previous);
                    if (ax != bx || ay != by)
                        Pie(gfx.dc(), ellipse.left, ellipse.top, ellipse.right, ellipse.bottom, ax, ay, bx, by);
                }
                SelectObject(gfx.dc(), oldPen);
                SelectObject(gfx.dc(), oldBrush);
            }
            previous = angle;
            const float y = area.top + static_cast<float>(i) * (height / static_cast<float>(d.wedges.size()));
            roundedCard(gfx, {labelX, y + 6 * z, labelX + 8 * z, y + 14 * z}, 3 * z, color, color);
            const auto& n = graph.nodes[i];
            drawLabel(gfx, UiFont::Meta, n.label + L"  ·  " + n.value,
                      {labelX + 14 * z, y, area.right, y + 21 * z}, p.foreground);
        }
    } else {
        const float half = std::min(69 * z, width / d.graphColumns / 2 - 9 * z);
        const float h = 14 * z;
        const auto center = [&](size_t i) {
            return D2D1_POINT_2F{area.left + width * d.nodes[i].x, area.top + height * d.nodes[i].y};
        };
        const auto boundary = [&](D2D1_POINT_2F a, D2D1_POINT_2F b) {
            const float dx = b.x - a.x, dy = b.y - a.y;
            const float fraction = 1.0f / std::max(std::abs(dx) / half, std::abs(dy) / h);
            return D2D1_POINT_2F{a.x + dx * fraction, a.y + dy * fraction};
        };
        const auto relationMark = [&](D2D1_POINT_2F at, D2D1_POINT_2F toward, wchar_t mark) {
            const float angle = std::atan2(toward.y - at.y, toward.x - at.x);
            const D2D1_POINT_2F ahead{at.x + 6 * std::cos(angle), at.y + 6 * std::sin(angle)};
            if (mark == L'x') {
                line(gfx, {ahead.x - 3, ahead.y - 3}, {ahead.x + 3, ahead.y + 3}, edgeColor);
                line(gfx, {ahead.x - 3, ahead.y + 3}, {ahead.x + 3, ahead.y - 3}, edgeColor);
            } else if (mark == L'o' || mark == L'*') {
                const auto rect = D2D1_RECT_F{ahead.x - 3, ahead.y - 3, ahead.x + 3, ahead.y + 3};
                const auto fill = mark == L'*' ? edgeColor : p.codePanel;
                roundedCard(gfx, rect, 3, fill, edgeColor);
            }
        };
        for (const auto& e : graph.edges) {
            const auto a = center(e.from), b = center(e.to);
            const bool endArrow = e.connector.find(L'>') != e.connector.npos;
            const bool startArrow = e.connector.find(L'<') != e.connector.npos;
            if (e.from == e.to) {
                const D2D1_POINT_2F p1{a.x + half * .43f, a.y - h}, p2{p1.x, a.y - h - 12 * z},
                    p3{a.x - half * .43f, p2.y}, p4{p3.x, a.y - h};
                line(gfx, p1, p2, edgeColor, dashed(e.connector));
                line(gfx, p2, p3, edgeColor, dashed(e.connector));
                if (endArrow) arrow(gfx, p3, p4, edgeColor, dashed(e.connector));
                else line(gfx, p3, p4, edgeColor, dashed(e.connector));
                drawLabel(gfx, UiFont::Meta, e.label,
                    {a.x - half, p2.y - 16 * z, a.x + half, p2.y}, p.secondaryForeground, true);
                continue;
            }
            const auto start = boundary(a, b), end = boundary(b, a);
            if (endArrow) arrow(gfx, start, end, edgeColor, dashed(e.connector));
            else line(gfx, start, end, edgeColor, dashed(e.connector));
            if (startArrow) arrow(gfx, end, start, edgeColor, dashed(e.connector));
            if (!e.connector.empty()) {
                relationMark(start, end, e.connector.front());
                relationMark(end, start, e.connector.back());
            }
            if (!e.label.empty()) {
                const float x = (start.x + end.x) * .5f, y = (start.y + end.y) * .5f;
                const float labelHalf = std::min({64 * z, x - area.left, area.right - x});
                if (labelHalf > 6) {
                    gfx.selectFont(gfx.font(UiFont::Meta));
                    const float w = std::min(labelHalf, textWidth(gfx, e.label) * .5f + 5 * z);
                    const D2D1_RECT_F label{x - w, y - 9 * z, x + w, y + 9 * z};
                    roundedCard(gfx, label, 4 * z, p.codePanel, p.codePanel);
                    drawLabel(gfx, UiFont::Meta, e.label, label, p.secondaryForeground, true);
                }
            }
        }
        for (size_t i = 0; i < graph.nodes.size(); ++i) {
            const auto at = center(i);
            node({at.x - half, at.y - h, at.x + half, at.y + h}, graph.nodes[i].label);
        }
    }
}

namespace {
struct Fraction { View left, top, bottom, right; };
Fraction fractionOf(View text) {
    if (text.size() > 256 || text.find(L'\n') != text.npos) return {};
    const size_t start = text.find(L"\\frac{");
    if (start == text.npos) return {};
    const auto group = [&](size_t open) {
        if (open >= text.size() || text[open] != L'{') return text.npos;
        unsigned depth = 1;
        for (size_t i = open + 1; i < text.size(); ++i) {
            if (text[i] == L'{') ++depth;
            if (text[i] == L'}' && --depth == 0) return i;
        }
        return text.npos;
    };
    const size_t top = start + 5;
    const size_t middle = group(top);
    if (middle == text.npos || middle == top + 1) return {};
    const size_t end = group(middle + 1);
    if (end == text.npos || end == middle + 2 || text.find(L"\\frac", start + 5) != text.npos) return {};
    return {text.substr(0, start), text.substr(top + 1, middle - top - 1),
            text.substr(middle + 2, end - middle - 2), text.substr(end + 1)};
}
} // namespace

void MarkdownRenderer::reflow(D2DContext& gfx) {
    const bool changed = width_ != article_.right - article_.left || dpiScale_ != gfx.pixelDip() || layoutZoom_ != zoom_;
    const bool pinnedEnd = !changed && maximum() > 0 && scroll_ >= maximum();
    const auto at = blockAt(scroll_);
    const auto anchor = anchor_.value_or(at);
    const float intra = anchor_ ? anchorInset_ : at < layout_.size() ? scroll_ - layout_[at].top : scroll_;
    anchor_.reset();
    width_ = article_.right - article_.left;
    dpiScale_ = gfx.pixelDip();
    layoutZoom_ = zoom_;
    DcClip state(gfx.dc(), gfx.pixels(article_));
    const auto& widths = glyphs_->ascii;
    const auto& cjkWidths = glyphs_->cjk;
    size_t selectedFont = noIndex;
    const auto select = [&](size_t index) {
        if (index != selectedFont) { gfx.selectFont(fonts_[index]); selectedFont = index; }
    };
    const auto simpleBmpChar = [](wchar_t ch) noexcept {
        if (ch < 0x0080 || (ch >= 0xD800 && ch <= 0xDFFF)) return false;
        if ((ch >= 0x0300 && ch <= 0x036F) || (ch >= 0xFE20 && ch <= 0xFE2F)) return false;
        if ((ch >= 0x0590 && ch <= 0x109F) || (ch >= 0x1700 && ch <= 0x17FF) || ch >= 0xFB1D) return false;
        return true;
    };
    const auto measure = [&](View text, float width, size_t family) {
        const int maxPixels = std::max(1, gfx.px(width));
        const bool fast = family < widths.size() && widths[family][0] > 0;
        const int cjkW = family < cjkWidths.size() ? cjkWidths[family] : 0;
        if (fast) {
            auto& extra = glyphs_->extra[family];
            int pixels = 0, lines = 1, wordPixels = 0;
            bool ok = true;
            for (const auto ch : text) {
                if (ch == L'\n') { ++lines; pixels = 0; wordPixels = 0; continue; }
                int w = 0;
                if (ch >= 32 && ch <= 126) w = widths[family][ch - 32];
                else if (cjkW > 0 && ((ch >= 0x4e00 && ch <= 0x9fff) || (ch >= 0x3000 && ch <= 0x303f) ||
                                      (ch >= 0xff00 && ch <= 0xffef))) w = cjkW;
                else if (ch == L'\t') w = widths[family][0] * 4;
                else if (ch == L'\r') continue;
                else if (simpleBmpChar(ch)) {
                    if (const auto it = extra.find(ch); it != extra.end()) {
                        w = it->second;
                    } else if (extra.size() < 256) {
                        select(family);
                        SIZE glyph{};
                        if (GetTextExtentPoint32W(gfx.dc(), &ch, 1, &glyph) && glyph.cx > 0) {
                            w = glyph.cx;
                            extra.emplace(ch, w);
                        } else {
                            ok = false; break;
                        }
                    } else {
                        ok = false; break;
                    }
                }
                else { ok = false; break; }
                if (ch == L' ' || ch == L'\t') {
                    pixels += w;
                    wordPixels = 0;
                    if (pixels > maxPixels) { ++lines; pixels = 0; }
                } else if (ch >= 0x2E80) {
                    if (pixels + w > maxPixels && pixels > 0) { ++lines; pixels = w; }
                    else pixels += w;
                    wordPixels = 0;
                } else {
                    wordPixels += w;
                    if (pixels + w > maxPixels && pixels > 0) {
                        ++lines;
                        pixels = wordPixels <= maxPixels ? wordPixels : w;
                        if (wordPixels > maxPixels) wordPixels = w;
                    } else {
                        pixels += w;
                    }
                }
            }
            if (ok) return static_cast<float>(lineHeights_[family] * lines) * dpiScale_;
        }
        select(family);
        return static_cast<float>(write(gfx, text, {0, 0, width, 0}, proseFlags | DT_CALCRECT)) * dpiScale_;
    };
    // Repeated formatted paragraphs and cells can share the last measurement.
    // These references only live for this reflow (one DPI, font set and zoom).
    const RichText* previousRich = nullptr;
    View previousText;
    size_t previousFamily = noIndex;
    float previousWidth = 0, previousHeight = 0;
    const auto measureText = [&](View text, RichText* rich, float width, size_t family) {
        if (!rich || rich->spans.empty()) return measure(text, width, family);
        if (previousRich && previousFamily == family && previousWidth == width &&
            previousText == text && previousRich->spans == rich->spans) {
            rich->runs = previousRich->runs;
            return previousHeight;
        }
        previousRich = rich;
        previousText = text;
        previousFamily = family;
        previousWidth = width;
        selectedFont = noIndex;
        previousHeight = measureRich(gfx, text, *rich, width, family);
        return previousHeight;
    };

    // Keep a cheap position index even for unvisited blocks. Re-measure only
    // the viewport plus a small guard area; previously visited runs survive scroll.
    float top = 2, slideTop = 0;
    layout_.resize(model_.blocks.size());
    const float guard = std::max(64.0f, page() * .25f);
    float target = scroll_;
    const float line = lineHeights_[bodyFont] * dpiScale_;
    rowsDirty_ = false;
    measuredTop_ = 0;
    measuredBottom_ = 0;
    for (size_t i = 0; i < model_.blocks.size(); ++i) {
        const auto& block = model_.blocks[i];
        auto& box = layout_[i];
        auto* item = decor_[i].get();
        if (i && block.kind == Kind::Heading && model_.blocks[i - 1].kind != Kind::Heading)
            top += (block.level <= 2 ? tokens_.spacing.sm : tokens_.spacing.xs) * zoom_;
        if (model_.slideRatio && block.kind == Kind::Heading) {
            if (i) top = std::max(top, slideTop + width_ / model_.slideRatio + 18 * zoom_);
            slideTop = top;
        }
        const float oldTop = box.top;
        box.top = top;
        if (changed) {
            box.exact = false;
            box.rowHeights.clear();
            box.rowTops.clear();
        }
        if (i == anchor) target = std::max(0.0f, top + intra);
        if (!box.exact && (changed || !box.height)) {
            const float chars = std::max(1.0f, width_ / (8 * zoom_));
            const float lines = codeCard(block.kind) && item ? static_cast<float>(item->lines.size()) + 2 :
                block.kind == Kind::Table ? 16.0f : std::max(1.0f, std::ceil(static_cast<float>(block.text.size()) / chars));
            box.height = lines * line + gap(block, zoom_);
        }
        const bool nearby = i == anchor || (i < anchor ? oldTop + box.height >= scroll_ - guard :
            top <= target + page() + guard);
        if (!nearby || (box.exact && !box.rowsDirty)) {
            top += box.height;
            if (!box.exact && i < anchor) measuredTop_ = top;
            if (nearby) measuredBottom_ = top;
            // A hidden table is refreshed when it re-enters the measured interval.
            continue;
        }
        box.exact = true;
        box.rowsDirty = false;
        float height = 0;
        if (block.kind == Kind::ThematicBreak) {
            height = 5 * zoom_;
        } else if (block.kind == Kind::Table && !block.tableHeaders.empty()) {
            const size_t cols = block.tableHeaders.size();
            const float minColumn = 88 * zoom_, padX = tokens_.spacing.md * zoom_;
            box.widths.assign(cols, minColumn);
            const auto probe = [&](const auto& row, size_t family) {
                for (size_t c = 0; c < cols && c < row.size(); ++c) {
                    const auto text = View(row[c]).substr(0, 128);
                    int pixels = 0, linePixels = 0;
                    for (const auto ch : text) {
                        if (ch == L'\n') { pixels = std::max(pixels, linePixels); linePixels = 0; continue; }
                        linePixels += ch >= 32 && ch <= 126 ? widths[family][ch - 32] : gfx.px(16 * zoom_);
                    }
                    box.widths[c] = std::max(box.widths[c], std::min(345 * zoom_,
                        static_cast<float>(std::max(pixels, linePixels)) * dpiScale_ + 2 * padX));
                }
            };
            probe(block.tableHeaders, boldFont);
            const size_t samples = std::min<size_t>(24, block.tableRows.size());
            for (size_t n = 0; n < samples; ++n)
                probe(block.tableRows[n * block.tableRows.size() / samples], bodyFont);
            box.tableWidth = std::accumulate(box.widths.begin(), box.widths.end(), 0.0f);
            if (box.tableWidth < width_) {
                const float remaining = width_ - box.tableWidth;
                for (auto& column : box.widths) column += remaining * column / box.tableWidth;
                box.tableWidth = width_;
            } else if (const float minimum = minColumn * static_cast<float>(cols); minimum < width_) {
                const float share = (width_ - minimum) / (box.tableWidth - minimum);
                for (auto& column : box.widths) column = std::lerp(minColumn, column, share);
                box.tableWidth = width_;
            }
            // Anchor the top body row while estimated heights above it become exact.
            const size_t rowAnchor = box.rowTops.size() < 3 ? 1 :
                static_cast<size_t>(std::upper_bound(box.rowTops.begin() + 1, box.rowTops.end(),
                    box.tableScrollY + box.rowTops[1]) - box.rowTops.begin() - 1);
            const float inset = rowAnchor < box.rowTops.size() ?
                box.tableScrollY + box.rowTops[1] - box.rowTops[rowAnchor] : 0;
            box.rowHeights.resize(block.tableRows.size() + 1);
            box.rowTops.reserve(block.tableRows.size() + 2);
            box.rowTops.assign(1, 0);
            const auto measureRow = [&](const auto& row, size_t rowIndex, size_t family) {
                auto& cached = box.rowHeights[rowIndex];
                if (rowIndex == rowAnchor)
                    box.tableScrollY = box.rowTops.back() - box.rowTops[1] + inset;
                const bool visible = !rowIndex || (rowIndex + 3 >= rowAnchor &&
                    (rowIndex <= rowAnchor || box.rowTops.back() <= box.tableScrollY + box.rowTops[1] + 450 * zoom_));
                if (cached || !visible) {
                    box.rowTops.push_back(box.rowTops.back() + (cached ? cached : line + 2 * tokens_.spacing.xs * zoom_));
                    return;
                }
                float h = 17 * zoom_;
                for (size_t c = 0; c < cols && c < row.size(); ++c) {
                    auto* rich = item ? &item->cells[rowIndex * cols + c] : nullptr;
                    h = std::max(h, measureText(row[c], rich, std::max(1.0f, box.widths[c] - 2 * padX), family));
                }
                cached = h + 2 * tokens_.spacing.xs * zoom_;
                box.rowTops.push_back(box.rowTops.back() + cached);
            };
            measureRow(block.tableHeaders, 0, boldFont);
            for (size_t row = 0; row < block.tableRows.size(); ++row) measureRow(block.tableRows[row], row + 1, bodyFont);
            height = box.tableView = std::min(box.rowTops.back(), 360 * zoom_ + box.rowTops[1]);
            box.tableScrollY = std::clamp(box.tableScrollY, 0.0f, std::max(0.0f, box.rowTops.back() - height));
            box.tableScrollX = std::clamp(box.tableScrollX, 0.0f, std::max(0.0f, box.tableWidth - width_));
        } else if (codeCard(block.kind) && item) {
            if (block.kind == Kind::Mermaid) height = arrangeDiagram(block, *item);
            if (height == 0) {
                const float row = static_cast<float>(lineHeights_[codeFont]) * dpiScale_ + tokens_.typography.markdownLineGap * zoom_;
                box.codeGutter = (20.0f + static_cast<float>(std::to_wstring(item->lines.size()).size()) * 7) * zoom_;
                size_t longest = 0;
                for (const auto start : item->lines) {
                    const auto rest = View(block.text).substr(start);
                    const auto lineText = rest.substr(0, rest.find(L'\n'));
                    size_t columns = 0;
                    for (auto ch : lineText) columns += ch == L'\t' ? 4 - columns % 4 : ch >= 0x2e80 ? 2 : 1;
                    longest = std::max(longest, columns);
                }
                box.codeWidth = static_cast<float>(longest) *
                    static_cast<float>(std::max(1, widths[codeFont][0])) * dpiScale_ + 14 * zoom_;
                box.codeScroll = std::clamp(box.codeScroll, 0.0f,
                    std::max(0.0f, box.codeWidth - width_ + box.codeGutter));
                height = (30 + 2 * tokens_.spacing.sm) * zoom_ + row * static_cast<float>(item->lines.size()) +
                    (box.codeWidth > width_ - box.codeGutter ? 5 * zoom_ : 0);
            }
        } else if (block.kind == Kind::Math) {
            const auto fraction = fractionOf(block.text);
            height = fraction.top.empty() ? std::max(34 * zoom_, measure(block.text,
                std::max(1.0f, width_ - 30 * zoom_), mathFont)) + 20 * zoom_ : 66 * zoom_;
        } else {
            const auto inset = indent(block, zoom_);
            if (!item && block.text.size() >= 256 && block.text.find(L'\t') == View::npos) {
                decor_[i] = std::make_unique<Decor>();
                item = decor_[i].get();
            }
            if (item && item->prose.spans.empty()) {
                // Cache plain wrapped lines too. paintRich binary-searches the
                // first visible run instead of asking DrawText to wrap each band.
                const auto family = fontIndex(block);
                select(family);
                const float step = lineHeights_[family] * dpiScale_ + tokens_.typography.markdownLineGap * zoom_;
                const int limit = std::max(1, gfx.px(width_ - inset - (block.kind == Kind::BlockQuote ? 10 * zoom_ : 0)));
                auto& runs = item->prose.runs;
                runs.clear();
                const View text(block.text);
                for (size_t pos = 0; pos < text.size();) {
                    const auto window = text.substr(pos, 2048);
                    const size_t count = std::min(window.size(), window.find(L'\n'));
                    int fit = 0;
                    SIZE size{};
                    if (count) GetTextExtentExPointW(gfx.dc(), window.data(), static_cast<int>(count), limit,
                                                    &fit, nullptr, &size);
                    size_t n = count ? static_cast<size_t>(std::max(1, fit)) : 0;
                    if (n < count) {
                        const auto space = window.substr(0, n).rfind(L' ');
                        if (space != View::npos && space > n / 2) n = space + 1;
                    }
                    if (pos + n < text.size() && IS_LOW_SURROGATE(text[pos + n])) {
                        if (n > 1) --n; else ++n;
                    }
                    if (n) runs.push_back({static_cast<uint32_t>(pos), static_cast<uint32_t>(n), 0, height, 0, Plain});
                    pos += n;
                    if (pos < text.size() && text[pos] == L'\n') ++pos;
                    height += step;
                }
            } else height = std::max(16 * zoom_, measureText(block.text, item ? &item->prose : nullptr,
                std::max(1.0f, width_ - inset - (block.kind == Kind::BlockQuote ? 10 * zoom_ : 0)),
                fontIndex(block)));
            if (block.kind == Kind::BlockQuote) height += 14 * zoom_;
        }
        if (model_.slideRatio && block.kind == Kind::Heading) height += 5 * zoom_;
        box.height = height + gap(block, zoom_);
        top += box.height;
        measuredBottom_ = top;
    }
    if (model_.slideRatio && !layout_.empty()) top = std::max(top, slideTop + width_ / model_.slideRatio);
    total_ = top;
    if (!layout_.empty()) {
        const auto& current = layout_[std::min(anchor, layout_.size() - 1)];
        scroll_ = pinnedEnd ? maximum() : std::clamp(current.top + intra, 0.0f, maximum());
    }
}
D2D1_RECT_F MarkdownRenderer::copyButton(D2D1_RECT_F card) const noexcept {
    return {card.right - 32 * zoom_, card.top + 3 * zoom_, card.right - 6 * zoom_, card.top + 27 * zoom_};
}
void MarkdownRenderer::paintCode(D2DContext& gfx, const ThemePalette& p, const MarkdownBlock& block, const Decor& d,
                                 const BlockLayout& box, D2D1_RECT_F card, D2D1_POINT_2F pointer, bool zh, size_t index) {
    const float z = zoom_;
    const float radius = tokens_.radius.lg * z, px = gfx.pixelDip();
    roundedCard(gfx, card, radius, p.codePanel, p.codeBorder);
    const float cap = card.top + 30 * z;
    cardHeader(gfx, card, cap, radius, blend(p.codePanel, p.foreground, .032f));
    gfx.fill({card.left + px, cap - px, card.right - px, cap}, p.codeBorder);
    const auto button = copyButton(card);
    if (cap >= article_.top) {
        View lang = block.lang;
        if (block.kind == Kind::Mermaid) lang = zh ? L"Mermaid · 无法绘制，显示源文" : L"Mermaid · diagram unavailable, showing source";
        else if (lang.empty()) lang = zh ? L"代码" : L"Code";
        else if (lang == L"powershell" || lang == L"ps1") lang = L"PowerShell";
        else if (lang == L"typescript" || lang == L"ts") lang = L"TypeScript";
        else if (lang == L"javascript" || lang == L"js") lang = L"JavaScript";
        else if (lang == L"python" || lang == L"py") lang = L"Python";
        drawLabel(gfx, UiFont::Meta, lang, {card.left + tokens_.spacing.md * z, card.top, button.left - 4, cap},
                  p.secondaryForeground);
        const bool hovered = contains(button, pointer);
        const bool copied = index == copiedBlock_ && copiedUntil_ > GetTickCount64();
        if (hovered) gfx.rounded(button, tokens_.radius.md * z, &p.hover);
        drawIconLabel(gfx, copied ? L"\uE73E" : L"\uE8C8", copied ? L"✓" : L"▢", button,
                      copied ? p.accent : p.secondaryForeground);
    }

    const float top = cap + tokens_.spacing.sm * z;
    const float rowHeight = static_cast<float>(lineHeights_[codeFont]) * dpiScale_ + tokens_.typography.markdownLineGap * z;
    const float bodyLeft = card.left + box.codeGutter;
    const float firstVisible = std::max(0.0f, article_.top - top);
    const size_t first = static_cast<size_t>(firstVisible / rowHeight);
    const float bottom = std::min(card.bottom - 4 * z, article_.bottom);
    const float codeRight = card.right - 6 * z;
    const auto clip = gfx.pixels({bodyLeft, top, codeRight, bottom});
    const D2D1_COLOR_F colors[]{p.foreground, p.synKeyword, p.synString, p.synComment, p.synNumber, p.synType};
    gfx.selectFont(fonts_[codeFont]);
    const float glyph = std::max(gfx.pixelDip(), textWidth(gfx, L" "));
    for (size_t i = first; i < d.lines.size(); ++i) {
        const float y = top + static_cast<float>(i) * rowHeight;
        if (y >= bottom) break;
        if (!gfx.intersectsBand(y, y + rowHeight)) continue;
        gfx.selectFont(fonts_[codeMeta]);
        SetTextColor(gfx.dc(), rgb(p.mutedForeground));
        write(gfx, std::to_wstring(i + 1), {card.left + 2, y, bodyLeft - 10 * z, y + rowHeight},
              DT_RIGHT | DT_SINGLELINE | DT_NOPREFIX);
        if (bodyLeft >= codeRight) continue;
        gfx.selectFont(fonts_[codeFont]);
        const size_t firstOffset = d.lines[i];
        const size_t end = i + 1 < d.lines.size() ? d.lines[i + 1] - 1 :
            block.text.size() - (block.text.ends_with(L'\n') ? 1 : 0);
        size_t cursor = firstOffset;
        float x = bodyLeft - box.codeScroll;
        const auto source = View(block.text).substr(firstOffset, end - firstOffset);
        const bool simple = source.size() > 512 &&
            std::all_of(source.begin(), source.end(), [](wchar_t ch) { return ch >= 32 && ch < 127; });
        if (simple && box.codeScroll > 0) {
            const size_t hidden = std::min(source.size(), static_cast<size_t>(box.codeScroll / glyph));
            x += static_cast<float>(hidden) * glyph;
            cursor += hidden;
        }
        auto token = std::lower_bound(d.syntax.begin(), d.syntax.end(), cursor,
            [](const SyntaxSpan& span, size_t offset) { return static_cast<size_t>(span.start) + span.length <= offset; });
        size_t column = 0;
        while (cursor < end && x < codeRight) {
            if (block.text[cursor] == L'\t') {
                const size_t spaces = 4 - column % 4;
                x += glyph * static_cast<float>(spaces);
                column += spaces;
                ++cursor;
                continue;
            }
            while (token != d.syntax.end() && static_cast<size_t>(token->start) + token->length <= cursor) ++token;
            size_t limit = end;
            TokenKind kind = TokenKind::Plain;
            if (token != d.syntax.end()) {
                if (token->start > cursor) limit = std::min(limit, static_cast<size_t>(token->start));
                else {
                    limit = std::min(limit, static_cast<size_t>(token->start) + token->length);
                    kind = token->kind;
                }
            }
            auto word = View(block.text).substr(cursor, limit - cursor);
            word = word.substr(0, word.find(L'\t'));
            // Bound the GDI call for single lines far longer than the viewport.
            if (word.size() > 1024) {
                const size_t len = IS_LOW_SURROGATE(word[1024]) ? 1023 : 1024;
                word = word.substr(0, len);
            }
            if (word.empty()) break;
            const float spanWidth = simple ? static_cast<float>(word.size()) * glyph : textWidth(gfx, word);
            if (x + spanWidth > bodyLeft) gfx.text(gfx.px(x), gfx.px(y), word, colors[static_cast<size_t>(kind)], &clip);
            x += spanWidth;
            column += word.size();
            cursor += word.size();
        }
    }
    const float visible = card.right - bodyLeft;
    if (visible > 0 && box.codeWidth > visible && card.bottom <= article_.bottom) {
        const float w = std::max(8.0f, visible * visible / box.codeWidth);
        const float x = bodyLeft + (visible - w) * (box.codeScroll / (box.codeWidth - visible));
        const auto rail = D2D1_RECT_F{bodyLeft, card.bottom - 7 * z, card.right - 2, card.bottom - 5 * z};
        roundedCard(gfx, {x, rail.top, std::min(x + w, rail.right), rail.bottom}, 1.0f, p.codeBorder, p.codeBorder);
    }
}

D2D1_RECT_F MarkdownRenderer::scrollbar() const noexcept {
    return articleTrack_;
}

void MarkdownRenderer::draw(D2DContext& gfx, const ThemePalette& p, const PreviewDocument& doc, D2D1_POINT_2F pointer) {
    const float z = zoom_;
    {
        DcClip clip(gfx.dc(), gfx.pixels(article_));
        const float bandTop = static_cast<float>(gfx.bandTop()) * gfx.pixelDip();
        const float bandEnd = static_cast<float>(gfx.bandBottom()) * gfx.pixelDip();
        for (size_t i = blockAt(scroll_ + std::max(0.0f, bandTop - article_.top - 1)); i < layout_.size(); ++i) {
            const auto& box = layout_[i];
            const auto& b = model_.blocks[i];
            const auto* item = decor_[i].get();
            const float y = article_.top + box.top - scroll_;
            if (y >= article_.bottom || y > bandEnd + 1) break;
            const float x = article_.left, r = article_.right;
            const float bottom = y + box.height - gap(b, z);
            if (bottom <= article_.top || !gfx.intersectsBand(y - 1, y + box.height + 1)) continue;
            if (b.kind == Kind::ThematicBreak) {
                gfx.fill({x, y + 2, r, y + 2 + gfx.pixelDip()}, p.codeBorder);
                continue;
            }
            if (codeCard(b.kind) && item) {
                const D2D1_RECT_F card{x, y, r, bottom};
                if (item->diagram) paintDiagram(gfx, p, b, *item, card, doc.zh);
                else paintCode(gfx, p, b, *item, box, card, pointer, doc.zh, i);
                continue;
            }
            if (b.kind == Kind::Math) {
                roundedCard(gfx, {x, y, r, bottom}, 8 * z, p.codePanel, p.codeBorder);
                const auto fraction = fractionOf(b.text);
                bool rendered = false;
                if (!fraction.top.empty()) {
                    gfx.selectFont(fonts_[mathSmall]);
                    const float fracWidth = std::max(textWidth(gfx, fraction.top), textWidth(gfx, fraction.bottom)) + 12 * z;
                    gfx.selectFont(fonts_[mathFont]);
                    const float left = textWidth(gfx, fraction.left), right = textWidth(gfx, fraction.right);
                    const float overall = left + fracWidth + right;
                    if (overall <= width_ - 20 * z) {
                        const float mid = (y + bottom) * .5f, start = (x + r - overall) * .5f;
                        SetTextColor(gfx.dc(), rgb(p.foreground));
                        write(gfx, fraction.left, {start, y, start + left + 1, bottom}, labelFlags);
                        write(gfx, fraction.right, {start + left + fracWidth, y, r, bottom}, labelFlags);
                        gfx.selectFont(fonts_[mathSmall]);
                        const float edge = start + left;
                        write(gfx, fraction.top, {edge, y, edge + fracWidth, mid}, labelFlags | DT_CENTER);
                        write(gfx, fraction.bottom, {edge, mid, edge + fracWidth, bottom}, labelFlags | DT_CENTER);
                        gfx.fill({edge, mid, edge + fracWidth, mid + gfx.pixelDip()}, p.foreground);
                        rendered = true;
                    }
                }
                if (!rendered) {
                    gfx.selectFont(fonts_[mathFont]);
                    SetTextColor(gfx.dc(), rgb(p.foreground));
                    write(gfx, b.text, {x + 15 * z, y + 10 * z, r - 15 * z, bottom}, proseFlags | DT_CENTER);
                }
                continue;
            }
            if (b.kind == Kind::Table && !box.rowTops.empty()) {
                const float tableRight = std::min(r, x + box.tableWidth);
                const float header = box.rowTops[1];
                const auto panel = blend(p.background, p.codePanel, .25f);
                const float radius = tokens_.radius.lg * z, px = gfx.pixelDip();
                const D2D1_RECT_F card{x, y, tableRight, bottom};
                roundedCard(gfx, card, radius, panel, p.codeBorder);
                cardHeader(gfx, card, y + header, radius, p.codePanel);
                const auto drawRow = [&](const auto& row, size_t rowIndex, float top, bool heading) {
                    const float h = box.rowTops[rowIndex + 1] - box.rowTops[rowIndex];
                    if (!gfx.intersectsBand(top, top + h)) return;
                    float left = x - box.tableScrollX;
                    for (size_t c = 0; c < box.widths.size() && left < tableRight; ++c) {
                        const float right = left + box.widths[c];
                        if (right > x) {
                            if (c < row.size()) {
                                const float padX = tokens_.spacing.md * z, padY = tokens_.spacing.xs * z;
                                const auto bounds = D2D1_RECT_F{left + padX, top + padY, right - padX, top + h};
                                if (item) paintRich(gfx, p, row[c], item->cells[rowIndex * box.widths.size() + c],
                                                   bounds, heading ? boldFont : bodyFont, p.foreground);
                                else {
                                    gfx.selectFont(fonts_[heading ? boldFont : bodyFont]);
                                    SetTextColor(gfx.dc(), rgb(p.foreground));
                                    write(gfx, row[c], bounds);
                                }
                            }
                        }
                        left = right;
                    }
                    if (top + h < bottom - px)
                        gfx.fill({x + px, top + h - px, tableRight - px, top + h}, p.codeBorder);
                };
                {
                    DcClip table(gfx.dc(), gfx.pixels({x + px, y + header, tableRight - px, bottom - px}));
                    const auto first = std::upper_bound(box.rowTops.begin() + 1, box.rowTops.end(),
                        header + std::max(0.0f, article_.top - y - header) + box.tableScrollY);
                    const auto start = static_cast<size_t>(first - box.rowTops.begin() - 1);
                    for (size_t row = start; row > 0 && row < box.rowTops.size() - 1; ++row) {
                        const float top = y + box.rowTops[row] - box.tableScrollY;
                        if (top >= std::min(bottom, article_.bottom)) break;
                        drawRow(b.tableRows[row - 1], row, top, false);
                    }
                }
                if (y + header > article_.top) {
                    DcClip headerClip(gfx.dc(), gfx.pixels({x + px, y + px, tableRight - px, y + header}));
                    drawRow(b.tableHeaders, 0, y, true);
                }
                continue;
            }
            if (model_.slideRatio && b.kind == Kind::Heading) {
                gfx.fill({x, y, r, y + 2 * z}, p.accent);
            }
            float textY = y + (model_.slideRatio && b.kind == Kind::Heading ? 5 * z : 0);
            if (b.kind == Kind::BlockQuote) {
                const auto fill = blend(p.background, p.accent, .045f);
                roundedCard(gfx, {x, y, r, bottom}, 6 * z, fill, fill);
                roundedCard(gfx, {x + 1, y + 4 * z, x + 4 * z, bottom - 4 * z}, 1.5f * z, p.accent, p.accent);
                textY += 7 * z;
            } else if (b.kind == Kind::ListItem) {
                const float edge = x + indent(b, z);
                if (b.isTask) {
                    const float size = 14 * z, left = edge - 21 * z;
                    const float top = y + std::max(0.0f, (static_cast<float>(lineHeights_[bodyFont]) * dpiScale_ - size) * .5f);
                    const auto& accent = p.accent;
                    const auto border = b.taskChecked ? accent : p.border;
                    gfx.rounded({left, top, left + size, top + size}, tokens_.radius.xs * z,
                                b.taskChecked ? &accent : nullptr, &border);
                    if (b.taskChecked) {
                        const int stroke = std::max(1, gfx.px(1.5f * z));
                        const D2D1_POINT_2F elbow{left + size * .41f, top + size * .71f};
                        line(gfx, {left + size * .22f, top + size * .51f}, elbow, p.onAccent, false, stroke);
                        line(gfx, elbow, {left + size * .79f, top + size * .28f}, p.onAccent, false, stroke);
                    }
                } else {
                    gfx.selectFont(fonts_[bodyFont]);
                    SetTextColor(gfx.dc(), rgb(p.secondaryForeground));
                    const auto marker = b.ordered ? std::to_wstring(b.listNumber) + L"." : L"•";
                    write(gfx, marker, {std::max(x, edge - 36 * z), y, edge - 8 * z, bottom},
                          DT_SINGLELINE | DT_RIGHT | DT_NOPREFIX | DT_END_ELLIPSIS);
                }
            }
            const bool subtitle = i == 1 && b.kind == Kind::Paragraph && b.text.size() <= 120 &&
                model_.blocks.front().kind == Kind::Heading && model_.blocks.front().level == 1;
            const auto foreground = b.kind == Kind::BlockQuote || subtitle ? p.secondaryForeground : p.foreground;
            const D2D1_RECT_F bounds{x + indent(b, z), textY, r - (b.kind == Kind::BlockQuote ? 10 * z : 0), bottom};
            if (item) paintRich(gfx, p, b.text, item->prose, bounds, fontIndex(b), foreground);
            else {
                gfx.selectFont(fonts_[fontIndex(b)]);
                SetTextColor(gfx.dc(), rgb(foreground));
                write(gfx, b.text, bounds);
            }
        }
    }
    if (maximum() > 0 && page() > 1) {
        const auto track = scrollbar();
        gfx.thinScrollbar(track, thumbFor(track, page(), total_, scroll_), p, contains(track, pointer));
    }
    if (rail_.right > rail_.left && rail_.bottom > rail_.top) {
        gfx.fill(rail_, blend(p.background, p.rail, p.rail.a));
        gfx.fill({rail_.right - gfx.pixelDip(), rail_.top, rail_.right, rail_.bottom}, p.codeBorder);
        const auto body = outlineBody();
        if (gfx.intersectsBand(rail_.top, body.top)) {
            DcClip head(gfx.dc(), gfx.pixels(rail_));
            const auto collapse = D2D1_RECT_F{rail_.right - 33, rail_.top + 7, rail_.right - 8, body.top - 7};
            if (contains(collapse, pointer))
                roundedCard(gfx, collapse, 5, p.pill, p.pillEdge);
            drawLabel(gfx, UiFont::Icon, L"\uE8FD", {rail_.left + 13, rail_.top, rail_.left + 31, body.top},
                      p.secondaryForeground);
            drawLabel(gfx, UiFont::Title, doc.zh ? L"大纲" : L"Outline",
                      {rail_.left + 37, rail_.top, collapse.left, body.top}, p.foreground);
            drawLabel(gfx, UiFont::Icon, L"\uE76B", collapse, p.secondaryForeground, true);
        }
        DcClip clip(gfx.dc(), gfx.pixels(body));
        const auto current = headingAt(blockAt(scroll_));
        const auto next = current == noIndex ? outlineRows_.begin() :
            std::upper_bound(outlineRows_.begin(), outlineRows_.end(), current);
        const size_t active = outlineRows_.empty() ? noIndex :
            next == outlineRows_.begin() ? outlineRows_.front() : *std::prev(next);
        const float railRow = std::max(1.0f, tokens_.metrics.outlineRowHeight);
        size_t row = static_cast<size_t>(outlineScroll_ / railRow);
        for (float top = body.top + static_cast<float>(row) * railRow - outlineScroll_;
             row < outlineRows_.size() && top < body.bottom; ++row, top += railRow) {
            if (!gfx.intersectsBand(top, top + railRow)) continue;
            const auto i = outlineRows_[row];
            const auto& h = model_.outline[i];
            const float x = body.left + 11 + railIndent * static_cast<float>(std::clamp(h.level, 1, 6) - 1);
            const D2D1_RECT_F highlight{x - 2, top + 1, body.right - 11, top + railRow - 1};
            for (unsigned level = 0; level < 6; ++level) {
                if (!(outlineGuides_[row] & (1u << level))) continue;
                const float at = body.left + 18 + railIndent * static_cast<float>(level);
                gfx.fill({at, top, at + gfx.pixelDip(), top + railRow}, p.codeBorder);
            }
            if (i == active) {
                gfx.rounded(highlight, tokens_.radius.md, &p.selected);
                gfx.rounded({x + 2, top + 5, x + 5, top + railRow - 5}, 1.5f, &p.accent);
            } else if (contains(highlight, pointer)) {
                const auto fill = blend(p.rail, p.accent, .09f);
                gfx.rounded(highlight, tokens_.radius.md, &fill);
            }
            const bool branch = i + 1 < model_.outline.size() && model_.outline[i + 1].level > h.level;
            if (branch) {
                const float mid = top + railRow * .5f;
                const D2D1_POINT_2F a = folded_[i] ? D2D1_POINT_2F{x + 7, mid - 4} : D2D1_POINT_2F{x + 5, mid - 2};
                const D2D1_POINT_2F b = folded_[i] ? D2D1_POINT_2F{x + 11, mid} : D2D1_POINT_2F{x + 9, mid + 2};
                const D2D1_POINT_2F c = folded_[i] ? D2D1_POINT_2F{x + 7, mid + 4} : D2D1_POINT_2F{x + 13, mid - 2};
                line(gfx, a, b, p.secondaryForeground);
                line(gfx, b, c, p.secondaryForeground);
            }
            drawLabel(gfx, UiFont::Normal, h.text,
                      {x + 21, top, body.right - 12, top + railRow}, p.foreground);
        }
        const float total = static_cast<float>(outlineRows_.size()) * railRow, visible = body.bottom - body.top;
        if (visible > 1 && total > visible) {
            const auto track = D2D1_RECT_F{body.right - 3 - tokens_.metrics.scrollbarHotWidth, body.top, body.right - 3, body.bottom};
            gfx.thinScrollbar(track, thumbFor(track, visible, total, outlineScroll_), p, contains(track, pointer));
        }
    }
    if (partial_) drawLabel(gfx, UiFont::Meta, doc.zh ? L"仅显示部分内容" : L"Partial preview",
                            {article_.left, article_.bottom, article_.right, article_.bottom + 24}, p.mutedForeground);
}

float MarkdownRenderer::maximum() const noexcept { return std::max(0.0f, total_ - page()); }
void MarkdownRenderer::scroll(float distance) noexcept { scroll_ = std::clamp(scroll_ + distance, 0.0f, maximum()); }
void MarkdownRenderer::scrollTo(bool end) noexcept { scroll_ = end ? maximum() : 0.0f; }

void MarkdownRenderer::zoom(int direction) noexcept {
    zoom_ = direction == 0 ? 1.0f : std::clamp(zoom_ * (direction > 0 ? 1.15f : 1.0f / 1.15f), .6f, 2.2f);
}

void MarkdownRenderer::wheel(D2D1_POINT_2F point, float delta, bool horizontal) {
    if (contains(rail_, point)) {
        if (!horizontal) { outlineScroll_ += delta; clampOutline(); }
        return;
    }
    const auto index = blockAt(point.y - article_.top + scroll_);
    if (index < layout_.size() && contains(article_, point)) {
        auto& box = layout_[index];
        const float contentBottom = article_.top + box.top + box.height - gap(model_.blocks[index], zoom_) - scroll_;
        if (point.y < contentBottom && !box.rowTops.empty()) {
            if (horizontal) {
                box.tableScrollX = std::clamp(box.tableScrollX + delta, 0.0f, std::max(0.0f, box.tableWidth - width_));
                return;
            }
            const float next = std::clamp(box.tableScrollY + delta, 0.0f,
                std::max(0.0f, box.rowTops.back() - box.tableView));
            if (next != box.tableScrollY) { box.tableScrollY = next; rowsDirty_ = box.rowsDirty = true; return; }
        }
        if (point.y < contentBottom && horizontal && box.codeWidth) {
            box.codeScroll = std::clamp(box.codeScroll + delta, 0.0f,
                std::max(0.0f, box.codeWidth - width_ + box.codeGutter));
        }
    }
    if (!horizontal) scroll(delta);
}
size_t MarkdownRenderer::hoverTarget(D2D1_POINT_2F point) const noexcept {
    if (maximum() > 0 && contains(scrollbar(), point)) return 1;
    if (rail_.right > rail_.left && contains(rail_, point)) {
        const auto body = outlineBody();
        if (contains({rail_.right - 33, rail_.top + 7, rail_.right - 8, body.top - 7}, point)) return 2;
        if (!contains(body, point)) return 0;
        const float step = std::max(1.0f, tokens_.metrics.outlineRowHeight);
        if (step * static_cast<float>(outlineRows_.size()) > body.bottom - body.top &&
            contains({body.right - 3 - tokens_.metrics.scrollbarHotWidth, body.top, body.right - 3, body.bottom}, point))
            return 3;
        const auto row = static_cast<size_t>((point.y - body.top + outlineScroll_) / step);
        if (row >= outlineRows_.size()) return 0;
        const float top = body.top + static_cast<float>(row) * step - outlineScroll_;
        const float x = body.left + 11 + railIndent * static_cast<float>(
            std::clamp(model_.outline[outlineRows_[row]].level, 1, 6) - 1);
        return contains({x - 2, top + 1, body.right - 11, top + step - 1}, point) ? 4 + row : 0;
    }
    if (!contains(article_, point)) return 0;
    const auto i = blockAt(point.y - article_.top + scroll_);
    if (i >= layout_.size() || !codeCard(model_.blocks[i].kind) || !decor_[i] || decor_[i]->diagram) return 0;
    const auto button = copyButton({article_.left, article_.top + layout_[i].top - scroll_, article_.right, 0});
    return contains(button, point) ? 4 + outlineRows_.size() + i : 0;
}

bool MarkdownRenderer::click(D2D1_POINT_2F point, HWND owner) {
    if (contains(rail_, point)) {
        const auto body = outlineBody();
        if (point.y < body.top) {
            if (point.x >= rail_.right - 39) toggleOutline();
            return true;
        }
        const float railRow = std::max(1.0f, tokens_.metrics.outlineRowHeight);
        const size_t row = static_cast<size_t>((point.y - body.top + outlineScroll_) / railRow);
        if (row >= outlineRows_.size()) return true;
        const auto i = outlineRows_[row];
        const auto& h = model_.outline[i];
        const float edge = body.left + 29 + railIndent * static_cast<float>(std::clamp(h.level, 1, 6) - 1);
        if (point.x <= edge && i + 1 < model_.outline.size() && model_.outline[i + 1].level > h.level) {
            folded_[i] = !folded_[i];
            outlineRows();
        } else {
            const auto block = static_cast<size_t>(h.blockIndex);
            if (block < layout_.size()) scroll_ = std::clamp(layout_[block].top, 0.0f, maximum());
        }
        return true;
    }
    const auto track = scrollbar();
    if (maximum() > 0 && page() > 1 && contains(track, point)) {
        const auto thumb = thumbFor(track, page(), total_, scroll_);
        if (point.y < thumb.top) scroll(-page() * .9f);
        else if (point.y > thumb.bottom) scroll(page() * .9f);
        return true;
    }
    if (!contains(article_, point)) return false;
    const size_t index = blockAt(point.y - article_.top + scroll_);
    if (index >= layout_.size() || !codeCard(model_.blocks[index].kind) || !decor_[index] ||
        decor_[index]->diagram) return false;
    const auto& box = layout_[index];
    const D2D1_RECT_F card{article_.left, article_.top + box.top - scroll_, article_.right, 0};
    if (!contains(copyButton(card), point)) return false;
    if (copyCode(owner, model_.blocks[index].text)) {
        copiedBlock_ = index;
        copiedUntil_ = GetTickCount64() + 900;
    }
    return true;
}
void MarkdownRenderer::toggleOutline() { if (hasOutline()) outline_ = !outline_; }

std::wstring_view MarkdownRenderer::currentHeading() const noexcept {
    const auto index = headingAt(blockAt(scroll_));
    return index == noIndex ? View{} : View(model_.outline[index].text);
}
} // namespace fp::ui
