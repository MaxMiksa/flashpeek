#include "RenderBudget.h"
#include "TableRenderer.h"
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <numeric>

namespace fp::ui {
namespace {
constexpr auto noRow = static_cast<size_t>(-1);
float textWidth(std::wstring_view text) {
    float width = 0;
    for (const auto ch : text.substr(0, 64)) width += ch >= 0x2e80 ? 13.0f : 7.0f;
    return std::clamp(width + 24, 78.0f, 390.0f);
}
std::optional<double> number(const std::wstring& text) noexcept {
    const wchar_t* start = text.c_str();
    const wchar_t* limit = start + text.size();
    while (start < limit && std::iswspace(*start)) ++start;
    if (start == limit) return {};
    const auto* digits = start + (*start == L'+' || *start == L'-');
    if (!(digits < limit && ((*digits >= L'0' && *digits <= L'9') || *digits == L'.'))) return {};
    if (limit - digits >= 2 && digits[0] == L'0' && (digits[1] == L'x' || digits[1] == L'X')) return {};
    wchar_t* end = nullptr;
    const double value = std::wcstod(start, &end);
    if (end == start || !std::isfinite(value)) return {};
    while (end < limit && std::iswspace(*end)) ++end;
    return end == limit ? std::optional{value} : std::nullopt;
}
int compareText(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.empty() || b.empty()) return a.empty() == b.empty() ? 0 : a.empty() ? -1 : 1;
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) -
        CSTR_EQUAL;
}
std::wstring date(int64_t millis) {
    constexpr int64_t epoch = 11644473600000;
    if (!millis || millis < -epoch || millis > INT64_MAX / 10000 - epoch) return L"—";
    const auto ticks = static_cast<uint64_t>(millis + epoch) * 10000;
    const FILETIME utc{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
    FILETIME local{};
    SYSTEMTIME parts{};
    if (!FileTimeToLocalFileTime(&utc, &local) || !FileTimeToSystemTime(&local, &parts)) return L"—";
    wchar_t label[40]{};
    if (!GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &parts, nullptr, label, ARRAYSIZE(label), nullptr))
        return L"—";
    return label;
}
} // namespace

void TableRenderer::load(const PreviewDocument& doc) {
    reset();
    const bool zh = doc.zh;
    if (doc.kind == PreviewKind::Table) {
        auto data = parseDelimitedTable(doc.textBody, doc.extension == L"tsv" ? L'\t' : L',');
        rows_ = std::move(data.rows);
        headers_ = std::move(data.headers);
        size_t columns = headers_.size();
        for (const auto& row : rows_) columns = std::max(columns, row.size());
        headers_.resize(columns);
        for (size_t i = 0; i < columns; ++i)
            if (headers_[i].empty()) headers_[i] = (zh ? L"列 " : L"Column ") + std::to_wstring(i + 1);
        summary_ = std::to_wstring(rows_.size()) + (zh ? L" 行 · " : L" rows · ") +
            std::to_wstring(columns) + (zh ? L" 列" : L" cols");
        if (doc.truncated || data.truncated) summary_ += zh ? L" · 仅显示部分内容" : L" · Partial preview";
        measure(false);
    }
}

void TableRenderer::updateFolderSummary(bool zh, const OverviewDocument& data) {
    const std::wstring lower = data.truncated || data.timedOut ? L"≥ " : L"";
    summary_ = lower + std::to_wstring(data.folders) + (zh ? L" 文件夹 · " : L" folders · ") +
        lower + std::to_wstring(data.files) + (zh ? L" 文件 · " : L" files · ") +
        lower + humanSize(data.totalBytes, zh);
    if (data.statisticsPending) summary_ += zh ? L" · 当前层" : L" · Current level";
    if (data.truncated || data.timedOut || entries_.size() >= 500)
        summary_ += zh ? L" · 部分结果" : L" · Partial";
}

