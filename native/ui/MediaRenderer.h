#pragma once
#include "ChromeLayout.h"
#include "RichSupport.h"
#include <mfplay.h>

namespace fp::ui {
struct PosterProbe;
class MediaRenderer {
public:
    explicit MediaRenderer(const DesignTokens& tokens) noexcept : tokens_(tokens) {}
    ~MediaRenderer() { reset(); }
    void reset(bool keepCover = false) noexcept;
    bool expire() noexcept { return cover_.expire(); }
    bool reuse(const WorkerRequest& request, PreviewDocument& doc) noexcept;
    void probe(const WorkerRequest& request) noexcept;
    bool pollPoster(PreviewDocument& doc) noexcept;
    bool probing() const noexcept { return !!probe_; }
    size_t cachedBytes() const noexcept { return cover_.header().dataBytes; }
    float controlsTop() const noexcept { return transport_.bounds.top - 24; }
    void accept(WorkerPayload& payload, PreviewDocument& doc, const WorkerRequest& request);
    void arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F viewport);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc, bool reducedMotion);
    bool toggle(HWND parent, const PreviewDocument& doc);
    void mute() noexcept;
    void volume(int direction) noexcept;
    bool setVolumeAt(D2D1_POINT_2F point, bool dragging = false) noexcept;
    bool hitVolume(D2D1_POINT_2F point) const noexcept { return contains(transport_.volume, point); }
    void cycleSpeed() noexcept;
    bool seek(D2D1_POINT_2F point, bool dragging = false) noexcept;
    std::optional<uint64_t> seekFrameTimestamp() noexcept;
    std::optional<uint64_t> stepTimestamp(int direction) noexcept;
    bool acceptStep(uint64_t requestedMs, WorkerFrame&& frame) noexcept;
    std::optional<uint64_t> copyTimestamp() const noexcept;
    bool copyFrame(HWND owner) const noexcept;
    bool copyFrame(HWND owner, const WorkerFrame& frame) const noexcept;
    // Returns a new tooltip timestamp, not a decode request. Use clearHover on leave.
    std::optional<uint64_t> hoverTimestamp(D2D1_POINT_2F point) noexcept;
    bool hoverActive() const noexcept { return hoverTime_.has_value(); }
    bool clearHover() noexcept;
    bool tick(bool& layout) noexcept;
    bool playingSurface() const noexcept { return surface_ && !stepFrame_.header().width; }
    bool playerActive() const noexcept { return player_ != nullptr; }
    bool runtimeUsed() const noexcept { return runtimeUsed_; }
    static void retireRuntime() noexcept;
    RasterView& view() noexcept { return raster_; }
    D2D1_RECT_F content() const noexcept { return content_; }
private:
    const DesignTokens& tokens_;
    struct TransportKey {
        LayoutBox box;
        float dpi, margin, rowHeight;
        bool video;
        bool operator==(const TransportKey&) const = default;
    };
    struct Transport {
        D2D1_RECT_F bounds{}, elapsed{}, timeline{}, duration{}, speed{}, play{}, mute{}, volume{};
        D2D1_RECT_F previous{}, next{}, copy{};
    };
    LayoutCache<TransportKey, Transport> transportLayout_;
    Transport transport_{};
    class Events;
    enum class FrameMotion { Backward, Forward, Seek };
    struct StepRequest { uint64_t ms, from100ns; FrameMotion motion; };
    bool start(HWND parent, const PreviewDocument& doc);
    void setPosition(uint64_t position, uint64_t fraction100ns = 0) noexcept;
    uint64_t currentTicks() const noexcept;
    uint64_t clampTimestamp(uint64_t ms) const noexcept;
    bool setSpeed(size_t index) noexcept;
    void setVolume(float value) noexcept;
    void stop() noexcept;
    void syncVideo(D2DContext& gfx);
    void drawHover(D2DContext& gfx, const ThemePalette& p);
    static LRESULT CALLBACK videoWindow(HWND, UINT, WPARAM, LPARAM);
    void syncCover(PreviewDocument& doc) noexcept;
    std::shared_ptr<PosterProbe> probe_;
    FrameCache cover_;
    std::unique_ptr<uint32_t[]> poster_;
    SharedBitmapHeader posterSize_{};
    RasterView raster_;
    WorkerFrame stepFrame_;
    LocalInput input_;
    HMODULE mfplay_ = nullptr;
    HWND surface_ = nullptr;
    ComPtr<IMFPMediaPlayer> player_;
    ComPtr<IMFPMediaPlayerCallback> events_;
    uint64_t duration_ = 0, position_ = 0;
    uint64_t frameStep100ns_ = 333333;
    std::optional<uint64_t> queuedSeek_, hoverTime_;
    std::optional<StepRequest> stepRequest_;
    bool apartment_ = false, requested_ = false, coverFailed_ = false, playing_ = false,
         playbackFailed_ = false, muted_ = false, ended_ = false, videoReady_ = false, runtimeUsed_ = false,
         video_ = false, speedPending_ = false;
    float volume_ = .8f;
    size_t speed_ = 1;
    D2D1_RECT_F content_{}, videoBounds_{}, playBar_{};
};
} // namespace fp::ui
