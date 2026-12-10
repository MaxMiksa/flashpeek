#include "MarkdownRenderer.h"
#include <algorithm>
#include <cmath>

namespace fp::ui {
namespace {
using Kind = MarkdownBlockKind;
constexpr UINT proseFlags = DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL;
constexpr float railRow = 28;

int write(D2DContext& gfx, std::wstring_view text, D2D1_RECT_F bounds, UINT flags = proseFlags) {
    if (text.empty() || bounds.right <= bounds.left) return 0;
    auto rect = gfx.pixels(bounds);
    return DrawTextW(gfx.dc(), text.data(), static_cast<int>(text.size()), &rect, flags);
}

// The parser exposes block structure. Render common inline delimiters as reading text
// without fetching images or visiting any destinations.
std::wstring inlineLabel(std::wstring_view text) {
    std::wstring result;
    result.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        if (text[i] == L'\\' && i + 1 < text.size() && std::wstring_view(L"\\*`_[]#!~").find(text[i + 1]) != text.npos) {
            result += text[i + 1]; i += 2; continue;
        }
        const auto nearby = text.substr(i, 512);
        const size_t left = text[i] == L'[' ? 0 : nearby.starts_with(L"![") ? 1 : nearby.npos;
        if (left != text.npos) {
            const size_t right = nearby.find(L"](", left + 1);
            if (right != text.npos) {
                const size_t end = nearby.find(L')', right + 2);
                if (end != text.npos) {
                    result.append(nearby.substr(left + 1, right - left - 1));
                    i += end + 1;
                    continue;
                }
            }
        }
        std::wstring_view marker;
        for (const auto token : {std::wstring_view(L"**"), std::wstring_view(L"__"), std::wstring_view(L"~~"),
                                std::wstring_view(L"`"), std::wstring_view(L"*")})
            if (nearby.starts_with(token)) { marker = token; break; }
        if (!marker.empty() && i + marker.size() < text.size() && text[i + marker.size()] != L' ') {
            const auto end = nearby.find(marker, marker.size());
            if (end != text.npos && end > marker.size() && nearby[end - 1] != L' ') {
                result.append(nearby.substr(marker.size(), end - marker.size()));
                i += end + marker.size();
                continue;
            }
        }
        result += text[i++];
    }
    return result;
}

size_t fontIndex(const MarkdownBlock& block) {
    if (block.kind == Kind::Heading) return static_cast<size_t>(2 + std::clamp(block.level, 1, 6));
    return block.kind == Kind::CodeBlock ? 1u : 0u;
}

float indent(const MarkdownBlock& b, float zoom) {
    if (b.kind == Kind::ListItem)
        return ((b.ordered ? 36.0f : 25.0f) + 14 * static_cast<float>(std::clamp(b.level, 0, 8))) * zoom;
    if (b.kind == Kind::CodeBlock || b.kind == Kind::BlockQuote) return 12 * zoom;
    return 0;
}
} // namespace

void MarkdownRenderer::fontsReset() noexcept {
    for (auto& font : fonts_) {
        if (font) DeleteObject(font);
        font = nullptr;
    }
}
void MarkdownRenderer::reset() noexcept {
    fontsReset();
    model_ = {};
    std::vector<BlockLayout>().swap(layout_);
    std::vector<bool>().swap(folded_);
    std::vector<size_t>().swap(outlineRows_);
    std::vector<unsigned>().swap(outlineGuides_);
    anchor_.reset();
    anchorInset_ = 0;
    width_ = dpiScale_ = scroll_ = outlineScroll_ = total_ = 0;
    zoom_ = 1;
    outline_ = partial_ = false;
}
void MarkdownRenderer::load(const PreviewDocument& doc, bool preserve) {
    load(parseMarkdownDocument(doc.textBody), doc.truncated, preserve);
}
void MarkdownRenderer::load(MarkdownDocument model, bool partial, bool preserve) {
    if (!preserve) reset();
    else if (!layout_.empty()) {
        anchor_ = blockAt(scroll_);
        anchorInset_ = scroll_ - layout_[*anchor_].top;
    }
    auto oldFolded = preserve ? std::move(folded_) : std::vector<bool>{};
    model_ = std::move(model);
    partial_ = partial || model_.truncated;
    for (auto& b : model_.blocks) {
        if (b.kind == Kind::CodeBlock) continue;
        if (b.kind != Kind::Table) {
            if (b.text.find_first_of(L"`*[~_\\") != b.text.npos) b.text = inlineLabel(b.text);
        } else {
            for (auto& cell : b.tableHeaders) cell = inlineLabel(cell);
            for (auto& row : b.tableRows) for (auto& cell : row) cell = inlineLabel(cell);
        }
    }
    folded_.assign(model_.outline.size(), false);
    for (size_t i = 0; i < std::min(folded_.size(), oldFolded.size()); ++i) folded_[i] = oldFolded[i];
    outlineRows();
    layout_.clear();
    width_ = 0;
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
    outlineScroll_ = std::clamp(outlineScroll_, 0.0f, std::max(0.0f,
        static_cast<float>(outlineRows_.size()) * railRow - (rail_.bottom - rail_.top)));
}