void TableRenderer::loadOverview(const PreviewDocument& doc, OverviewDocument data) {
    reset();
    const bool zh = doc.zh, folder = doc.kind == PreviewKind::Folder;
    overviewZh_ = zh;
    entries_.reserve(data.entries.size());
    rows_.reserve(data.entries.size());
    const auto append = [&](OverviewEntry& entry) {
        entries_.push_back({entry.size, entry.modifiedUnixMs, entry.isDirectory});
        auto& row = rows_.emplace_back(folder ? 3 : 4);
        row[0] = std::move(entry.name);
        if (entry.isDirectory) row[0] += L"/";
        if (!folder) row[3] = entry.isEncrypted ? (zh ? L"是" : L"Yes") : L"—";
    };
    // Keep directories first without a partition buffer or a second copy of each name.
    if (folder)
        for (auto& entry : data.entries) if (entry.isDirectory) append(entry);
    for (auto& entry : data.entries) if (!folder || !entry.isDirectory) append(entry);
    const wchar_t* lower = data.truncated || data.timedOut ? L"≥ " : L"";
    headers_ = {zh ? L"名称" : L"Name", zh ? L"大小" : L"Size",
        zh ? L"修改日期" : L"Modified"};
    if (!folder) headers_.push_back(zh ? L"加密" : L"Encrypted");
    if (folder) {
        updateFolderSummary(zh, data);
    } else {
        summary_ = lower + std::to_wstring(data.files + data.folders) + (zh ? L" 项 · " : L" entries · ") +
            lower + humanSize(data.totalBytes, zh);
        if (data.totalBytes) {
            summary_ += (zh ? L" · 压缩后 " : L" · Packed ") + std::wstring(lower) + humanSize(data.packedBytes, zh);
            if (!data.truncated) {
                const double saved = 100.0 * (1.0 - static_cast<double>(data.packedBytes) / static_cast<double>(data.totalBytes));
                summary_ += L" (" + std::to_wstring(static_cast<int>(std::clamp(std::round(saved), -9999.0, 100.0))) +
                    (zh ? L"% 节省)" : L"% saved)");
            }
        }
    }
    if (!folder && (data.truncated || data.timedOut || data.listLimited))
        summary_ += zh ? L" · 部分结果" : L" · Partial";
    if (data.truncated && entries_.empty())
        summary_ += zh ? L" · 无法读取目录清单" : L" · Catalog unavailable";
    measure(true);
}

std::wstring_view TableRenderer::entryName(size_t index) const noexcept {
    std::wstring_view name = rows_[index][0];
    if (entries_[index].directory) name.remove_suffix(1); // Only the display slash we appended.
    return name;
}

void TableRenderer::formatOverviewRow(size_t index) const {
    auto& row = rows_[index];
    if (!row[2].empty()) return;
    const auto& entry = entries_[index];
    row[1] = entry.directory ? L"—" : humanSize(entry.size, overviewZh_);
    row[2] = date(entry.modifiedUnixMs);
}

void TableRenderer::loadSqlite(const PreviewDocument& doc, SqlitePreview data, size_t selected, bool selectable) {
    reset();
    choice_ = selected;
    choices_ = std::move(data.tables);
    choicesSelectable_ = selectable;
    railTitle_ = doc.zh ? L"数据表" : L"Tables";
    summary_ = doc.zh ? L"SQLite · 只读" : L"SQLite · Read-only";
    if (data.tablesLimited) summary_ += doc.zh ? L" · 部分数据表" : L" · Partial catalog";
    if (data.table) {
        auto& table = *data.table;
        for (auto& col : table.columns) {
            if (!col.type.empty()) col.name += L" · " + col.type;
            headers_.push_back(std::move(col.name));
        }
        rows_.reserve(table.rows.size());
        for (auto& row : table.rows) {
            auto& cells = rows_.emplace_back();
            cells.reserve(row.size());
            for (auto& cell : row) {
                switch (cell.kind) {
                case SqliteCellKind::Null: cells.emplace_back(L"NULL"); break;
                case SqliteCellKind::Text: cells.push_back(std::move(cell.text)); break;
                case SqliteCellKind::Blob:
                    cells.push_back(L"[BLOB · " + std::to_wstring(cell.blobBytes) + L" B]");
                    break;
                }
            }
        }
        summary_ += L" · " + std::to_wstring(rows_.size()) + (doc.zh ? L" 行" : L" rows");
        if (table.rowsLimited || table.columnsLimited) summary_ += doc.zh ? L" · 部分结果" : L" · Partial";
    }
    measure(false);
}

