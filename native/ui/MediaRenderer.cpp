#include "MediaRenderer.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>

namespace fp::ui {
namespace {
constexpr wchar_t videoClass[] = L"FlashPeek.Native.Playback";
constexpr GUID timeFormat{}; // MFP_POSITIONTYPE_100NS (GUID_NULL).
uint64_t units(const PROPVARIANT& v) noexcept {
    if (v.vt == VT_I8 && v.hVal.QuadPart > 0) return static_cast<uint64_t>(v.hVal.QuadPart) / 10000;
    return v.vt == VT_UI8 ? v.uhVal.QuadPart / 10000 : 0;
}
std::wstring timeLabel(uint64_t ms) {
    const auto seconds = ms / 1000;
    wchar_t value[40]{};
    swprintf_s(value, L"%llu:%02llu", static_cast<unsigned long long>(seconds / 60),
               static_cast<unsigned long long>(seconds % 60));
    return value;
}
} // namespace

class MediaRenderer::Events final : public IMFPMediaPlayerCallback {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IMFPMediaPlayerCallback)) return E_NOINTERFACE;
        *out = static_cast<IMFPMediaPlayerCallback*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --refs_;
        if (!left) delete this;
        return left;
    }
    void STDMETHODCALLTYPE OnMediaPlayerEvent(MFP_EVENT_HEADER* event) override {
        if (!event) return;
        if (FAILED(event->hrEvent) || event->eEventType == MFP_EVENT_TYPE_ERROR) failed.store(true);
        if (event->eEventType == MFP_EVENT_TYPE_PLAYBACK_ENDED) ended.store(true);
    }
    std::atomic_bool failed = false, ended = false;
private:
    std::atomic_ulong refs_{1};
};

void MediaRenderer::stop() noexcept {
    if (player_) player_->Shutdown();
    player_.Reset();
    events_.Reset();
    if (surface_) DestroyWindow(surface_);
    surface_ = nullptr;
    if (mfplay_) FreeLibrary(mfplay_);
    mfplay_ = nullptr;
    if (apartment_) {
        CoFreeUnusedLibrariesEx(0, 0);
        CoUninitialize();
    }
    apartment_ = false;
    input_ = {};
    videoReady_ = playing_ = requested_ = false;
}
void MediaRenderer::retireRuntime() noexcept {
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE) CoFreeUnusedLibrariesEx(0, 0);
    if (SUCCEEDED(apartment)) CoUninitialize();
}
void MediaRenderer::reset(bool keepCover) noexcept {
    stop();
    if (keepCover) cover_.idle();
    else cover_.reset();
    raster_.reset();
    duration_ = position_ = 0;
    queuedSeek_.reset();
    coverFailed_ = playbackFailed_ = muted_ = ended_ = false;
    runtimeUsed_ = false;
    volume_ = .8f;
}
void MediaRenderer::syncCover(PreviewDocument& doc) noexcept {
    const auto& info = cover_.video;
    if (info.durationMs && !duration_) duration_ = info.durationMs;
    doc.mediaDurationMs = duration_;
    doc.mediaWidth = info.width;
    doc.mediaHeight = info.height;
    doc.mediaHasVideo = true;
    coverFailed_ = false;
}
bool MediaRenderer::reuse(const WorkerRequest& request, PreviewDocument& doc) noexcept {
    if (!cover_.reuse(request)) return false;
    syncCover(doc);
    return true;
}
void MediaRenderer::accept(WorkerPayload& payload, PreviewDocument& doc, const WorkerRequest& request) {
    if (doc.kind == PreviewKind::Audio) {
        if (payload.audioDurationMs && !duration_) duration_ = payload.audioDurationMs;
        doc.mediaDurationMs = duration_;
        doc.mediaHasAudio = true;
        return;
    }
    coverFailed_ = !payload.result || !cover_.store(payload.result.frame, request);
    if (!coverFailed_) syncCover(doc);
}

