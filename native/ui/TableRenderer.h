#pragma once
#include "TopOverlay.h"
#include "../core/Phase3Models.h"

namespace fp::ui {
class TableRenderer {
public:
    enum class Sort { Original, Ascending, Descending };
    struct Position {
        std::wstring name;
        float vertical, horizontal;
        std::optional<size_t> column;
        Sort sort = Sort::Original;
    };
    void load(const PreviewDocument& doc);
    void updateFolderSummary(bool zh, const OverviewDocument& data);
    auto scrollState() const noexcept { return std::array{scroll_, scrollX_, railScroll_}; }
    size_t selection() const noexcept { return selected_; }
    void loadOverview(const PreviewDocument& doc, OverviewDocument data);
    void loadSqlite(const PreviewDocument& doc, SqlitePreview data, size_t selected, bool selectable);
    void loadWorkbook(const PreviewDocument& doc, std::vector<OfficeSheet> sheets, size_t selected = 0);
    bool hasSheets() const noexcept { return !sheets_.empty(); }
    void selectSheet(const PreviewDocument& doc, size_t selected);
    std::optional<size_t> railHit(D2D1_POINT_2F point) const noexcept;
    std::optional<size_t> railStep(int direction) const noexcept;
    bool railWheel(D2D1_POINT_2F point, float delta) noexcept;
    void reset() noexcept { *this = {}; }
    void arrange(D2D1_RECT_F viewport);
    std::wstring_view summary() const noexcept { return summary_; }
    std::optional<size_t> headerHit(D2D1_POINT_2F point) const noexcept;
    bool setPointer(D2D1_POINT_2F point) noexcept;
    bool sortHeader(D2D1_POINT_2F point);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc) const;
    void scroll(float dip) noexcept;
    void scrollX(float dip) noexcept;
    bool key(WPARAM key) noexcept;
    bool select(D2D1_POINT_2F point) noexcept;
    std::wstring childPath(const PreviewDocument& doc) const;
    Position position() const;
    void restore(const Position& position);
private:
    struct OverviewInfo {
        uint64_t size;
        int64_t modifiedUnixMs;
        bool directory;
    };
    std::wstring_view entryName(size_t index) const noexcept;
    void formatOverviewRow(size_t index) const;
    void measure(bool overview);
    void sortBy(size_t column, Sort next);
    size_t sourceIndex(size_t visible) const noexcept {
        return order_.empty() || visible >= order_.size() ? visible : order_[visible];
    }
    void scrollRail(float delta) noexcept;
    void ensureSelection() noexcept;
    float maxScroll() const noexcept;
    float maxScrollX() const noexcept;
    static constexpr float rowHeight_ = 29;
    std::vector<std::wstring> headers_;
    // Overview size/date labels are populated on first measurement, paint or sort.
    mutable std::vector<std::vector<std::wstring>> rows_;
    std::vector<OverviewInfo> entries_;
    bool overviewZh_ = false;
    std::vector<float> widths_;
    std::vector<size_t> order_;
    Sort sort_ = Sort::Original;
    std::optional<size_t> sortColumn_, hotHeader_;
    D2D1_POINT_2F pointer_{-1, -1};
    float columnExtra_ = 0;
    std::wstring summary_;
    size_t selected_ = static_cast<size_t>(-1);
    float scroll_ = 0, scrollX_ = 0, totalWidth_ = 0;
    std::vector<std::wstring> choices_;
    std::vector<OfficeSheet> sheets_;
    std::wstring railTitle_;
    size_t choice_ = 0;
    bool choicesSelectable_ = true, railArranged_ = false;
    float railScroll_ = 0;
    D2D1_RECT_F header_{}, body_{}, rail_{}, railHeading_{};
};
} // namespace fp::ui