void TableRenderer::loadWorkbook(const PreviewDocument& doc, std::vector<OfficeSheet> sheets, size_t selected) {
    reset();
    sheets_ = std::move(sheets);
    choice_ = sheets_.size();
    selectSheet(doc, selected);
}

void TableRenderer::selectSheet(const PreviewDocument& doc, size_t selected) {
    if (selected >= sheets_.size()) return;
    // The active sheet lives in rows_, not in two independent cell matrices.
    if (choice_ < sheets_.size()) sheets_[choice_].rows = std::move(rows_);
    auto sheets = std::move(sheets_);
    auto choices = std::move(choices_);
    reset();
    sheets_ = std::move(sheets);
    choices_ = std::move(choices);
    choice_ = selected;
    if (choices_.empty()) {
        choices_.reserve(sheets_.size());
        for (auto& sheet : sheets_) choices_.push_back(std::move(sheet.name));
    }
    railTitle_ = doc.zh ? L"工作表" : L"Sheets";
    auto& sheet = sheets_[selected];
    rows_ = std::move(sheet.rows);
    size_t columns = 0;
    for (const auto& row : rows_) columns = std::max(columns, row.size());
    headers_.reserve(columns);
    for (size_t i = 1; i <= columns; ++i) {
        std::wstring label;
        for (size_t n = i; n; n = (n - 1) / 26)
            label.insert(label.begin(), static_cast<wchar_t>(L'A' + (n - 1) % 26));
        headers_.push_back(std::move(label));
    }
    summary_ = choices_[selected] + (doc.zh ? L" · 只读 · " : L" · Read-only · ") +
        std::to_wstring(rows_.size()) + (doc.zh ? L" 行" : L" rows");
    if (doc.truncated || sheet.truncated) summary_ += doc.zh ? L" · 部分结果" : L" · Partial";
    measure(false);
}

void TableRenderer::measure(bool overview) {
    widths_.resize(headers_.size());
    for (size_t i = 0; i < widths_.size(); ++i) widths_[i] = textWidth(headers_[i]) + 10.0f;
    const auto samples = std::min(rows_.size(), measureRows);
    for (size_t n = 0; n < samples; ++n) {
        const auto index = sampleRow(n, rows_.size());
        if (overview) formatOverviewRow(index);
        const auto& row = rows_[index];
        for (size_t i = 0; i < std::min(widths_.size(), row.size()); ++i) {
            if (widths_[i] < 390.0f) widths_[i] = std::max(widths_[i], textWidth(row[i]));
        }
    }
    if (overview && !widths_.empty()) widths_[0] = std::max(220.0f, widths_[0]);
    for (const auto width : widths_) totalWidth_ += width;
}

void TableRenderer::arrange(D2D1_RECT_F viewport) {
    float x = viewport.left;
    const float r = viewport.right, y = viewport.top;
    rail_ = railHeading_ = {};
    if (choices_.size() > 1) {
        const float end = x + std::min(166.0f, (r - x) * .32f);
        railHeading_ = {x, y, end, y + 30};
        rail_ = {x, y + 30, end, std::max(y + 30, viewport.bottom - 14)};
        const float height = rail_.bottom - rail_.top;
        const float pos = static_cast<float>(choice_) * rowHeight_;
        if (height > 0.0f && !railArranged_) {
            railArranged_ = true;
            if (pos < railScroll_) railScroll_ = pos;
            if (pos + rowHeight_ > railScroll_ + height) railScroll_ = pos + rowHeight_ - height;
        }
        scrollRail(0);
        x = end + 10;
    }
    columnExtra_ = widths_.empty() ? 0 :
        std::max(0.0f, r - x - totalWidth_) / static_cast<float>(widths_.size());
    header_ = {x, y, r, y + 36};
    body_ = {x, header_.bottom, r, std::max(header_.bottom, viewport.bottom - 14)};
    scroll(0);
    scrollX(0);
}