void MediaRenderer::arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F r) {
    const float top = r.bottom - 53, left = r.left + 10, right = r.right - 10;
    footer_ = {r.left, top, r.right, r.bottom};
    content_ = {r.left, r.top, r.right, top};
    playBar_ = {left + 65, top + 3, right - 3, top + 22};
    clock_ = {left + 66, top + 22, std::max(left + 66, right - 112), r.bottom - 3};
    audioCard_ = {left + 14, std::max(r.top + 12, (r.top + top) / 2 - 49), right - 14, (r.top + top) / 2 + 49};
    buttons.add({Action::MediaPlay, {left, top + 10, left + 58, r.bottom - 10},
        playing_ || requested_ ? (doc.zh ? L"暂停" : L"Pause") : (doc.zh ? L"播放" : L"Play"),
        doc.zh ? L"播放或暂停 (空格)" : L"Play or pause (Space)", nullptr, true, playing_});
    buttons.add({Action::MediaMute, {right - 104, top + 23, right - 50, r.bottom - 4},
        muted_ ? (doc.zh ? L"取消静音" : L"Unmute") : (doc.zh ? L"静音" : L"Mute"),
        doc.zh ? L"切换静音" : L"Toggle mute", nullptr, true, muted_});
    buttons.add({Action::MediaVolumeDown, {right - 47, top + 23, right - 25, r.bottom - 4},
        L"−", doc.zh ? L"调低音量" : L"Volume down"});
    buttons.add({Action::MediaVolumeUp, {right - 22, top + 23, right, r.bottom - 4},
        L"+", doc.zh ? L"调高音量" : L"Volume up"});
    if (surface_) {
        videoBounds_ = {content_.left, content_.top + TopOverlay::height, content_.right,
                        std::max(content_.top + TopOverlay::height, content_.bottom)};
        syncVideo(gfx);
    }
}
void MediaRenderer::draw(D2DContext& gfx, const ThemePalette& p, const PreviewDocument& doc) {
    if (doc.kind == PreviewKind::Video) {
        gfx.fill(content_, p.mediaMatte);
        const auto data = cover_.pixels();
        if (!videoReady_ && data)
            raster_.draw(gfx, data, cover_.frame.width, cover_.frame.height, content_);
        if (!videoReady_ && !data) {
            const auto text = coverFailed_ ? (doc.zh ? L"未能提取封面 · 可尝试播放" : L"No cover available · Try Play") :
                (doc.zh ? L"正在加载封面…" : L"Loading cover…");
            drawLabel(gfx, UiFont::Heading, text, content_, p.secondaryForeground, true);
        }
    } else {
        gfx.rounded(audioCard_, 10, &p.noticeSurface, &p.border);
        const auto& r = audioCard_;
        drawLabel(gfx, UiFont::Heading, doc.displayName, {r.left + 12, r.top + 17, r.right - 12, r.top + 49},
                  p.foreground, true);
        const auto label = duration_ ? timeLabel(duration_) : (doc.zh ? L"音频" : L"Audio");
        drawLabel(gfx, UiFont::Meta, label, {r.left + 12, r.top + 53, r.right - 12, r.bottom - 12},
                  p.mutedForeground, true);
    }
    gfx.fill(footer_, p.noticeSurface);
    gfx.fill({footer_.left, footer_.top, footer_.right, footer_.top + gfx.pixelDip()}, p.border);
    const float y = (playBar_.top + playBar_.bottom) / 2;
    gfx.rounded({playBar_.left, y - 2, playBar_.right, y + 2}, 2, &p.border);
    const double progress = duration_ ? std::clamp(static_cast<double>(position_) / static_cast<double>(duration_), 0.0, 1.0) : 0.0;
    const float end = playBar_.left + (playBar_.right - playBar_.left) * static_cast<float>(progress);
    if (end > playBar_.left) gfx.rounded({playBar_.left, y - 2, end, y + 2}, 2, &p.ring);
    const auto label = playbackFailed_ ? (doc.zh ? L"无法播放" : L"Playback unavailable") :
        timeLabel(position_) + L" / " + (duration_ ? timeLabel(duration_) : L"—");
    drawLabel(gfx, UiFont::Meta, label, clock_, playbackFailed_ ? p.warningFg : p.secondaryForeground);
}

