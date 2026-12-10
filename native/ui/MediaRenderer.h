#pragma once
#include "RichSupport.h"
#include <mfplay.h>

namespace fp::ui {
class MediaRenderer {
public:
    ~MediaRenderer() { reset(); }
    void reset(bool keepCover = false) noexcept;
    bool expire() noexcept { return cover_.expire(); }
    bool reuse(const WorkerRequest& request, PreviewDocument& doc) noexcept;
    void accept(WorkerPayload& payload, PreviewDocument& doc, const WorkerRequest& request);
    void arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F viewport);
    void draw(D2DContext& gfx, const ThemePalette& palette, const PreviewDocument& doc);
    bool toggle(HWND parent, const PreviewDocument& doc);
    void mute() noexcept;
    void volume(int direction) noexcept;
    bool seek(D2D1_POINT_2F point) noexcept;
    bool tick() noexcept;
    bool playingSurface() const noexcept { return surface_ != nullptr; }
    bool playerActive() const noexcept { return player_ != nullptr; }
    bool runtimeUsed() const noexcept { return runtimeUsed_; }
    static void retireRuntime() noexcept;
    RasterView& view() noexcept { return raster_; }
    D2D1_RECT_F content() const noexcept { return content_; }
private:
    class Events;
    bool start(HWND parent, const PreviewDocument& doc);
    void setPosition(uint64_t position) noexcept;
    void stop() noexcept;
    void syncVideo(D2DContext& gfx);
    static LRESULT CALLBACK videoWindow(HWND, UINT, WPARAM, LPARAM);
    void syncCover(PreviewDocument& doc) noexcept;
    FrameCache cover_;
    RasterView raster_;
    LocalInput input_;
    HMODULE mfplay_ = nullptr;
    HWND surface_ = nullptr;
    ComPtr<IMFPMediaPlayer> player_;
    ComPtr<IMFPMediaPlayerCallback> events_;
    uint64_t duration_ = 0, position_ = 0;
    std::optional<uint64_t> queuedSeek_;
    bool apartment_ = false, requested_ = false, coverFailed_ = false, playing_ = false,
         playbackFailed_ = false, muted_ = false, ended_ = false, videoReady_ = false, runtimeUsed_ = false;
    float volume_ = .8f;
    D2D1_RECT_F content_{}, videoBounds_{}, footer_{}, playBar_{}, clock_{}, audioCard_{};
};
} // namespace fp::ui