float TableRenderer::maxScroll() const noexcept {
    return std::max(0.0f, static_cast<float>(rows_.size()) * rowHeight_ - (body_.bottom - body_.top));
}
float TableRenderer::maxScrollX() const noexcept {
    return std::max(0.0f, totalWidth_ - (body_.right - body_.left));
}
void TableRenderer::scroll(float dip) noexcept { scroll_ = std::clamp(scroll_ + dip, 0.0f, maxScroll()); }
void TableRenderer::scrollX(float dip) noexcept {
    scrollX_ = std::clamp(scrollX_ + dip, 0.0f, maxScrollX());
    hotHeader_ = headerHit(pointer_);
}

std::optional<size_t> TableRenderer::headerHit(D2D1_POINT_2F point) const noexcept {
    if (!contains(header_, point) || rows_.empty()) return {};
    const float x = point.x - header_.left + scrollX_;
    float right = 0;
    for (size_t i = 0; i < widths_.size(); ++i) {
        right += widths_[i] + columnExtra_;
        if (x < right) return i;
    }
    return {};
}

bool TableRenderer::setPointer(D2D1_POINT_2F point) noexcept {
    pointer_ = point;
    const auto next = headerHit(point);
    if (hotHeader_ == next) return false;
    hotHeader_ = next;
    return true;
}

bool TableRenderer::sortHeader(D2D1_POINT_2F point) {
    const auto column = headerHit(point);
    if (!column) return false;
    const auto next = sortColumn_ != column ? Sort::Ascending :
        sort_ == Sort::Ascending ? Sort::Descending : Sort::Original;
    sortBy(*column, next);
    scroll_ = 0;
    return true;
}

void TableRenderer::sortBy(size_t column, Sort next) {
    const auto priorSelection = sourceIndex(selected_);
    if (next == Sort::Original) {
        order_.clear();
        selected_ = priorSelection;
    } else {
        if (column == 1 || column == 2)
            for (size_t i = 0; i < entries_.size(); ++i) formatOverviewRow(i);
        const auto cell = [&](size_t row) -> std::wstring_view {
            return column < rows_[row].size() ? std::wstring_view(rows_[row][column]) : std::wstring_view{};
        };
        std::vector<std::optional<double>> numbers(rows_.size());
        for (size_t i = 0; i < rows_.size(); ++i)
            if (column < rows_[i].size()) numbers[i] = number(rows_[i][column]);
        order_.resize(rows_.size());
        std::iota(order_.begin(), order_.end(), size_t{0});
        const auto before = [&](int comparison, size_t a, size_t b) {
            return comparison ? (next == Sort::Ascending ? comparison < 0 : comparison > 0) : a < b;
        };
        const auto lexical = [&](size_t a, size_t b) { return before(compareText(cell(a), cell(b)), a, b); };
        const auto numeric = [&](size_t a, size_t b) {
            return before((*numbers[a] > *numbers[b]) - (*numbers[a] < *numbers[b]), a, b);
        };
        const auto split = std::partition(order_.begin(), order_.end(), [&](size_t row) { return numbers[row].has_value(); });
        std::sort(order_.begin(), split, numeric);
        std::sort(split, order_.end(), lexical);
        if (split != order_.begin() && split != order_.end()) {
            // Merge the numeric and text runs by their visible labels. A mixed
            // column can have cyclic pairwise rules (2 < 10 < 1x < 2), so never
            // pass the mixed comparator to std::sort. Each run keeps its order.
            const auto count = static_cast<size_t>(split - order_.begin());
            const auto runs = order_;
            size_t n = 0, t = count;
            for (auto& row : order_) {
                if (n < count && (t == runs.size() || lexical(runs[n], runs[t]))) row = runs[n++];
                else row = runs[t++];
            }
        }
        if (priorSelection < rows_.size())
            selected_ = static_cast<size_t>(std::find(order_.begin(), order_.end(), priorSelection) - order_.begin());
    }
    sortColumn_ = next == Sort::Original ? std::nullopt : std::optional{column};
    sort_ = next;
}