bool MediaRenderer::start(HWND parent, const PreviewDocument& doc) {
    input_ = LocalInput::open(doc.sourcePath, doc.identity);
    if (!input_) return false;
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return false;
    apartment_ = SUCCEEDED(apartment);
    mfplay_ = LoadLibraryExW(L"mfplay.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mfplay_) return false;
    runtimeUsed_ = true;
    const auto proc = GetProcAddress(mfplay_, "MFPCreateMediaPlayer");
    if (!proc) return false;
    const auto create = std::bit_cast<decltype(&MFPCreateMediaPlayer)>(proc);
    if (doc.kind == PreviewKind::Video) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = videoWindow;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = videoClass;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        surface_ = CreateWindowExW(0, videoClass, nullptr, WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1,
                                   parent, nullptr, wc.hInstance, this);
        if (!surface_) return false;
    }
    events_.Attach(new Events);
    if (FAILED(create(input_.path.c_str(), TRUE, MFP_OPTION_NONE, events_.Get(), surface_, player_.GetAddressOf())) ||
        !player_) return false;
    player_->SetVolume(volume_);
    player_->SetMute(muted_);
    requested_ = true;
    ended_ = false;
    return true;
}
bool MediaRenderer::toggle(HWND parent, const PreviewDocument& doc) {
    playbackFailed_ = false;
    if (!player_) {
        if (start(parent, doc)) return true;
        stop();
        playbackFailed_ = true;
        return false;
    }
    if (requested_) {
        // Cancel startup without waiting for a decoder to deliver a first frame.
        stop();
        return false;
    }
    if (ended_) {
        setPosition(0);
        ended_ = false;
    }
    if (FAILED(playing_ ? player_->Pause() : player_->Play())) playbackFailed_ = true;
    return true;
}
void MediaRenderer::mute() noexcept {
    muted_ = !muted_;
    if (player_) player_->SetMute(muted_);
}
void MediaRenderer::volume(int direction) noexcept {
    volume_ = std::clamp(volume_ + static_cast<float>(direction) * .1f, 0.0f, 1.0f);
    muted_ = false;
    if (player_) { player_->SetVolume(volume_); player_->SetMute(FALSE); }
}
bool MediaRenderer::seek(D2D1_POINT_2F point) noexcept {
    if (!contains(playBar_, point)) return false;
    if (!duration_) return true;
    const double progress = (point.x - playBar_.left) / (playBar_.right - playBar_.left);
    const auto position = static_cast<uint64_t>(std::clamp(progress, 0.0, 1.0) * static_cast<double>(duration_));
    if (player_ && !requested_) setPosition(position);
    else {
        queuedSeek_ = position;
        position_ = position;
    }
    return true;
}
void MediaRenderer::setPosition(uint64_t position) noexcept {
    if (!player_) return;
    PROPVARIANT target{};
    target.vt = VT_I8;
    constexpr auto maxValue = static_cast<uint64_t>(INT64_MAX / 10000);
    target.hVal.QuadPart = static_cast<LONGLONG>(std::min(position, maxValue) * 10000);
    if (SUCCEEDED(player_->SetPosition(timeFormat, &target))) position_ = position;
}
bool MediaRenderer::tick() noexcept {
    if (!player_) return false;
    auto& events = *static_cast<Events*>(events_.Get());
    if (events.failed.load()) {
        stop();
        playbackFailed_ = true;
        return true;
    }
    const bool oldPlaying = playing_, oldReady = videoReady_;
    const auto oldPosition = position_, oldDuration = duration_;
    MFP_MEDIAPLAYER_STATE state{};
    if (SUCCEEDED(player_->GetState(&state))) {
        playing_ = state == MFP_MEDIAPLAYER_STATE_PLAYING;
        if (playing_ || state == MFP_MEDIAPLAYER_STATE_PAUSED) {
            requested_ = false;
            videoReady_ = surface_ != nullptr;
            if (queuedSeek_) {
                setPosition(*queuedSeek_);
                queuedSeek_.reset();
            }
        }
    }
    if (events.ended.exchange(false)) {
        ended_ = true;
        playing_ = false;
        requested_ = false;
    }
    PROPVARIANT value{};
    if (SUCCEEDED(player_->GetPosition(timeFormat, &value))) position_ = units(value);
    PropVariantClear(&value);
    if (SUCCEEDED(player_->GetDuration(timeFormat, &value))) {
        const auto valueMs = units(value);
        if (valueMs) duration_ = valueMs;
    }
    PropVariantClear(&value);
    return oldPlaying != playing_ || oldReady != videoReady_ || oldPosition != position_ || oldDuration != duration_;
}
void MediaRenderer::syncVideo(D2DContext& gfx) {
    if (!videoReady_) return;
    const auto box = gfx.pixels(videoBounds_);
    RECT old{};
    GetWindowRect(surface_, &old);
    MapWindowPoints(HWND_DESKTOP, GetParent(surface_), reinterpret_cast<POINT*>(&old), 2);
    if (!EqualRect(&old, &box) || !IsWindowVisible(surface_)) {
        SetWindowPos(surface_, nullptr, box.left, box.top, box.right - box.left, box.bottom - box.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (player_) player_->UpdateVideo();
    }
}
LRESULT CALLBACK MediaRenderer::videoWindow(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        const auto create = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(wnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    const auto self = reinterpret_cast<const MediaRenderer*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        BeginPaint(wnd, &ps);
        if (self && self->player_) self->player_->UpdateVideo();
        EndPaint(wnd, &ps);
        return 0;
    }
    if (msg == WM_LBUTTONDOWN) { SetFocus(GetParent(wnd)); return 0; }
    return DefWindowProcW(wnd, msg, wp, lp);
}
} // namespace fp::ui
