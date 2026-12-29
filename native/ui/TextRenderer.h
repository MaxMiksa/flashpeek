#pragma once
#include "../core/DesignTokens.h"
#include "TopOverlay.h"

namespace fp::ui {
class TextRenderer {
public:
    explicit TextRenderer(const DesignTokens& tokens) noexcept : tokens_(tokens) {}
    struct Position { float scroll, zoom; size_t caret; bool editing; };
    void load(const PreviewDocument& doc);
    void reset() noexcept;
    void releaseDevice() noexcept;
    void arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F viewport);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc,
              bool focused);
    bool scroll(float dip, bool smooth) noexcept;
    bool tick() noexcept;
    void scrollTo(bool end) noexcept;
    float page() const noexcept { return viewport_.bottom - viewport_.top; }
    float lineHeight() const noexcept { return lineHeight_; }
    void zoom(int direction) noexcept;
    float scale() const noexcept { return zoom_; }
    Position position() const noexcept { return {scroll_, zoom_, caret_, editing_}; }
    void restore(Position prior, const PreviewDocument& doc) noexcept;

    std::wstring_view editStatus(bool zh) const noexcept;
    bool toggleEdit(const PreviewDocument& doc);
    bool editing() const noexcept { return editing_; }
    bool dirty() const noexcept { return draft_.has_value(); }
    bool hasSelection() const noexcept { return caret_ != anchor_; }
    bool canAutosave(const PreviewDocument& doc) const noexcept;
    void veto() noexcept { vetoed_ = true; }
    void discard(const PreviewDocument& doc);
    void save(PreviewDocument& doc);
    std::wstring_view draft() const noexcept { return draft_ ? std::wstring_view(*draft_) : std::wstring_view{}; }
    void savedSnapshot(SaveOutcome outcome, bool current) noexcept {
        if (outcome == SaveOutcome::Saved && !current) return;
        outcome_ = outcome;
        if (outcome == SaveOutcome::Saved) { draft_.reset(); vetoed_ = false; }
    }
    bool copy(HWND window, const PreviewDocument& doc) const;
    bool copyDraft(HWND window) const;
    bool saveConflict() const noexcept { return outcome_ == SaveOutcome::Conflict; }
    bool paste(HWND window, const PreviewDocument& doc);
    bool insert(const PreviewDocument& doc, std::wstring_view text);
    bool erase(const PreviewDocument& doc, bool backwards);
    void selectAll(const PreviewDocument& doc) noexcept;
    bool moveCaret(D2DContext& gfx, const PreviewDocument& doc, WPARAM key, bool extend, bool ctrl);
    void pointCaret(D2DContext& gfx, const PreviewDocument& doc, D2D1_POINT_2F point, bool extend);
    void revealCaret() noexcept;
    void jumpTo(size_t offset) noexcept {
        caret_ = anchor_ = offset;
        preferredRow_ = static_cast<size_t>(-1);
        reveal_ = true;
    }
    void search(const PreviewDocument& doc, std::wstring_view query);
    void refreshSearch(const PreviewDocument& doc);
    void stepSearch(int direction) noexcept;
    void clearSearch() noexcept;
    size_t matchCount() const noexcept { return matches_.size(); }
    size_t matchPosition() const noexcept { return matches_.empty() ? 0 : activeMatch_ + 1; }
    bool hitText(D2D1_POINT_2F point) const noexcept { return contains(viewport_, point); }

private:
#ifdef FLASHPEEK_LAYOUT_TESTS
    friend struct TextTestAccess;
#endif
    const DesignTokens& tokens_;
    // Offsets in the decoded chunk or bounded edit draft, never file offsets.
    struct Row { uint32_t begin, end, line; };
    std::wstring_view body(const PreviewDocument& doc) const noexcept;
    void indexLines(std::wstring_view value);
    Row logicalRow(size_t index) const noexcept;
    Row visualRow(size_t index) const noexcept { return rows_.empty() ? logicalRow(index) : rows_[index]; }
    size_t rowCount() const noexcept { return rows_.empty() ? lines_.size() : rows_.size(); }
    void reflow(D2DContext& gfx, const PreviewDocument& doc, float width);
    static constexpr size_t maxRowUnits = 514;
    using Advances = std::array<int, maxRowUnits + 1>;
    void positions(D2DContext& gfx, std::wstring_view row, Advances& out) const;
    void revealOffset(size_t offset) noexcept;
    size_t rowAt(size_t offset) const noexcept;
    size_t hitOffset(D2DContext& gfx, const PreviewDocument& doc, size_t row, float x);
    float caretX(D2DContext& gfx, const PreviewDocument& doc, size_t row);
    float maxScroll() const noexcept;
    float textX() const noexcept { return viewport_.left + leftInset_ + gutter_; }
    void invalidateIndex() noexcept;
    bool replace(const PreviewDocument& doc, size_t first, size_t last, std::wstring_view text);

    std::vector<uint32_t> lines_;
    uint32_t units_ = 0;
    size_t dirtyFirst_ = SIZE_MAX, dirtyEnd_ = 0;
    void spliceLines(size_t first, size_t last, std::wstring_view inserted);
    void spliceMatches(size_t first, size_t last, size_t inserted);
    // Only materialized when a logical line splits into multiple visual rows.
    std::vector<Row> rows_;
    bool indexLaidOut_ = false;
    std::wstring query_;
    std::vector<size_t> matches_;
    size_t activeMatch_ = 0;
    std::optional<std::wstring> draft_;
    std::optional<SaveOutcome> outcome_;
    size_t caret_ = 0, anchor_ = 0, preferredRow_ = static_cast<size_t>(-1);
    float desiredX_ = -1.0f, width_ = 0.0f, lineHeight_ = 21.0f, zoom_ = 1.0f;
    float scroll_ = 0.0f, targetScroll_ = 0.0f, gutter_ = 0.0f, leftInset_ = 15.0f;
    bool editing_ = false, vetoed_ = false, reveal_ = false, revealMatch_ = false;
    int textTop_ = 0, tabPx_ = 1, monoPx_ = 0;
    float measuredPixelDip_ = 0;
    D2D1_RECT_F viewport_{}, pagingBar_{}, pagingLabel_{};
    std::wstring pageLabel_;
};
}  // namespace fp::ui