void TableRenderer::draw(D2DContext& gfx, const ThemePalette& p, const PreviewDocument& doc) const {
    const float bandTop = static_cast<float>(gfx.bandTop()) * gfx.pixelDip();
    const float bandBottom = static_cast<float>(gfx.bandBottom()) * gfx.pixelDip();
    if (choices_.size() > 1 && gfx.intersectsBand(railHeading_.top, railHeading_.bottom)) {
        gfx.fill(railHeading_, p.codePanel);
        drawLabel(gfx, UiFont::Title, railTitle_, {railHeading_.left + 10, railHeading_.top,
            railHeading_.right - 6, railHeading_.bottom}, p.foreground);
    }
    if (choices_.size() > 1 && gfx.intersectsBand(rail_.top, rail_.bottom)) {
        gfx.fill(rail_, p.noticeSurface);
        DcClip clip(gfx.dc(), gfx.pixels(rail_));
        const auto [first, end] = bandLines(rail_.top, rail_.bottom, railScroll_, rowHeight_,
            bandTop, bandBottom, choices_.size());
        float y = rail_.top + static_cast<float>(first) * rowHeight_ - railScroll_;
        for (size_t i = first; i < end; ++i, y += rowHeight_) {
            const D2D1_RECT_F row{rail_.left, y, rail_.right, y + rowHeight_};
            if (i == choice_) {
                gfx.fill(row, p.selected);
                gfx.fill({row.left, row.top, row.left + 2, row.bottom}, p.ring);
            }
            drawLabel(gfx, i == choice_ ? UiFont::Title : UiFont::Normal, choices_[i],
                {row.left + 10, row.top, row.right - 6, row.bottom},
                i == choice_ || choicesSelectable_ ? p.foreground : p.mutedForeground);
        }
    }
    if (headers_.empty()) {
        if (gfx.intersectsBand(body_.top, body_.top + 36))
            drawLabel(gfx, UiFont::Normal, doc.zh ? L"没有可显示的行" : L"No rows to display",
                      {body_.left, body_.top, body_.right, body_.top + 36}, p.mutedForeground, true);
        return;
    }
    size_t firstColumn = 0;
    float firstX = body_.left - scrollX_;
    while (firstColumn < widths_.size() && firstX < body_.left) {
        const float right = firstX + widths_[firstColumn] + columnExtra_;
        if (right > body_.left) break;
        firstX = right;
        ++firstColumn;
    }
    std::wstring flat;
    // Within one band, identical cells on the same solid background can reuse
    // the previous raster. Fractional DPI can alternate between two row heights.
    struct PaintedRow {
        const std::vector<std::wstring>* cells = nullptr;
        int top = 0, height = 0;
    } painted[2];
    const PaintedRow* reuse = nullptr;
    const auto drawRow = [&](const auto& row, float top, float bottom, bool heading) {
        float x = firstX;
        const auto end = std::min(widths_.size(), row.size());
        for (size_t i = firstColumn; i < end && x < body_.right; ++i) {
            const float right = x + widths_[i] + columnExtra_;
            if (heading || !row[i].empty()) {
                if (heading && hotHeader_ == i) gfx.fill({x, top, right, bottom}, p.hover);
                const bool sorted = heading && sortColumn_ == i;
                const float left = x + 14, edge = right - 8;
                if (reuse && i < reuse->cells->size() && row[i] == (*reuse->cells)[i]) {
                    const int at = gfx.px(left);
                    if (BitBlt(gfx.dc(), at, gfx.px(top), gfx.px(edge) - at, reuse->height - 1,
                               gfx.dc(), at, reuse->top, SRCCOPY)) {
                        x = right;
                        continue;
                    }
                }
                std::wstring_view label = row[i];
                if (label.find(L'\n') != label.npos) {
                    flat = label;
                    std::replace(flat.begin(), flat.end(), L'\n', L'↵');
                    label = flat;
                }
                drawLabel(gfx, heading ? UiFont::Title : UiFont::Normal,
                    label, {left, top, edge - (sorted ? 13.0f : 0.0f), bottom}, p.foreground);
                if (sorted) {
                    SIZE text{};
                    GetTextExtentPoint32W(gfx.dc(), row[i].data(), static_cast<int>(row[i].size()), &text);
                    const float at = std::min(edge - 12, left + static_cast<float>(text.cx) * gfx.pixelDip() + 4);
                    const float middle = (top + bottom) * .5f;
                    const float sign = sort_ == Sort::Ascending ? 1.0f : -1.0f;
                    const POINT triangle[]{{gfx.px(at), gfx.px(middle + sign * 3)},
                        {gfx.px(at + 8), gfx.px(middle + sign * 3)}, {gfx.px(at + 4), gfx.px(middle - sign * 3)}};
                    const auto brush = SelectObject(gfx.dc(), GetStockObject(DC_BRUSH));
                    const auto pen = SelectObject(gfx.dc(), GetStockObject(NULL_PEN));
                    SetDCBrushColor(gfx.dc(), rgb(p.foreground));
                    Polygon(gfx.dc(), triangle, ARRAYSIZE(triangle));
                    SelectObject(gfx.dc(), pen);
                    SelectObject(gfx.dc(), brush);
                }
            }
            x = right;
        }
    };
    if (gfx.intersectsBand(header_.top, header_.bottom)) {
        DcClip clip(gfx.dc(), gfx.pixels(header_));
        gfx.fill(header_, p.rail);
        drawRow(headers_, header_.top, header_.bottom, true);
        gfx.fill({header_.left, header_.bottom - gfx.pixelDip(), header_.right, header_.bottom}, p.border);
    }
    const auto [first, end] = bandLines(body_.top, body_.bottom, scroll_, rowHeight_,
        bandTop, bandBottom, rows_.size());
    if (first < end) {
        DcClip clip(gfx.dc(), gfx.pixels(body_));
        RECT visible{};
        const bool simpleClip = GetClipBox(gfx.dc(), &visible) == SIMPLEREGION;
        float top = body_.top + static_cast<float>(first) * rowHeight_ - scroll_;
        for (size_t index = first; index < end; ++index, top += rowHeight_) {
            const bool selected = selected_ == index;
            if (selected) {
                gfx.fill({body_.left, top, body_.right, top + rowHeight_}, p.selected);
                gfx.fill({body_.left, top, body_.left + 2 * gfx.pixelDip(), top + rowHeight_}, p.accent);
            }
            const auto source = sourceIndex(index);
            if (!entries_.empty()) formatOverviewRow(source);
            const int y = gfx.px(top), height = gfx.px(top + rowHeight_) - y;
            auto& prior = painted[height & 1];
            const bool reusable = simpleClip && !selected && height > 1 &&
                gfx.px(top + rowHeight_ - gfx.pixelDip()) == y + height - 1;
            reuse = reusable && prior.cells && prior.height == height ? &prior : nullptr;
            drawRow(rows_[source], top, top + rowHeight_, false);
            // Only complete, unselected rows are valid sources. The separator
            // must occupy exactly the final pixel, which is redrawn below.
            if (reusable && y >= visible.top && y + height <= visible.bottom)
                prior = {&rows_[source], y, height};
            gfx.fill({body_.left, top + rowHeight_ - gfx.pixelDip(), body_.right, top + rowHeight_}, p.border);
        }
    }
    if (maxScrollX() > 0 && gfx.intersectsBand(body_.bottom + 4, body_.bottom + 8)) {
        const float width = body_.right - body_.left;
        const float handle = std::max(16.0f, width * width / totalWidth_);
        const float left = body_.left + scrollX_ * (width - handle) / maxScrollX();
        gfx.rounded({left, body_.bottom + 4, left + handle, body_.bottom + 8}, 2, &p.border);
    }
}

