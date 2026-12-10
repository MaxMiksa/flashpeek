#include "TableRenderer.h"
#include <algorithm>
#include <cmath>

namespace fp::ui {
namespace {
constexpr auto noRow = static_cast<size_t>(-1);
float textWidth(std::wstring_view text) {
    float width = 0;
    for (const auto ch : text.substr(0, 64)) width += ch >= 0x2e80 ? 13.0f : 7.0f;
    return std::clamp(width + 24, 78.0f, 390.0f);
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
            std::to_wstring(columns) + (zh ? L" 列" : L" columns");
        if (doc.truncated || data.truncated) summary_ += zh ? L" · 仅显示部分内容" : L" · Partial preview";
        measure(false);
    } else {
        loadOverview(doc, doc.kind == PreviewKind::Folder ? scanFolderOverview(doc.sourcePath) :
            scanArchiveOverview(doc.sourcePath));
    }
}

void TableRenderer::loadOverview(const PreviewDocument& doc, OverviewDocument data) {
    reset();
    const bool zh = doc.zh, folder = doc.kind == PreviewKind::Folder;
    entries_ = std::move(data.entries);
    if (folder) std::stable_partition(entries_.begin(), entries_.end(), [](const OverviewEntry& e) {
        return e.isDirectory;
    });
    const wchar_t* lower = data.truncated || data.timedOut ? L"≥ " : L"";
    headers_ = {zh ? L"名称" : L"Name", zh ? L"大小" : L"Size",
        zh ? L"修改日期" : L"Modified"};
    if (!folder) headers_.push_back(zh ? L"加密" : L"Encrypted");
    if (folder) {
        summary_ = lower + std::to_wstring(data.folders) + (zh ? L" 文件夹 · " : L" folders · ") +
            lower + std::to_wstring(data.files) + (zh ? L" 文件 · ≥ " : L" files · ≥ ") +
            humanSize(data.totalBytes, zh);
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
    if (data.truncated || data.timedOut || data.listLimited)
        summary_ += zh ? L" · 部分结果" : L" · Partial";
    if (data.truncated && entries_.empty())
        summary_ += zh ? L" · 无法读取目录清单" : L" · Catalog unavailable";
    rows_.reserve(entries_.size());
    for (const auto& entry : entries_) {
        auto name = entry.name;
        if (entry.isDirectory) name += L"/";
        rows_.push_back({std::move(name), entry.isDirectory ? L"—" : humanSize(entry.size, zh),
            date(entry.modifiedUnixMs)});
        if (!folder) rows_.back().push_back(entry.isEncrypted ? (zh ? L"是" : L"Yes") : L"—");
    }
    measure(true);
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

void TableRenderer::loadSheet(const PreviewDocument& doc, const std::vector<OfficeSheet>& sheets, size_t selected) {
    reset();
    if (selected >= sheets.size()) return;
    choice_ = selected;
    for (const auto& sheet : sheets) choices_.push_back(sheet.name);
    railTitle_ = doc.zh ? L"工作表" : L"Sheets";
    const auto& sheet = sheets[selected];
    rows_ = sheet.rows;
    size_t columns = 0;
    for (const auto& row : rows_) columns = std::max(columns, row.size());
    for (size_t i = 1; i <= columns; ++i) {
        std::wstring label;
        for (size_t n = i; n; n = (n - 1) / 26)
            label.insert(label.begin(), static_cast<wchar_t>(L'A' + (n - 1) % 26));
        headers_.push_back(std::move(label));
    }
    summary_ = sheet.name + (doc.zh ? L" · 只读 · " : L" · Read-only · ") +
        std::to_wstring(rows_.size()) + (doc.zh ? L" 行" : L" rows");
    if (doc.truncated || sheet.truncated) summary_ += doc.zh ? L" · 部分结果" : L" · Partial";
    measure(false);
}

void TableRenderer::measure(bool overview) {
    widths_.resize(headers_.size());
    for (size_t i = 0; i < widths_.size(); ++i) widths_[i] = textWidth(headers_[i]);
    for (auto& row : rows_) {
        for (size_t i = 0; i < row.size(); ++i) {
            std::replace(row[i].begin(), row[i].end(), L'\n', L'↵');
            widths_[i] = std::max(widths_[i], textWidth(row[i]));
        }
    }
    if (overview && !widths_.empty()) widths_[0] = std::max(220.0f, widths_[0]);
    for (const auto width : widths_) totalWidth_ += width;
}

void TableRenderer::arrange(D2D1_RECT_F viewport, float topBarHeight) {
    float x = viewport.left + 12;
    const float r = std::max(x, viewport.right - 12), y = viewport.top + topBarHeight;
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
    summaryRect_ = {x, y, r, y + 30};
    header_ = {x, y + 30, r, y + 30 + rowHeight_};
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
void TableRenderer::scrollX(float dip) noexcept { scrollX_ = std::clamp(scrollX_ + dip, 0.0f, maxScrollX()); }

void TableRenderer::draw(D2DContext& gfx, const ThemePalette& p, const PreviewDocument& doc) const {
    if (choices_.size() > 1) {
        gfx.fill(railHeading_, p.codePanel);
        gfx.fill(rail_, p.noticeSurface);
        drawLabel(gfx, UiFont::Title, railTitle_, {railHeading_.left + 10, railHeading_.top,
            railHeading_.right - 6, railHeading_.bottom}, p.foreground);
        DcClip clip(gfx.dc(), gfx.pixels(rail_));
        size_t i = static_cast<size_t>(railScroll_ / rowHeight_);
        float y = rail_.top + static_cast<float>(i) * rowHeight_ - railScroll_;
        for (; i < choices_.size() && y < rail_.bottom; ++i, y += rowHeight_) {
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
    drawLabel(gfx, UiFont::Meta, summary_, summaryRect_, p.secondaryForeground);
    if (headers_.empty()) {
        drawLabel(gfx, UiFont::Normal, doc.zh ? L"没有可显示的行" : L"No rows to display",
                  {body_.left, body_.top, body_.right, body_.top + 36}, p.mutedForeground, true);
        return;
    }
    const auto drawRow = [&](const auto& row, float top, bool heading, bool selected) {
        float x = body_.left - scrollX_;
        for (size_t i = 0; i < widths_.size() && x < body_.right; ++i) {
            const float right = x + widths_[i];
            if (right > body_.left) {
                if (i < row.size()) drawLabel(gfx, heading || selected ? UiFont::Title : UiFont::Normal,
                    row[i], {x + 10, top, right - 8, top + rowHeight_}, p.foreground);
                gfx.fill({right - gfx.pixelDip(), top, right, top + rowHeight_}, p.border);
            }
            x = right;
        }
    };
    {
        DcClip clip(gfx.dc(), gfx.pixels(header_));
        gfx.fill(header_, p.codePanel);
        drawRow(headers_, header_.top, true, false);
        gfx.fill({header_.left, header_.bottom - gfx.pixelDip(), header_.right, header_.bottom}, p.border);
    }
    {
        DcClip clip(gfx.dc(), gfx.pixels(body_));
        size_t index = static_cast<size_t>(scroll_ / rowHeight_);
        float top = body_.top + static_cast<float>(index) * rowHeight_ - scroll_;
        for (; index < rows_.size() && top < body_.bottom; ++index, top += rowHeight_) {
            const bool selected = selected_ == index;
            if (selected) {
                gfx.fill({body_.left, top, body_.right, top + rowHeight_}, p.selected);
                gfx.fill({body_.left, top, body_.left + 2, top + rowHeight_}, p.ring);
            }
            drawRow(rows_[index], top, false, selected);
            gfx.fill({body_.left, top + rowHeight_ - gfx.pixelDip(), body_.right, top + rowHeight_}, p.border);
        }
    }
    if (maxScrollX() > 0) {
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
    return {selected_ < entries_.size() ? entries_[selected_].name : std::wstring{}, scroll_, scrollX_};
}
void TableRenderer::restore(const Position& position) noexcept {
    const auto entry = std::find_if(entries_.begin(), entries_.end(),
        [&](const OverviewEntry& row) { return row.name == position.name; });
    selected_ = entry == entries_.end() ? noRow : static_cast<size_t>(entry - entries_.begin());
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
    if (doc.kind != PreviewKind::Folder || selected_ >= entries_.size()) return {};
    const auto& name = entries_[selected_].name;
    if (name.empty() || name == L"." || name == L".." || name.find_first_of(L"\\/:") != name.npos) return {};
    return doc.sourcePath + (doc.sourcePath.ends_with(L'\\') ? L"" : L"\\") + name;
}
} // namespace fp::ui