void MarkdownRenderer::arrange(D2DContext& gfx, D2D1_RECT_F viewport) {
    const float railWidth = outline_ && hasOutline() ? std::clamp(viewport.right * .24f, 102.0f, 218.0f) : 0.0f;
    rail_ = {viewport.left, TopOverlay::height, viewport.left + railWidth, viewport.bottom};
    const float x = viewport.left + railWidth + 20;
    const float right = std::max(x + 10.0f, viewport.right - 20);
    const float top = std::max(viewport.top, TopOverlay::height) + 12;
    article_ = {x, top, right, std::max(top, viewport.bottom - (partial_ ? 25 : 10))};
    if (width_ != right - x || dpiScale_ != gfx.pixelDip()) reflow(gfx);
    scroll(0);
    outlineScroll_ = std::clamp(outlineScroll_, 0.0f, std::max(0.0f,
        static_cast<float>(outlineRows_.size()) * railRow - (rail_.bottom - rail_.top)));
}

size_t MarkdownRenderer::blockAt(float y) const noexcept {
    const auto next = std::upper_bound(layout_.begin(), layout_.end(), y,
        [](float at, const BlockLayout& block) { return at < block.top; });
    return next == layout_.begin() ? 0 : static_cast<size_t>(next - layout_.begin() - 1);
}

