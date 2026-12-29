#pragma once
#include "DevPreview.h"
#include "DocumentPipeline.h"
#include "ImageRenderer.h"
#include "MarkdownRenderer.h"
#include "MediaRenderer.h"
#include "PdfRenderer.h"
#include "Phase3Views.h"
#include "StatusRenderer.h"
#include "TableRenderer.h"
#include "TextRenderer.h"
#include "../core/SourceWatcher.h"
#include <functional>
#include <future>

namespace fp::ui {
bool openHtmlInBrowser(const std::wstring& path);
LONGLONG qpcNow() noexcept;
double elapsedUs(LONGLONG first, LONGLONG last) noexcept;

enum class OpenResult { Opened, Blocked, Failed };
inline constexpr wchar_t previewClass[] = L"FlashPeek.Native.Preview";
inline constexpr UINT closePreviewMessage = WM_APP + 20;
inline constexpr ULONG_PTR dismissHostData = 0x46504430;

enum class ResidencyMode : DWORD { Smart = 0, Instant = 1, LowMemory = 2 };

struct DocumentJob;
class PreviewWindow {
public:
    explicit PreviewWindow(std::function<void(uint64_t)> ended = {});
    ~PreviewWindow();
    PreviewWindow(const PreviewWindow&) = delete;
    PreviewWindow& operator=(const PreviewWindow&) = delete;

