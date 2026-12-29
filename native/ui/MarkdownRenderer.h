#pragma once
#include "ChromeLayout.h"
#include "TopOverlay.h"
#include <limits>
#include <unordered_map>

namespace fp::ui {
class MarkdownRenderer {
public:
    explicit MarkdownRenderer(const DesignTokens& tokens) noexcept : tokens_(tokens) {}
    struct Position { float scroll, zoom, railScroll; bool outline; };
    Position position() const noexcept { return {scroll_, zoom_, outlineScroll_, outline_}; }
    void restore(Position prior) noexcept {
        scroll_ = prior.scroll; zoom_ = prior.zoom; outlineScroll_ = prior.railScroll; outline_ = prior.outline;
    }
    MarkdownRenderer(const MarkdownRenderer&) = delete;
    MarkdownRenderer& operator=(const MarkdownRenderer&) = delete;
    ~MarkdownRenderer();
    void load(const PreviewDocument& doc, bool preserve = false);
    void load(MarkdownDocument model, bool partial, bool preserve = false, bool literal = false);
    void adoptPrepared(const PreviewDocument& doc, MarkdownRenderer& prepared);
    bool canReuse(const PreviewDocument& doc) const noexcept;
    const MarkdownDocument& model() const noexcept { return model_; }
    MarkdownDocument takeModel() noexcept { return std::move(model_); }
    size_t hoverTarget(D2D1_POINT_2F point) const noexcept;
    void reset() noexcept;
    void invalidateLayout() noexcept { layoutZoom_ = 0; }
    void invalidateTypography() noexcept { fontsReset(); layoutZoom_ = 0; }
    bool cacheable() const noexcept { return identity_.valid; }
    void idle() noexcept;
    bool expire() noexcept;
    bool reuse(const PreviewDocument& doc) noexcept;
    void arrange(D2DContext& gfx, D2D1_RECT_F viewport);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc,
              D2D1_POINT_2F pointer = {-1, -1});
    void wheel(D2D1_POINT_2F point, float delta, bool horizontal);
    void scroll(float distance) noexcept;
    void scrollTo(bool end) noexcept;
    float page() const noexcept { return article_.bottom - article_.top; }
    void zoom(int direction) noexcept;
    float scale() const noexcept { return zoom_; }
    bool click(D2D1_POINT_2F point, HWND owner = nullptr);
    void toggleOutline();
    bool hasOutline() const noexcept { return !model_.outline.empty(); }
    bool outline() const noexcept { return outline_; }
    std::wstring_view currentHeading() const noexcept;
private:
    friend struct MarkdownTestAccess;
    const DesignTokens& tokens_;
    LayoutCache<RailKey, RailLayout> split_;
    enum Style : uint8_t { Plain, Strong, Emphasis, InlineCode, Link, Badge, Strike };
    struct Span {
        uint32_t start, length;
        Style style;
        bool operator==(const Span&) const = default;
    };
    struct Run { uint32_t start, length; float x, y, width; Style style; };
    struct RichText { std::vector<Span> spans; std::vector<Run> runs; };
    struct Decor {
        RichText prose;
        // Flat cells, with the header first. Only allocated for tables with styled text.
        std::vector<RichText> cells;
        std::vector<uint32_t> lines;
        std::vector<SyntaxSpan> syntax;
        std::vector<D2D1_POINT_2F> nodes;
        std::vector<double> wedges;
        bool diagram = false;
        float graphHeight = 0, graphColumns = 1;
    };
    struct BlockLayout {
        float top = 0, height = 0;
        bool exact = false, rowsDirty = false;
        std::vector<float> rowHeights;
        std::vector<float> widths, rowTops;
        float tableWidth = 0, tableScrollX = 0, tableScrollY = 0, tableView = 0;
        float codeWidth = 0, codeScroll = 0, codeGutter = 0;
    };
    static RichText parseInline(std::wstring& text);
    void remember(const PreviewDocument& doc, bool preserve);
    void fontsReset() noexcept;
    void ensureFonts(D2DContext& gfx);
    void reflow(D2DContext& gfx);
    float measureRich(D2DContext& gfx, std::wstring_view text, RichText& rich, float width, size_t font);
    void paintRich(D2DContext& gfx, const ThemePalette& p, std::wstring_view text, const RichText& rich,
                   D2D1_RECT_F bounds, size_t font, D2D1_COLOR_F foreground);
    float arrangeDiagram(const MarkdownBlock& block, Decor& decor);
    void paintDiagram(D2DContext& gfx, const ThemePalette& p, const MarkdownBlock& block,
                      const Decor& decor, D2D1_RECT_F card, bool zh);
    void paintCode(D2DContext& gfx, const ThemePalette& p, const MarkdownBlock& block, const Decor& decor,
                   const BlockLayout& box, D2D1_RECT_F card, D2D1_POINT_2F pointer, bool zh, size_t index);
    D2D1_RECT_F copyButton(D2D1_RECT_F card) const noexcept;
    D2D1_RECT_F outlineBody() const noexcept;
    D2D1_RECT_F scrollbar() const noexcept;
    void outlineRows();
    void clampOutline() noexcept;
    size_t blockAt(float y) const noexcept;
    size_t headingAt(size_t block) const noexcept;
    float maximum() const noexcept;
    D2D1_RECT_F article_{}, rail_{}, articleTrack_{};
    MarkdownDocument model_;
    std::vector<std::unique_ptr<Decor>> decor_;
    std::vector<BlockLayout> layout_;
    std::vector<bool> folded_;
    std::vector<size_t> outlineRows_;
    std::vector<unsigned> outlineGuides_;
    std::optional<size_t> anchor_;
    float anchorInset_ = 0;
    std::array<HFONT, 16> fonts_{};
    std::array<bool, 16> usedFonts_{};
    std::array<int, 16> lineHeights_{};
    // No glyph tables or hash buckets in the idle tray or worker-side parser.
    struct GlyphMetrics {
        std::array<std::array<int, 95>, 9> ascii{};
        std::array<int, 9> cjk{};
        std::array<std::unordered_map<wchar_t, int>, 9> extra{};
    };
    std::unique_ptr<GlyphMetrics> glyphs_;
    std::wstring path_;
    FileIdentity identity_{};
    ULONGLONG deadline_ = 0, copiedUntil_ = 0;
    size_t copiedBlock_ = std::numeric_limits<size_t>::max();
    float width_ = 0, dpiScale_ = 0, scroll_ = 0, outlineScroll_ = 0, zoom_ = 1, total_ = 0;
    float layoutZoom_ = 0, fontDpi_ = 0, fontZoom_ = 0;
    float measuredTop_ = -1, measuredBottom_ = -1;
    bool rowsDirty_ = false;
    bool outline_ = false, partial_ = false;
};
} // namespace fp::ui