void TableRenderer::scrollRail(float delta) noexcept {
    const auto limit = std::max(0.0f, static_cast<float>(choices_.size()) * rowHeight_ - (rail_.bottom - rail_.top));
    railScroll_ = std::clamp(railScroll_ + delta, 0.0f, limit);
}
bool TableRenderer::railWheel(D2D1_POINT_2F point, float delta) noexcept {
    if (!contains(rail_, point)) return false;
    scrollRail(delta);
    return true;
}
std::optional<size_t> TableRenderer::railHit(D2D1_POINT_2F point) const noexcept {
    if (!choicesSelectable_ || !contains(rail_, point)) return {};
    const auto index = static_cast<size_t>((point.y - rail_.top + railScroll_) / rowHeight_);
    return index < choices_.size() && index != choice_ ? std::optional{index} : std::nullopt;
}
std::optional<size_t> TableRenderer::railStep(int direction) const noexcept {
    if (!choicesSelectable_ || choices_.size() <= 1) return {};
    if (direction < 0 && choice_ > 0) return choice_ - 1;
    if (direction > 0 && choice_ + 1 < choices_.size()) return choice_ + 1;
    return {};
}

bool TableRenderer::select(D2D1_POINT_2F point) noexcept {
    if (!contains(body_, point)) return false;
    const auto row = static_cast<size_t>((point.y - body_.top + scroll_) / rowHeight_);
    if (row >= rows_.size()) return false;
    selected_ = row;
    return true;
}
TableRenderer::Position TableRenderer::position() const {
    const auto index = sourceIndex(selected_);
    return {index < entries_.size() ? std::wstring(entryName(index)) : std::wstring{}, scroll_, scrollX_, sortColumn_, sort_};
}
void TableRenderer::restore(const Position& position) {
    if (position.column && *position.column < headers_.size()) sortBy(*position.column, position.sort);
    selected_ = noRow;
    for (size_t i = 0; i < entries_.size(); ++i) {
        if (entryName(i) == position.name) {
            selected_ = i;
            break;
        }
    }
    if (selected_ != noRow && !order_.empty())
        selected_ = static_cast<size_t>(std::find(order_.begin(), order_.end(), selected_) - order_.begin());
    scroll_ = std::clamp(position.vertical, 0.0f, maxScroll());
    scrollX_ = std::clamp(position.horizontal, 0.0f, maxScrollX());
}
void TableRenderer::ensureSelection() noexcept {
    const float top = static_cast<float>(selected_) * rowHeight_;
    const float page = body_.bottom - body_.top;
    if (top < scroll_) scroll_ = top;
    if (top + rowHeight_ > scroll_ + page) scroll_ = top + rowHeight_ - page;
    scroll(0);
}

