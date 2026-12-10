#pragma once
#include "TopOverlay.h"
#include "../core/Phase3Models.h"

namespace fp::ui {
class TableRenderer {
public:
    struct Position { std::wstring name; float vertical, horizontal; };
    void load(const PreviewDocument& doc);
    void loadOverview(const PreviewDocument& doc, OverviewDocument data);
    void loadSqlite(const PreviewDocument& doc, SqlitePreview data, size_t selected, bool selectable);
    void loadSheet(const PreviewDocument& doc, const std::vector<OfficeSheet>& sheets, size_t selected);
    std::optional<size_t> railHit(D2D1_POINT_2F point) const noexcept;
    std::optional<size_t> railStep(int direction) const noexcept;
    bool railWheel(D2D1_POINT_2F point, float delta) noexcept;
    void reset() noexcept { *this = {}; }
    void arrange(D2D1_RECT_F viewport, float topBarHeight);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc) const;
    void scroll(float dip) noexcept;
    void scrollX(float dip) noexcept;
    bool key(WPARAM key) noexcept;
    bool select(D2D1_POINT_2F point) noexcept;
    std::wstring childPath(const PreviewDocument& doc) const;
    Position position() const;
    void restore(const Position& position) noexcept;
private:
    void measure(bool overview);
    void scrollRail(float delta) noexcept;
    void ensureSelection() noexcept;
    float maxScroll() const noexcept;
    float maxScrollX() const noexcept;
    static constexpr float rowHeight_ = 29;
    std::vector<std::wstring> headers_;
    std::vector<std::vector<std::wstring>> rows_;
    std::vector<OverviewEntry> entries_;
    std::vector<float> widths_;
    std::wstring summary_;
    size_t selected_ = static_cast<size_t>(-1);
    float scroll_ = 0, scrollX_ = 0, totalWidth_ = 0;
    std::vector<std::wstring> choices_;
    std::wstring railTitle_;
    size_t choice_ = 0;
    bool choicesSelectable_ = true, railArranged_ = false;
    float railScroll_ = 0;
    D2D1_RECT_F summaryRect_{}, header_{}, body_{}, rail_{}, railHeading_{};
};
} // namespace fp::ui