void MarkdownRenderer::reflow(D2DContext& gfx) {
    const auto at = blockAt(scroll_);
    const auto anchor = anchor_.value_or(at);
    const float intra = anchor_ ? anchorInset_ : at < layout_.size() ? scroll_ - layout_[at].top : 0;
    anchor_.reset();
    width_ = article_.right - article_.left;
    if (dpiScale_ != gfx.pixelDip() || !fonts_[0]) {
        fontsReset();
        dpiScale_ = gfx.pixelDip();
        constexpr float sizes[] = {15, 14, 15, 30, 25, 21, 18, 16, 15};
        for (size_t i = 0; i < fonts_.size(); ++i)
            fonts_[i] = CreateFontW(-std::max(1, gfx.px(sizes[i] * zoom_)), 0, 0, 0,
                i >= 2 ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, i == 1 ? L"Consolas" : L"Segoe UI");
    }
    // Keep the incoming GDI font selection independent of this renderer's lifetime.
    DcClip state(gfx.dc(), gfx.pixels(article_));
    struct Metrics { int height; std::array<int, 95> widths; };
    std::array<Metrics, 9> metrics{};
    for (size_t i = 0; i < fonts_.size(); ++i) {
        gfx.selectFont(fonts_[i]);
        TEXTMETRICW font{};
        GetTextMetricsW(gfx.dc(), &font);
        metrics[i].height = static_cast<int>(font.tmHeight);
        if (!GetCharWidth32W(gfx.dc(), 32, 126, metrics[i].widths.data()))
            metrics[i].widths.fill(static_cast<int>(font.tmMaxCharWidth));
    }
    size_t selectedFont = fonts_.size() - 1;
    const auto measure = [&](std::wstring_view text, float width, size_t family, UINT flags) {
        const auto& metric = metrics[family];
        const int maxPixels = gfx.px(width);
        // Short ASCII lines need no GDI layout call. Leave a little room for
        // overhangs; use the exact renderer's measurement for anything else.
        int linePixels = 0, lines = 1;
        bool simple = metric.height > 0;
        for (const auto c : text) {
            if (c == L'\n') { ++lines; linePixels = 0; continue; }
            if (c < 32 || c > 126) { simple = false; break; }
            linePixels += metric.widths[c - 32];
            if (linePixels + 4 > maxPixels) { simple = false; break; }
        }
        if (simple) return static_cast<float>(metric.height * lines) * dpiScale_;
        if (selectedFont != family) { gfx.selectFont(fonts_[family]); selectedFont = family; }
        return static_cast<float>(write(gfx, text, {0, 0, width, 0}, flags | DT_CALCRECT)) * dpiScale_;
    };
    float top = 8;
    layout_.resize(model_.blocks.size());
    for (size_t i = 0; i < model_.blocks.size(); ++i) {
        const auto& block = model_.blocks[i];
        auto& box = layout_[i];
        box.top = top;
        const float padding = (block.kind == Kind::Heading ? 13 : 8) * zoom_;
        const float inset = indent(block, zoom_);
        float height = 0;
        if (block.kind == Kind::ThematicBreak) {
            height = 6 * zoom_;
        } else if (block.kind == Kind::Table) {
            box.widths.assign(block.tableHeaders.size(), 64 * zoom_);
            const auto probe = [&](const auto& row, size_t family) {
                for (size_t c = 0; c < box.widths.size() && c < row.size(); ++c) {
                    std::wstring_view text(row[c]);
                    while (!text.empty()) {
                        const auto length = text.find(L'\n');
                        const auto line = text.substr(0, std::min<size_t>(length, 128));
                        int pixels = 0;
                        for (const auto ch : line)
                            pixels += ch >= 32 && ch <= 126 ? metrics[family].widths[ch - 32] : gfx.px(17 * zoom_);
                        box.widths[c] = std::max(box.widths[c], std::min(330 * zoom_,
                            static_cast<float>(pixels) * dpiScale_ + 22 * zoom_));
                        if (length == text.npos) break;
                        text.remove_prefix(length + 1);
                    }
                }
            };
            probe(block.tableHeaders, 2);
            for (const auto& row : block.tableRows) probe(row, 0);
            box.tableWidth = 0;
            for (const auto column : box.widths) box.tableWidth += column;
            box.rowTops.assign(1, 0);
            const auto measureRow = [&](const auto& row, size_t family) {
                float h = 20 * zoom_;
                for (size_t c = 0; c < box.widths.size() && c < row.size(); ++c)
                    h = std::max(h, measure(row[c], box.widths[c] - 20 * zoom_, family, proseFlags));
                box.rowTops.push_back(box.rowTops.back() + h + 12 * zoom_);
            };
            measureRow(block.tableHeaders, 2);
            for (const auto& row : block.tableRows) measureRow(row, 0);
            height = box.tableView = std::min(box.rowTops.back(), 360 * zoom_ + box.rowTops[1]);
            box.tableScrollY = std::clamp(box.tableScrollY, 0.0f, std::max(0.0f, box.rowTops.back() - height));
            box.tableScrollX = std::clamp(box.tableScrollX, 0.0f, std::max(0.0f, box.tableWidth - width_));
        } else {
            const auto flags = proseFlags | (block.kind == Kind::CodeBlock ? DT_EXPANDTABS : 0u);
            height = std::max(18 * zoom_, measure(block.text,
                std::max(1.0f, width_ - inset - (inset ? 8 : 0)), fontIndex(block), flags));
            if (block.kind == Kind::CodeBlock || block.kind == Kind::BlockQuote) height += 16 * zoom_;
            if (block.kind == Kind::CodeBlock && !block.lang.empty()) height += 19 * zoom_;
            if (block.kind == Kind::Heading && block.level <= 2) height += 5 * zoom_;
        }
        box.height = height + padding;
        top += box.height;
    }
    total_ = top;
    if (!layout_.empty()) scroll_ = std::max(0.0f, layout_[std::min(anchor, layout_.size() - 1)].top + intra);
}