bool TableRenderer::key(WPARAM key) noexcept {
    if (key == VK_LEFT || key == VK_RIGHT) {
        scrollX(key == VK_LEFT ? -100.0f : 100.0f);
        return true;
    }
    if (rows_.empty()) return false;
    const auto page = static_cast<size_t>(std::max(1.0f, (body_.bottom - body_.top) / rowHeight_));
    const auto before = selected_ == noRow ? 0 : selected_;
    switch (key) {
    case VK_DOWN: selected_ = selected_ == noRow ? 0 : std::min(before + 1, rows_.size() - 1); break;
    case VK_UP: selected_ = before ? before - 1 : 0; break;
    case VK_PRIOR: selected_ = before > page ? before - page : 0; break;
    case VK_NEXT: selected_ = std::min(before + page, rows_.size() - 1); break;
    case VK_HOME: selected_ = 0; break;
    case VK_END: selected_ = rows_.size() - 1; break;
    default: return false;
    }
    ensureSelection();
    return true;
}

std::wstring TableRenderer::childPath(const PreviewDocument& doc) const {
    const auto index = sourceIndex(selected_);
    if (doc.kind != PreviewKind::Folder || index >= entries_.size()) return {};
    const auto name = entryName(index);
    if (name.empty() || name == L"." || name == L".." || name.find_first_of(L"\\/:") != name.npos) return {};
    std::wstring path;
    path.reserve(doc.sourcePath.size() + 1 + name.size());
    path = doc.sourcePath;
    if (!path.ends_with(L'\\')) path += L'\\';
    path.append(name);
    return path;
}
} // namespace fp::ui
