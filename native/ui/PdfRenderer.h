#pragma once
#include "ChromeLayout.h"
#include "RichSupport.h"
#include <array>
#include <vector>

namespace fp::ui {
class PdfRenderer {
public:
    explicit PdfRenderer(const DesignTokens& tokens) noexcept : tokens_(tokens) {}
    ~PdfRenderer();
    void reset(bool keepFrame = false) noexcept;
    void invalidateTypography() noexcept { textWidthPx_ = 0; }
    size_t cachedBytes() const noexcept { return cache_.header().dataBytes; }
    bool expire() noexcept { return cache_.expire(); }
    bool reuse(const WorkerRequest& request, PreviewDocument& doc) noexcept;
    bool accept(WorkerPayload& payload, PreviewDocument& doc, const WorkerRequest& request);
    uint32_t turn(int direction) const noexcept;
    void requested(uint32_t page) noexcept;
    uint32_t page() const noexcept { return pending_ ? requested_ : page_; }
    uint32_t pageCount() const noexcept { return pages_; }
    uint32_t jumpPage(std::wstring_view input) const noexcept;

    void toggleThumbs() noexcept;
    bool thumbs() const noexcept { return thumbsOpen_ && pages_ != 0; }
    D2D1_RECT_F thumbViewport() const noexcept;
    bool scrollThumbs(float dip) noexcept;
    uint32_t thumbPage(D2D1_POINT_2F point) const noexcept;
    bool seekThumbs(D2D1_POINT_2F point) noexcept; // Click/drag on the scrollbar track.
    bool setPointer(D2D1_POINT_2F point) noexcept; // Invalidate when a rail hover changes.

    void setSearchOpen(bool open) noexcept;
    bool searchOpen() const noexcept { return searchOpen_; }
    void search(std::wstring_view query);
    void stepSearch(int direction) noexcept;
    std::wstring searchCount(bool zh) const;
    D2D1_RECT_F textViewport() const noexcept { return searchOpen_ ? textViewport_ : D2D1_RECT_F{}; }
    bool scrollText(float dip) noexcept;
    bool beginTextSelection(D2DContext& gfx, D2D1_POINT_2F point);
    bool extendTextSelection(D2DContext& gfx, D2D1_POINT_2F point);
    bool selectAllText() noexcept;
    // Explicit selection only. Invalidated by subsequent UI changes.
    std::wstring_view copyText() const noexcept;
    // Standalone Ctrl+C: try the cache first, then request and poll once if needed.
    std::wstring_view copyCurrentPageData() const noexcept;
    bool requestText() noexcept;
    bool textPending() const noexcept;

    // UI-thread timer: accepts a completed result, then schedules the next visible request.
    bool poll();
    bool hasPendingWork() const noexcept;
    void arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F viewport);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc);
    RasterView& view() noexcept { return raster_; }
    D2D1_RECT_F content() const noexcept { return content_; }
private:
    const DesignTokens& tokens_;
    LayoutCache<RailKey, RailLayout> split_;
    LayoutCache<PillKey, PillLayout> pillLayout_;
    enum class Work { None, Thumbnail, Text };
    struct Task {
        Work kind = Work::None;
        uint32_t page = 0;
        uint64_t document = 0, text = 0;
    };
    struct Job;
    struct Thumb {
        uint32_t page = 0;
        uint64_t used = 0;
        WorkerResult result;
    };
    struct PageRange {
        uint32_t first = 0, last = 0;
        bool includes(uint32_t n) const noexcept { return first && n >= first && n <= last; }
    };
    struct TextLine { uint32_t begin, end; };
    static constexpr size_t thumbCapacity = 24;

    void sync(PreviewDocument& doc) noexcept;
    void bind(const FileIdentity& identity) noexcept;
    void clearPageText(bool release) noexcept;
    Task nextTask() const noexcept;
    bool apply(const Task& task, WorkerResult result);
    Thumb* findThumb(uint32_t page) noexcept;
    const Thumb* findThumb(uint32_t page) const noexcept;
    PageRange visibleThumbs(bool bounded = false) const noexcept;
    double maxThumbScroll() const noexcept;
    D2D1_RECT_F thumbCard(uint32_t page) const noexcept;
    void drawThumbs(D2DContext& gfx, const ThemePalette& palette);
    void refreshMatches();
    void layoutText(D2DContext& gfx);
    void drawPageText(D2DContext& gfx, const ThemePalette& palette, bool zh);
    uint32_t textOffset(D2DContext& gfx, D2D1_POINT_2F point) const noexcept;
    float maxTextScroll() const noexcept;

    FrameCache cache_;
    uint32_t page_ = 0, pages_ = 0, requested_ = 0;
    bool pending_ = false, failed_ = false;
    RasterView raster_;
    D2D1_RECT_F content_{}, pill_{};
    std::array<float, 2> dividers_{};
    std::wstring jumpLabel_;

    std::shared_ptr<Job> running_;
    FileIdentity sourceIdentity_{};
    std::wstring sourcePath_;
    uint64_t documentVersion_ = 0, textVersion_ = 0;

    std::array<Thumb, thumbCapacity> thumbnails_{};
    uint64_t thumbClock_ = 0;
    bool thumbsOpen_ = false, revealThumb_ = false;
    double thumbScroll_ = 0;
    D2D1_RECT_F rail_{}, thumbViewport_{}, thumbTrack_{};
    D2D1_POINT_2F pointer_{-1, -1};

    bool searchOpen_ = false, textWanted_ = false, textAttempted_ = false, revealMatch_ = false;
    PdfTextStatus textStatus_ = PdfTextStatus::Invalid;
    std::wstring pageText_, query_;
    std::vector<uint32_t> matches_;
    std::vector<TextLine> lines_;
    size_t activeMatch_ = 0;
    uint32_t selectionAnchor_ = 0, selectionEnd_ = 0;
    D2D1_RECT_F textPanel_{}, textViewport_{};
    float textScroll_ = 0, textDpiDip_ = 0;
    int textWidthPx_ = 0;
};
} // namespace fp::ui