    OpenResult showDocument(const std::wstring& path, bool readOnly, HWND anchor,
                            ExplorerSelectionSnapshot selection = {}, LONGLONG start = 0);
    OpenResult peek(const std::wstring& path, HWND anchor, ExplorerSelectionSnapshot selection);
    bool confirmPeek(HWND anchor, const std::wstring& path);
    void cancelPeek();
    OpenResult showClipboard(HWND anchor, bool readOnly = false, LONGLONG start = 0);
    void onExternalSourceChange(bool available);
    bool hideWindow(bool restoreFocus = true, HostMarker terminal = HostMarker::Closed);
    bool smartWarm() const noexcept { return smartWarm_; }
    bool visible() const noexcept { return opened_; }
    HWND hwnd() const noexcept { return window_; }
    uint64_t generation() const noexcept { return generation_; }
    const StageTimings& timings() const noexcept { return timings_; }
    double commitUs() const noexcept { return commitUs_; }
    double focusUs() const noexcept { return focusUs_; }
    PreviewKind previewKind() const noexcept { return doc_.kind; }
    NoticeKind noticeKind() const noexcept { return doc_.noticeKind; }
    UINT firstFrameBlits() const noexcept { return firstFrameBlits_; }
    bool cacheHit() const noexcept { return lastCacheHit_; }
    bool workerFailed() const noexcept { return workerRasterFailed_; }
    bool waitForContent();
    void syncTheme();
    void enableDevPreview(DevPreviewOptions options);
    void setResidencyMode(ResidencyMode mode) noexcept;
    void prewarmSmart();
    void trimIdle() noexcept;

private:
    enum class Drag { None, Button, Text, Image, Raster, PdfThumb, PdfText, MediaSeek, MediaVolume };
    enum class SourceNotice { None, Changed, Unavailable };
    OpenResult showDocumentImpl(const std::wstring& path, bool readOnly, HWND anchor,
                                ExplorerSelectionSnapshot selection, LONGLONG start, const FileIdentity* reload, bool provisional = false);
    static LRESULT CALLBACK procedure(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK searchProcedure(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT message(UINT, WPARAM, LPARAM);
    void showSearch(bool pageJump = false);
    void closeSearch(bool restoreFocus = true) noexcept;
    void arrangeSearch(float width);
    void updateSearch();
    void stepSearch(int direction);
    void submitPageJump();
    void showToast(std::wstring_view text);
    bool create();
    bool makeDeviceResources(bool minimal = false);
    bool resizeSurface(const RECT& client);
    void retireSurface();
    void releaseDevice() noexcept;
    bool recoverDevice();
    bool renderFrame(UINT bandTop = 0);
    bool presentFrame();
    bool presentFrame(HDC dc, RECT update);
    void arrange();
    void syncTextInput() noexcept;
    void redraw(bool layout = true, bool controlsOnly = false) noexcept;
    void updateHover();
    void closeDoc(PreviewKind keep = PreviewKind::None, HostMarker terminal = HostMarker::Closed);
    void evictIdleCache() noexcept;
    void reclaimIdle() noexcept;
    void activate(HWND expected);
    void toggleFullscreen();
    void action(Action action);
    void navigate(int direction);
    void page(TextChunkAction direction);
    void scroll(float dip);
    void setPointer(LPARAM info, bool nonClient);
    void buttonFocus(Action focus);
    void edited();
    void startAutosave();
    void pollAutosave();
    bool key(WPARAM key, LPARAM detail, bool system);
    bool character(wchar_t c, LPARAM detail);
    bool mockupKey(WPARAM key, LPARAM detail);
    void reloadDevTokens();
    void shellAction(bool locate);
    bool draftVeto();
    bool usesText() const noexcept;
    bool usesTable() const noexcept;
    bool usesMarkdown() const noexcept;
    bool usesMedia() const noexcept;
    void toggleMarkdown();
    void toggleSvg();
    void checkSource();
    void startSourceWatch();
    void reloadSource(bool discardDraft);
    void arrangeSourceNotice();
    void openTableChild();
    void backToFolder();
    void loadPhase3(std::optional<HostProtocolRequest>& host, DocumentJob* prepared);
    struct FolderTotals;
    std::shared_ptr<FolderTotals> folderTotals_;
    void pollFolderTotals();
    void selectCatalog(size_t index);
    void hostReady();
    WorkerRequest openingRichRequest(const PreviewDocument& source, HWND anchor, bool preserveBounds) const;
    void startRich(uint32_t page = 1);
    void startRich(WorkerRequest request);
    void zoomPdf(int direction) noexcept;
    void refreshPdfRaster();
    void queueRich(WorkerRequest request);
    void pollRich();
    void turnPdf(int direction);
    void wakePdfAux();
    void tickPdfAux();
    void copyPdfPage();
    void stepMedia(int direction);
    void copyMedia();
    void queueVideoFrame(WorkerMode mode, uint64_t timestamp);
    void cancelVideoFrame() noexcept;
    RasterView* raster() noexcept;

    static constexpr DWORD style_ = WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MAXIMIZEBOX | WS_CLIPCHILDREN;
    static constexpr DWORD exStyle_ = 0;
    HWND window_ = nullptr, returnFocus_ = nullptr;
    UINT dpi_ = 96;
    RECT normalBounds_{};
    DocumentRequests documents_;
    WordCache wordCache_;
    unsigned prepareDepth_ = 0;
    PreviewDocument doc_;
    ExplorerSelectionSnapshot selection_;
    std::wstring sizeLabel_, windowTitle_;
    std::wstring graphLabel_, hostPath_, linkedSourcePath_;
    StagedInput staged_;
    bool hostReady_ = false, hostLegacyLocate_ = false;
    std::optional<WorkerRequest> richRequest_;
    uint64_t richGeneration_ = 0, richVersion_ = 0;
    DesignTokens tokens_ = defaultDesignTokens();
    const ThemePalette& palette() const noexcept { return dark_ ? tokens_.dark : tokens_.light; }
    std::unique_ptr<DevPreview> dev_;
    bool dark_ = false, reducedMotion_ = false;
    bool smartWarm_ = false;
    bool peeking_ = false;
    bool opened_ = false, opening_ = false, fullscreen_ = false;
    UINT firstFrameBlits_ = 0;
    bool lastCacheHit_ = false;
    bool layoutDirty_ = true, frameDirty_ = true, presentedOnShow_ = false, appearanceSet_ = false;
    bool requestedReadOnly_ = false, suppressReturn_ = false, wicApartment_ = false;
    bool pointerInside_ = false, tipShown_ = false;
    bool markdownSource_ = false, markdownStale_ = false, svgSource_ = false;
    bool windowPinned_ = true;
    ResidencyMode residencyMode_ = ResidencyMode::Smart;
    bool inputEnabled_ = false;
    bool pageJump_ = false;
    bool pdfAuxActive_ = false;
    uint32_t pdfCopyPage_ = 0;
    ULONGLONG reclaimAt_ = 0;
    bool wicRetirePending_ = false;
    std::wstring idleCachePath_;
    DWORD clipboardSequence_ = 0;
    bool keepDraft_ = false, confirmReload_ = false;
    SourceNotice sourceNotice_ = SourceNotice::None;
    bool movingWithinFolder_ = false;
    D2D1_POINT_2F pointer_{-1, -1}, previous_{};
    D2D1_RECT_F viewport_{}, imageBounds_{}, graphBounds_{}, sourceNoticeBounds_{}, sourceNoticeLabel_{};
    Drag drag_ = Drag::None;
    Action hover_ = Action::None, pressed_ = Action::None, focus_ = Action::None;
    wchar_t pendingSurrogate_ = 0;
    int wheelRemainder_ = 0;
    std::wstring zoomLabel_;
    std::wstring toast_;
    uint64_t generation_ = 0, contentVersion_ = 0;
    LONGLONG pendingOpenSince_ = 0;
    double showBlitUs_ = 0, commitUs_ = 0, focusUs_ = 0;
    StageTimings timings_{};
    std::function<void(uint64_t)> ended_;
    D2DContext gfx_;
    HWND searchBox_ = nullptr;
    D2D1_RECT_F searchBounds_{}, searchCountBounds_{};
    Buttons buttons_;
    struct FolderLevel { std::wstring path; TableRenderer::Position position; };
    std::vector<FolderLevel> folderTrail_;
    TopOverlay overlay_;
    TextRenderer text_;
    ImageRenderer image_;
    std::shared_ptr<DocumentJob> refinement_;
    bool detailTried_ = false;
    MarkdownRenderer markdown_;
    TableRenderer table_;
    PdfRenderer pdf_;
    MediaRenderer media_;
    RichDecodeQueue richQueue_;
    SourceWatcher sourceWatcher_;
    struct SaveResult {
        PreviewDocument snapshot;
        SaveOutcome outcome;
        uint64_t revision;
    };
    std::future<SaveResult> saving_;
    uint64_t draftRevision_ = 0;
    bool saveRequested_ = false;
    WorkerMode rasterMode_ = WorkerMode::Primary;
    FrameCache workerRaster_;
    RasterView workerView_;
    bool workerRasterFailed_ = false;
    StatusRenderer status_;
};
}  // namespace fp::ui