void MarkdownRenderer::draw(D2DContext& gfx, const ThemePalette& p, const PreviewDocument& doc) {
    {
        DcClip clip(gfx.dc(), gfx.pixels(article_));
        for (size_t i = blockAt(scroll_); i < layout_.size(); ++i) {
            const auto& box = layout_[i];
            const auto& b = model_.blocks[i];
            const float y = article_.top + box.top - scroll_;
            if (y >= article_.bottom) break;
            const float x = article_.left, r = article_.right;
            const float bottom = y + box.height - (b.kind == Kind::Heading ? 13 : 8) * zoom_;
            if (b.kind == Kind::ThematicBreak) {
                gfx.fill({x, y + 3, r, y + 3 + gfx.pixelDip()}, p.border);
                continue;
            }
            if (b.kind == Kind::Table) {
                const float tableRight = std::min(r, x + box.tableWidth);
                const auto drawRow = [&](const auto& row, size_t rowIndex, float top, bool heading) {
                    const float h = box.rowTops[rowIndex + 1] - box.rowTops[rowIndex];
                    if (heading) gfx.fill({x, top, tableRight, top + h}, p.codePanel);
                    gfx.selectFont(fonts_[heading ? 2 : 0]);
                    SetTextColor(gfx.dc(), rgb(p.foreground));
                    float left = x - box.tableScrollX;
                    for (size_t c = 0; c < box.widths.size() && left < tableRight; ++c) {
                        const float right = left + box.widths[c];
                        if (right > x) {
                            if (c < row.size())
                                write(gfx, row[c], {left + 10 * zoom_, top + 6 * zoom_, right - 10 * zoom_, top + h});
                            gfx.fill({right - gfx.pixelDip(), top, right, top + h}, p.border);
                        }
                        left = right;
                    }
                    gfx.fill({x, top + h - gfx.pixelDip(), tableRight, top + h}, p.border);
                };
                const float header = box.rowTops[1];
                {
                    DcClip table(gfx.dc(), gfx.pixels({x, y + header, tableRight, bottom}));
                    const auto first = std::upper_bound(box.rowTops.begin() + 1, box.rowTops.end(),
                        header + std::max(0.0f, article_.top - y - header) + box.tableScrollY);
                    const auto start = static_cast<size_t>(first - box.rowTops.begin() - 1);
                    for (size_t row = start; row > 0 && row < box.rowTops.size() - 1; ++row) {
                        const float top = y + box.rowTops[row] - box.tableScrollY;
                        if (top >= std::min(bottom, article_.bottom)) break;
                        drawRow(b.tableRows[row - 1], row, top, false);
                    }
                }
                if (y + header > article_.top) drawRow(b.tableHeaders, 0, y, true);
                continue;
            }
            gfx.selectFont(fonts_[fontIndex(b)]);
            SetTextColor(gfx.dc(), rgb(b.kind == Kind::BlockQuote ? p.secondaryForeground : p.foreground));
            float textY = y;
            if (b.kind == Kind::CodeBlock) {
                gfx.rounded({x, y, r, bottom}, 5, &p.codePanel);
                textY += 8 * zoom_;
                if (!b.lang.empty()) {
                    drawLabel(gfx, UiFont::Meta, b.lang,
                        {x + 12 * zoom_, textY, r - 8, textY + 17 * zoom_}, p.mutedForeground);
                    textY += 19 * zoom_;
                    gfx.selectFont(fonts_[fontIndex(b)]);
                    SetTextColor(gfx.dc(), rgb(p.foreground));
                }
            } else if (b.kind == Kind::BlockQuote) {
                gfx.fill({x, y, x + 3, bottom}, p.border);
                textY += 8 * zoom_;
            } else if (b.kind == Kind::ListItem) {
                const float edge = x + indent(b, zoom_);
                if (b.isTask) {
                    const float left = edge - 20 * zoom_, top = y + 3 * zoom_, size = 13 * zoom_;
                    gfx.rounded({left, top, left + size, top + size}, 2 * zoom_,
                                b.taskChecked ? &p.selected : nullptr, &p.secondaryForeground);
                    if (b.taskChecked) {
                        const HGDIOBJ pen = SelectObject(gfx.dc(), GetStockObject(DC_PEN));
                        SetDCPenColor(gfx.dc(), rgb(p.foreground));
                        MoveToEx(gfx.dc(), gfx.px(left + size * .23f), gfx.px(top + size * .52f), nullptr);
                        LineTo(gfx.dc(), gfx.px(left + size * .42f), gfx.px(top + size * .72f));
                        LineTo(gfx.dc(), gfx.px(left + size * .80f), gfx.px(top + size * .30f));
                        SelectObject(gfx.dc(), pen);
                    }
                } else {
                    const auto marker = b.ordered ? std::to_wstring(b.listNumber) + L"." : L"•";
                    write(gfx, marker, {std::max(x, edge - 36 * zoom_), y, edge - 6 * zoom_, bottom},
                          DT_SINGLELINE | DT_RIGHT | DT_NOPREFIX | DT_END_ELLIPSIS);
                }
            }
            const float inset = indent(b, zoom_);
            write(gfx, b.text, {x + inset, textY, r - (inset ? 8 : 0), bottom},
                  proseFlags | (b.kind == Kind::CodeBlock ? DT_EXPANDTABS : 0u));
            if (b.kind == Kind::Heading && b.level <= 2)
                gfx.fill({x, bottom - gfx.pixelDip(), r, bottom}, p.border);
        }
    }
    if (outline_ && hasOutline()) {
        gfx.fill(rail_, p.noticeSurface);
        gfx.fill({rail_.right - gfx.pixelDip(), rail_.top, rail_.right, rail_.bottom}, p.border);
        DcClip clip(gfx.dc(), gfx.pixels(rail_));
        const auto current = blockAt(scroll_);
        size_t active = 0;
        for (const auto i : outlineRows_) {
            if (static_cast<size_t>(model_.outline[i].blockIndex) > current) break;
            active = i;
        }
        size_t row = static_cast<size_t>(outlineScroll_ / railRow);
        for (float top = rail_.top + static_cast<float>(row) * railRow - outlineScroll_;
             row < outlineRows_.size() && top < rail_.bottom; ++row, top += railRow) {
            const auto i = outlineRows_[row];
            const auto& h = model_.outline[i];
            const float x = 6.0f + 7.0f * static_cast<float>(h.level - 1);
            if (i == active) gfx.rounded({3, top + 2, rail_.right - 3, top + 26}, 4, &p.selected);
            for (unsigned level = 0; level < 6; ++level) {
                if (!(outlineGuides_[row] & (1u << level))) continue;
                const float line = 14.0f + 7.0f * static_cast<float>(level);
                gfx.fill({line, top, line + gfx.pixelDip(), top + railRow}, p.border);
            }
            const bool branch = i + 1 < model_.outline.size() && model_.outline[i + 1].level > h.level;
            if (branch) drawLabel(gfx, UiFont::Normal, folded_[i] ? L"›" : L"⌄",
                                  {x, top, x + 16, top + railRow}, p.secondaryForeground, true);
            drawLabel(gfx, i == active ? UiFont::Title : UiFont::Meta, h.text,
                      {x + 17, top, rail_.right - 6, top + railRow}, p.foreground);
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
    dpiScale_ = 0;
}

void MarkdownRenderer::wheel(D2D1_POINT_2F point, float delta, bool horizontal) {
    if (outline_ && contains(rail_, point)) {
        outlineScroll_ = std::clamp(outlineScroll_ + delta, 0.0f, std::max(0.0f,
            static_cast<float>(outlineRows_.size()) * railRow - (rail_.bottom - rail_.top)));
        return;
    }
    const auto index = blockAt(point.y - article_.top + scroll_);
    if (index < layout_.size() && contains(article_, point)) {
        auto& box = layout_[index];
        if (!box.rowTops.empty()) {
            if (horizontal) {
                box.tableScrollX = std::clamp(box.tableScrollX + delta, 0.0f, std::max(0.0f, box.tableWidth - width_));
                return;
            }
            const float next = std::clamp(box.tableScrollY + delta, 0.0f,
                std::max(0.0f, box.rowTops.back() - box.tableView));
            if (next != box.tableScrollY) { box.tableScrollY = next; return; }
        }
    }
    if (!horizontal) scroll(delta);
}
bool MarkdownRenderer::click(D2D1_POINT_2F point) {
    if (!outline_ || !contains(rail_, point)) return false;
    const size_t row = static_cast<size_t>((point.y - rail_.top + outlineScroll_) / railRow);
    if (row >= outlineRows_.size()) return true;
    const auto i = outlineRows_[row];
    const auto& heading = model_.outline[i];
    const float edge = 22.0f + 7.0f * static_cast<float>(heading.level - 1);
    if (point.x <= edge && i + 1 < model_.outline.size() && model_.outline[i + 1].level > heading.level) {
        folded_[i] = !folded_[i];
        outlineRows();
    } else {
        const auto block = static_cast<size_t>(heading.blockIndex);
        if (block < layout_.size()) scroll_ = std::clamp(layout_[block].top, 0.0f, maximum());
    }
    return true;
}
void MarkdownRenderer::toggleOutline() { if (hasOutline()) outline_ = !outline_; }

std::wstring_view MarkdownRenderer::currentHeading() const noexcept {
    std::wstring_view result;
    const auto block = blockAt(scroll_);
    for (const auto& heading : model_.outline) {
        if (static_cast<size_t>(heading.blockIndex) > block) break;
        result = heading.text;
    }
    return result;
}
} // namespace fp::ui
