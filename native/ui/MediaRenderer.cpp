#include "MediaRenderer.h"
#include "../core/YogaLayout.h"
#include "UiInput.h"
#include <shobjidl.h>
#include <shlobj.h>
#include <thumbcache.h>
#include <propkey.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cmath>
#include <utility>

namespace fp::ui {
namespace {
constexpr wchar_t videoClass[] = L"FlashPeek.Native.Playback";
constexpr GUID timeFormat{}; // MFP_POSITIONTYPE_100NS (GUID_NULL).
constexpr uint64_t ticksPerMs = 10000;
constexpr std::array speeds{.5f, 1.0f, 1.25f, 1.5f, 2.0f};
constexpr std::array speedLabels{L"0.5×", L"1×", L"1.25×", L"1.5×", L"2×"};
constexpr size_t normalSpeed = 1;

// Shell startup and cache I/O can block. Only wait for the ID on a miss;
// a late callback owns its inputs and never touches the renderer or window.
using ProbeHandle = std::unique_ptr<void, LocalInput::Close>;
std::atomic_flag probingPoster{};
struct PosterProbe {
    WorkerRequest key;
    ProbeHandle hit{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    ProbeHandle finished{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic_bool abandoned = false;
    SharedBitmapHeader size{};
    worker_protocol::VideoInfo info{};
    std::unique_ptr<uint32_t[]> pixels;

    void read() {
        const auto input = LocalInput::open(key.path, key.identity);
        if (!input) return;
        ComPtr<IShellItem2> item;
        ComPtr<IThumbnailCache> cache;
        const auto pidl = ILCreateFromPathW(input.path.c_str());
        if (!pidl) return;
        const auto created = SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&item));
        ILFree(pidl);
        if (FAILED(created) ||
            FAILED(CoCreateInstance(__uuidof(LocalThumbnailCache), nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&cache)))) return;
        WTS_THUMBNAILID id{};
        WTS_CACHEFLAGS flags{};
        constexpr UINT edge = 1024;
        if (FAILED(cache->GetThumbnail(item.Get(), edge, WTS_INCACHEONLY, nullptr, &flags, &id)) ||
            !(flags & WTS_CACHED) || (flags & WTS_LOWQUALITY) || abandoned.load()) return;
        SetEvent(hit.get());
        ComPtr<ISharedBitmap> bitmap;
        HBITMAP handle{};
        BITMAP bm{};
        WTS_ALPHATYPE format{};
        if (FAILED(cache->GetThumbnailByID(id, edge, &bitmap, nullptr)) || !bitmap ||
            FAILED(bitmap->GetFormat(&format)) ||
            FAILED(bitmap->GetSharedBitmap(&handle)) || !handle ||
            GetObjectW(handle, sizeof(bm), &bm) != sizeof(bm) ||
            bm.bmWidth < 160 || bm.bmHeight < 160 || bm.bmWidth > 2048 || bm.bmHeight > 2048 ||
            std::max(bm.bmWidth, bm.bmHeight) < 768 || bm.bmBitsPixel != 32) return;

        // A poster has no reliable media timing or source dimensions.
        // Require the file properties so the timeline works before Play.
        ULONGLONG duration{};
        ULONG width{}, height{};
        if (FAILED(item->GetUInt64(PKEY_Media_Duration, &duration)) || duration < ticksPerMs ||
            FAILED(item->GetUInt32(PKEY_Video_FrameWidth, &width)) || !width ||
            FAILED(item->GetUInt32(PKEY_Video_FrameHeight, &height)) || !height ||
            abandoned.load()) return;
        info = {duration / ticksPerMs, width, height};
        size.width = static_cast<uint32_t>(bm.bmWidth);
        size.height = static_cast<uint32_t>(bm.bmHeight);
        BITMAPINFO dib{};
        dib.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        dib.bmiHeader.biWidth = bm.bmWidth;
        dib.bmiHeader.biHeight = -bm.bmHeight;
        dib.bmiHeader.biPlanes = 1;
        dib.bmiHeader.biBitCount = 32;
        auto data = std::make_unique_for_overwrite<uint32_t[]>(size.width * size.height);
        HDC dc = CreateCompatibleDC(nullptr);
        if (!dc) return;
        const auto rows = GetDIBits(dc, handle, 0, size.height, data.get(), &dib, DIB_RGB_COLORS);
        DeleteDC(dc);
        if (rows != bm.bmHeight) return;
        // Ignore borders when checking for blank/corrupt thumbnails.
        unsigned varied = 0, visible = 0;
        const auto first = data[(size.height / 8) * size.width + size.width / 8];
        for (auto y = size.height / 8; y < size.height * 7 / 8; y += size.height / 32)
            for (auto x = size.width / 8; x < size.width * 7 / 8; x += size.width / 32) {
                const auto pixel = data[y * size.width + x];
                if (format == WTSAT_ARGB && !(pixel >> 24)) continue;
                ++visible;
                if ((pixel ^ first) & 0x00f8f8f8u) ++varied;
            }
        if (visible < 512 || varied < 8 || abandoned.load()) return;
        for (uint32_t i = 0; i < size.width * size.height; ++i) data[i] |= 0xff000000u;
        if (LocalInput::open(key.path, key.identity)) pixels = std::move(data);
    }
};

void CALLBACK probePoster(PTP_CALLBACK_INSTANCE, void* context) noexcept {
    std::unique_ptr<std::shared_ptr<PosterProbe>> owner(static_cast<std::shared_ptr<PosterProbe>*>(context));
    auto& probe = **owner;
    const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        try { probe.read(); } catch (...) {}
    }
    probingPoster.clear();
    SetEvent(probe.finished.get());
    if (SUCCEEDED(hr)) CoUninitialize();
}

std::shared_ptr<PosterProbe> cachedPoster(const WorkerRequest& key) {
    auto probe = std::make_shared<PosterProbe>();
    probe->key = key;
    ProbeHandle timer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_MODIFY_STATE | SYNCHRONIZE)};
    LARGE_INTEGER delay{};
    delay.QuadPart = -26000; // 2.6 ms without changing the system timer resolution.
    if (!timer || !probe->hit || !probe->finished ||
        !SetWaitableTimer(timer.get(), &delay, 0, nullptr, nullptr, FALSE)) return {};
    auto context = std::make_unique<std::shared_ptr<PosterProbe>>(probe);
    if (probingPoster.test_and_set()) return {};
    auto* task = context.release();
    if (!TrySubmitThreadpoolCallback(probePoster, task, nullptr)) {
        probingPoster.clear();
        delete task;
        return {};
    }
    HANDLE waits[]{probe->hit.get(), probe->finished.get(), timer.get()};
    if (WaitForMultipleObjects(3, waits, FALSE, INFINITE) == WAIT_OBJECT_0 &&
        WaitForSingleObject(probe->finished.get(), 60) == WAIT_OBJECT_0 && probe->pixels) return probe;
    probe->abandoned = true;
    return {};
}
uint64_t ticks(const PROPVARIANT& v) noexcept {
    if (v.vt == VT_I8 && v.hVal.QuadPart > 0) return static_cast<uint64_t>(v.hVal.QuadPart);
    return v.vt == VT_UI8 ? std::min(v.uhVal.QuadPart, static_cast<ULONGLONG>(INT64_MAX)) : 0;
}
std::wstring timeLabel(uint64_t ms) {
    const auto seconds = ms / 1000;
    wchar_t value[40]{};
    swprintf_s(value, L"%llu:%02llu", static_cast<unsigned long long>(seconds / 60),
               static_cast<unsigned long long>(seconds % 60));
    return value;
}
bool hasRect(D2D1_RECT_F r) noexcept { return r.right > r.left && r.bottom > r.top; }
bool hasFrame(const WorkerFrame& frame) noexcept {
    const auto& h = frame.header();
    return h.width && h.height && h.width <= worker_protocol::maxSide && h.height <= worker_protocol::maxSide &&
        h.stride == h.width * 4 && frame.pixels().size() == size_t{h.stride} * h.height;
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
    poster_.reset();
    raster_.reset();
    duration_ = position_ = 0;
    queuedSeek_.reset();
    stepRequest_.reset();
    stepFrame_ = {};
    frameStep100ns_ = 333333;
    clearHover();
    speed_ = normalSpeed;
    video_ = speedPending_ = false;
    coverFailed_ = playbackFailed_ = muted_ = ended_ = false;
    runtimeUsed_ = false;
    volume_ = .8f;
}
void MediaRenderer::syncCover(PreviewDocument& doc) noexcept {
    const auto& info = cover_.video();
    if (info.durationMs && !duration_) duration_ = info.durationMs;
    doc.mediaDurationMs = duration_;
    doc.mediaWidth = info.width;
    doc.mediaHeight = info.height;
    doc.mediaHasVideo = true;
    coverFailed_ = false;
}
bool MediaRenderer::reuse(const WorkerRequest& request, PreviewDocument& doc) noexcept {
    if (cover_.reuse(request)) {
        syncCover(doc);
        return true;
    }
    if (request.kind != PreviewKind::Video || request.mode != WorkerMode::Primary ||
        request.timestampMs || !request.identity.valid) return false;
    try {
        const auto probe = cachedPoster(request);
        if (!probe) return false;
        cover_.reset();
        poster_ = std::move(probe->pixels);
        posterSize_ = probe->size;
        doc.mediaDurationMs = duration_ = probe->info.durationMs;
        doc.mediaWidth = probe->info.width;
        doc.mediaHeight = probe->info.height;
        doc.mediaHasVideo = true;
        return true;
    } catch (...) { return false; }
}
void MediaRenderer::accept(WorkerPayload& payload, PreviewDocument& doc, const WorkerRequest& request) {
    if (doc.kind == PreviewKind::Audio) {
        if (payload.audioDurationMs && !duration_) duration_ = payload.audioDurationMs;
        doc.mediaDurationMs = duration_;
        doc.mediaHasAudio = true;
        return;
    }
    coverFailed_ = !payload.result || !cover_.store(std::move(payload.result.frame), request);
    if (!coverFailed_) syncCover(doc);
}

void MediaRenderer::arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc, D2D1_RECT_F r) {
    video_ = doc.kind == PreviewKind::Video;
    if (!duration_) duration_ = doc.mediaDurationMs;
    content_ = r;
    const float width = boxWidth(r), height = boxHeight(r);
    const float margin = std::min(tokens_.spacing.xl, width * .09f);
    const float bottom = std::min(tokens_.spacing.lg, height * .1f);
    const float timelineHeight = tokens_.metrics.mediaTimelineHeight;
    const auto body = D2D1_RECT_F{r.left, r.top, r.right, r.bottom - bottom};
    const TransportKey key{LayoutBox(body), gfx.dpi(), margin, timelineHeight, video_};
    transport_ = transportLayout_.get(key, [&] {
        if (width < 180.0f || boxHeight(body) < timelineHeight + 49.0f) return Transport{};
        constexpr float timingGap = 6, controlsHeight = 42, frameGap = 3, playSize = 38;
        const float inner = width - 2 * margin;
        const float timingHeight = timelineHeight + timingGap;
        const float top = boxHeight(body) - (timingHeight + controlsHeight);
        const LayoutPixels pixels(key.dpi);
        const auto timing = pixels.at({}, margin, top);
        const auto controls = pixels.at({}, margin, top + timingHeight);
        const float timeWidth = std::min(46.0f, inner * .19f);
        const float trackWidth = inner - (2 * timeWidth + 2 * timingGap);
        const float frameWidth = std::clamp((inner - 174.0f) * .26f, 18.0f, 29.0f);
        const float middleWidth = video_ ? frameWidth + frameGap + playSize + frameGap + frameWidth : playSize;
        const float side = (inner - middleWidth) * .5f;
        constexpr float sideHeight = 28;
        const float sideTop = (controlsHeight - sideHeight) * .5f;
        const auto left = pixels.at(controls, 0, sideTop);
        const auto middle = pixels.at(controls, side, (controlsHeight - playSize) * .5f);
        const auto right = pixels.at(controls, side + middleWidth, sideTop);
        // Only a viewport below the normal window minimum can run out of
        // space for all three minimum widths. Give mute and volume priority.
        constexpr float copyMin = 16, muteMin = 18, volumeMin = 12;
        const float copyIdeal = side < copyMin + muteMin + volumeMin
            ? std::min(frameWidth, std::max(0.0f, side - muteMin - volumeMin)) : frameWidth;
        std::array<StripItem, 3> trailing{{
            {copyIdeal, std::min(copyIdeal, copyMin)}, {28, muteMin}, {std::min(96.0f, inner * .2f), volumeMin}}};
        const float copyLeft = fitStrip(std::span{trailing}.subspan(video_ ? 0 : 1), side);
        const float muteLeft = copyLeft + trailing[0].width;
        const auto at = [&](LayoutPixels::Origin row, float x, float y, float w, float h) {
            const auto b = pixels.rect(pixels.at(row, x, y), w, h);
            return D2D1_RECT_F{b.left + body.left, b.top + body.top, b.right + body.left, b.bottom + body.top};
        };
        const auto button = [&](LayoutPixels::Origin row, float rowHeight, float x, float w, float h) {
            return at(row, x, (rowHeight - h) * .5f, w, h);
        };
        const auto row1 = at({}, margin, top, inner, timingHeight);
        const auto row2 = at({}, margin, top + timingHeight, inner, controlsHeight);
        return Transport{{row1.left, row1.top, row2.right, row2.bottom},
            at(timing, 0, timingGap * .5f, timeWidth, timelineHeight),
            at(timing, timeWidth + timingGap, timingGap * .5f, trackWidth, timelineHeight),
            at(timing, timeWidth + timingGap + trackWidth + timingGap, timingGap * .5f, timeWidth, timelineHeight),
            button(left, sideHeight, 0, std::clamp(side, 28.0f, 45.0f), sideHeight),
            button(middle, playSize, video_ ? frameWidth + frameGap : 0, playSize, playSize),
            button(right, sideHeight, muteLeft, trailing[1].width, sideHeight),
            button(right, sideHeight, muteLeft + trailing[1].width, trailing[2].width, 26),
            video_ ? button(middle, playSize, 0, frameWidth, sideHeight) : D2D1_RECT_F{},
            video_ ? button(middle, playSize, frameWidth + frameGap + playSize + frameGap, frameWidth, sideHeight)
                   : D2D1_RECT_F{},
            video_ ? button(right, sideHeight, copyLeft, trailing[0].width, sideHeight) : D2D1_RECT_F{}};
    });
    const auto& t = transport_;
    playBar_ = t.timeline;
    if (hasRect(t.bounds)) {
        playBar_.left += 5;
        playBar_.right -= 5;
        const auto button = [&](Action action, D2D1_RECT_F rect, const wchar_t* label, const wchar_t* glyph,
                                const wchar_t* en, const wchar_t* zh, bool active = false) {
            if (boxWidth(rect) >= 4) buttons.add({action, rect, label, doc.zh ? zh : en, glyph, true, active});
        };
        const bool pause = playing_ || requested_;
        button(Action::MediaSpeed, t.speed, speedLabels[speed_], nullptr, L"Playback speed", L"播放速度");
        button(Action::MediaPrevFrame, t.previous, L"‹", L"\uE892", L"Previous frame (,)", L"上一帧 (,)");
        button(Action::MediaPlay, t.play, L"", nullptr,
               pause ? L"Pause (Space)" : L"Play (Space)", pause ? L"暂停 (空格)" : L"播放 (空格)", pause);
        button(Action::MediaNextFrame, t.next, L"›", L"\uE893", L"Next frame (.)", L"下一帧 (.)");
        button(Action::MediaCopy, t.copy, L"Copy", L"\uE8C8", L"Copy frame (Ctrl+C)", L"复制当前帧 (Ctrl+C)");
        const bool silent = muted_ || volume_ == 0;
        button(Action::MediaMute, t.mute, L"♪", silent ? L"\uE74F" : L"\uE767",
               muted_ ? L"Unmute" : L"Mute", muted_ ? L"取消静音" : L"静音");
        content_.bottom = std::max(content_.top, t.bounds.top - (video_ ? 22.0f : 0.0f));
    }
    videoBounds_ = content_;
    if (surface_) syncVideo(gfx);
}

void MediaRenderer::draw(D2DContext& gfx, const ThemePalette& p, const PreviewDocument& doc, bool reducedMotion) {
    const auto& t = transport_;
    if (video_) {
        gfx.fill(content_, p.mediaMatte);
        const bool stepped = stepFrame_.header().width != 0;
        const auto& frame = stepped ? stepFrame_.header() : poster_ ? posterSize_ : cover_.header();
        const void* data = stepped ? stepFrame_.pixels().data() : poster_ ? poster_.get() : cover_.pixels();
        if ((!videoReady_ || stepped) && data && hasRect(content_))
            raster_.draw(gfx, data, frame.width, frame.height, content_);
        if (!videoReady_ && !data && hasRect(content_)) {
            const auto text = coverFailed_ ? (doc.zh ? L"未能提取封面 · 可尝试播放" : L"No cover available · Try Play") :
                (doc.zh ? L"正在加载封面…" : L"Loading cover…");
            drawLabel(gfx, UiFont::Heading, text, content_, p.secondaryForeground, true);
        }
    } else {
        const float margin = std::min(tokens_.spacing.xl, boxWidth(content_) * .1f);
        const float left = content_.left + margin, right = content_.right - margin;
        const float width = right - left, height = boxHeight(content_);
        const float center = (left + right) * .5f;
        const float waveHeight = std::clamp(height - 62.0f, 0.0f, 100.0f);
        const float stackTop = content_.top + std::max(0.0f, (height - waveHeight - 58.0f) * .45f);
        const float middle = stackTop + waveHeight * .5f;
        constexpr std::array profile{1.0f, .69f, .43f, .19f, .12f, .28f, .31f, .64f, .48f, .28f,
                                     .12f, .16f, .10f, .08f, .06f};
        const float stride = std::min(12.0f, width / 30.0f);
        const float half = std::min(2.3f, stride * .22f);
        if (waveHeight >= 12.0f && stride > 0.0f) {
            for (int bar = -14; bar <= 14; ++bar) {
                const auto index = static_cast<size_t>(std::abs(bar));
                const float gain = playing_ && !reducedMotion ?
                    .91f + .08f * std::sin(static_cast<float>(position_ % 4000) * .006283f +
                                          static_cast<float>(index) * .47f) : 1.0f;
                const float h = std::max(2.0f, waveHeight * profile[index] * gain);
                const float x = center + static_cast<float>(bar) * stride;
                const auto& ink = index <= 4 ? p.accent : p.mutedForeground;
                gfx.rounded({x - half, middle - h * .5f, x + half, middle + h * .5f}, half, &ink);
            }
        }
        const float titleTop = stackTop + waveHeight + (waveHeight > 0 ? 9.0f : 0.0f);
        drawLabel(gfx, UiFont::Heading, doc.displayName, {left, titleTop, right, titleTop + 28}, p.foreground, true);
        std::wstring label = doc.extension;
        for (auto& letter : label)
            if (letter >= L'a' && letter <= L'z') letter = static_cast<wchar_t>(letter - L'a' + L'A');
        if (label.empty()) label = doc.zh ? L"音频" : L"Audio";
        if (duration_) label += L" · " + timeLabel(duration_);
        drawLabel(gfx, UiFont::Normal, label, {left, titleTop + 30, right, titleTop + 51}, p.mutedForeground, true);
    }
    if (!hasRect(t.bounds)) return;
    const auto slider = [&](D2D1_RECT_F track, float value, bool thumb) {
        if (!hasRect(track)) return;
        const float y = (track.top + track.bottom) * .5f;
        const float x = track.left + boxWidth(track) * value;
        gfx.rounded({track.left, y - 1.5f, track.right, y + 1.5f}, 1.5f, &p.mutedForeground);
        gfx.rounded({track.left, y - 1.5f, x, y + 1.5f}, 1.5f, &p.accent);
        if (thumb) gfx.rounded({x - 5, y - 5, x + 5, y + 5}, 5, &p.accent);
    };
    const auto progress = duration_ ? std::clamp(static_cast<double>(position_) / static_cast<double>(duration_), 0.0, 1.0) : 0;
    slider(playBar_, static_cast<float>(progress), duration_ != 0);
    auto volume = t.volume;
    volume.left += 5;
    volume.right -= 5;
    slider(volume, muted_ ? 0.0f : volume_, true);
    drawLabel(gfx, UiFont::Meta, timeLabel(position_), t.elapsed, p.secondaryForeground, true);
    drawLabel(gfx, UiFont::Meta, duration_ ? timeLabel(duration_) : L"—", t.duration, p.secondaryForeground, true);
    if (playbackFailed_) {
        const D2D1_RECT_F warning{t.bounds.left, t.bounds.top - 22, t.bounds.right, t.bounds.top};
        drawLabel(gfx, UiFont::Normal, doc.zh ? L"无法播放" : L"Playback unavailable", warning, p.warningFg, true);
    }
    drawHover(gfx, p);
}

void MediaRenderer::drawHover(D2DContext& gfx, const ThemePalette& p) {
    if (!hoverTime_ || !duration_) return;
    const float progress = static_cast<float>(static_cast<double>(*hoverTime_) / static_cast<double>(duration_));
    const float marker = playBar_.left + std::clamp(progress, 0.0f, 1.0f) * (playBar_.right - playBar_.left);
    const float tipCenter = std::clamp(marker, transport_.bounds.left + 38, transport_.bounds.right - 38);
    const D2D1_RECT_F tip{tipCenter - 36, transport_.bounds.top - 21, tipCenter + 36, transport_.bounds.top + 1};
    // The hint stays outside the MFPlay child, so hover never resizes the video.
    gfx.rounded(tip, 9, &p.noticeSurface, &p.pillEdge);
    gfx.rounded({marker - 1, playBar_.top + 3, marker + 1, playBar_.bottom - 3}, 1, &p.accent);
    drawLabel(gfx, UiFont::Meta, timeLabel(*hoverTime_), tip, p.foreground, true);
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
    speedPending_ = speed_ != normalSpeed;
    return true;
}
bool MediaRenderer::toggle(HWND parent, const PreviewDocument& doc) {
    stepRequest_.reset();
    playbackFailed_ = false;
    if (!player_) {
        if (stepFrame_.header().width) queuedSeek_ = position_;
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
    if (stepFrame_.header().width) {
        const auto& timing = stepFrame_.videoFrameInfo();
        setPosition(timing.timestampMs, timing.timestamp100ns % ticksPerMs);
        if (FAILED(player_->Play())) playbackFailed_ = true;
        else {
            stepFrame_ = {};
            queuedSeek_.reset();
            ended_ = false;
        }
        return true;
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
    setVolume(volume_ + static_cast<float>(direction) * .1f);
}
bool MediaRenderer::setVolumeAt(D2D1_POINT_2F point, bool dragging) noexcept {
    const auto bounds = transport_.volume;
    const float width = boxWidth(bounds) - 10;
    if (width <= 0 || (!dragging && !hitVolume(point))) return false;
    setVolume((point.x - bounds.left - 5) / width);
    return true;
}
void MediaRenderer::setVolume(float value) noexcept {
    volume_ = std::clamp(value, 0.0f, 1.0f);
    muted_ = false;
    if (player_) { player_->SetVolume(volume_); player_->SetMute(FALSE); }
}

bool MediaRenderer::setSpeed(size_t index) noexcept {
    if (player_ && !requested_ && FAILED(player_->SetRate(speeds[index]))) return false;
    speed_ = index;
    speedPending_ = player_ && requested_;
    return true;
}

void MediaRenderer::cycleSpeed() noexcept {
    for (size_t n = 1; n < speeds.size(); ++n)
        if (setSpeed((speed_ + n) % speeds.size())) return;
}

uint64_t MediaRenderer::clampTimestamp(uint64_t ms) const noexcept {
    constexpr auto maxMs = worker_protocol::maxVideoTimestampMs;
    return std::min(ms, duration_ ? std::min(maxMs, duration_ - 1) : maxMs);
}

uint64_t MediaRenderer::currentTicks() const noexcept {
    if (stepFrame_.header().width) return stepFrame_.videoFrameInfo().timestamp100ns;
    if (player_ && !requested_ && !queuedSeek_) {
        PROPVARIANT value{};
        const bool valid = SUCCEEDED(player_->GetPosition(timeFormat, &value)) &&
            (value.vt == VT_I8 || value.vt == VT_UI8);
        const auto current = ticks(value);
        PropVariantClear(&value);
        if (valid) return current;
    }
    return std::min(position_, worker_protocol::maxVideoTimestampMs) * ticksPerMs;
}

std::optional<uint64_t> MediaRenderer::stepTimestamp(int direction) noexcept {
    if (!video_ || !direction || stepRequest_) return {};
    const auto current = currentTicks();
    if (direction < 0 && !current) return {};
    const auto ms = direction > 0 ? current / ticksPerMs + 1 :
        (current > frameStep100ns_ ? current - frameStep100ns_ : 0) / ticksPerMs;
    const auto target = clampTimestamp(ms);
    if (direction > 0 && target <= current / ticksPerMs) return {};
    if (requested_) stop();
    else if (player_ && playing_ && FAILED(player_->Pause())) return {};
    queuedSeek_.reset();
    stepRequest_ = StepRequest{target, current, direction > 0 ? FrameMotion::Forward : FrameMotion::Backward};
    return target;
}

bool MediaRenderer::acceptStep(uint64_t requestedMs, WorkerFrame&& frame) noexcept {
    if (!stepRequest_ || stepRequest_->ms != requestedMs) return false;
    const auto request = *stepRequest_;
    stepRequest_.reset();
    if (!hasFrame(frame)) return false;
    const auto& info = frame.videoFrameInfo();
    if (info.video.durationMs) duration_ = info.video.durationMs;
    frameStep100ns_ = std::max<uint64_t>(info.frameStep100ns, 1);
    // The worker reads forward from a seek point. Never display a later frame
    // for a backward step when a variable-rate source misses our estimate.
    if (request.motion == FrameMotion::Backward && info.timestamp100ns >= request.from100ns) return false;
    if (request.motion == FrameMotion::Forward && stepFrame_.header().width && info.timestamp100ns <= request.from100ns)
        return true; // An EOF request may return the very frame already displayed.
    position_ = info.timestampMs;
    stepFrame_ = std::move(frame);
    ended_ = false;
    return true;
}

std::optional<uint64_t> MediaRenderer::copyTimestamp() const noexcept {
    if (!video_ || stepFrame_.header().width || (!poster_ && !videoReady_ && !queuedSeek_ && !position_)) return {};
    return clampTimestamp(currentTicks() / ticksPerMs);
}

bool MediaRenderer::copyFrame(HWND owner) const noexcept {
    if (!video_) return false;
    if (stepFrame_.header().width) return copyFrame(owner, stepFrame_);
    return !poster_ && !videoReady_ && !queuedSeek_ && !position_ &&
        copyBgraDib(owner, cover_.pixels(), cover_.header().width, cover_.header().height);
}

bool MediaRenderer::copyFrame(HWND owner, const WorkerFrame& frame) const noexcept {
    return video_ && hasFrame(frame) &&
        copyBgraDib(owner, frame.pixels().data(), frame.header().width, frame.header().height);
}

std::optional<uint64_t> MediaRenderer::hoverTimestamp(D2D1_POINT_2F point) noexcept {
    if (!duration_ || !hasRect(playBar_) || !contains(playBar_, point)) {
        clearHover();
        return {};
    }
    const double progress = (point.x - playBar_.left) / (playBar_.right - playBar_.left);
    const auto raw = static_cast<uint64_t>(
        std::clamp(progress, 0.0, 1.0) * static_cast<double>(std::min(duration_, worker_protocol::maxVideoTimestampMs)));
    const auto wanted = clampTimestamp(raw);
    if (hoverTime_ == wanted) return {};
    hoverTime_ = wanted;
    return wanted;
}

bool MediaRenderer::clearHover() noexcept {
    const bool changed = hoverTime_.has_value();
    hoverTime_.reset();
    return changed;
}

bool MediaRenderer::seek(D2D1_POINT_2F point, bool dragging) noexcept {
    if (!hasRect(playBar_) || (!dragging && !contains(transport_.timeline, point))) return false;
    if (!duration_) return true;
    clearHover();
    stepRequest_.reset();
    const double progress = (point.x - playBar_.left) / (playBar_.right - playBar_.left);
    const auto position = clampTimestamp(static_cast<uint64_t>(
        std::clamp(progress, 0.0, 1.0) * static_cast<double>(std::min(duration_, worker_protocol::maxVideoTimestampMs))));
    if (player_ && !requested_) {
        stepFrame_ = {};
        setPosition(position);
    }
    else {
        // Keep the displayed frame stable until the mouse-up seek completes.
        queuedSeek_ = position;
        position_ = position;
    }
    return true;
}

std::optional<uint64_t> MediaRenderer::seekFrameTimestamp() noexcept {
    if (!video_ || player_ || !queuedSeek_ || !duration_) return {};
    const auto target = clampTimestamp(*queuedSeek_);
    stepRequest_ = StepRequest{target, currentTicks(), FrameMotion::Seek};
    return target;
}
void MediaRenderer::setPosition(uint64_t position, uint64_t fraction100ns) noexcept {
    if (!player_) return;
    PROPVARIANT target{};
    target.vt = VT_I8;
    const auto base = std::min(position, worker_protocol::maxVideoTimestampMs) * ticksPerMs;
    target.hVal.QuadPart = static_cast<LONGLONG>(std::min(base + fraction100ns, static_cast<uint64_t>(INT64_MAX)));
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
    const auto oldSpeed = speed_;
    bool seekApplied = false;
    MFP_MEDIAPLAYER_STATE state{};
    if (SUCCEEDED(player_->GetState(&state))) {
        playing_ = state == MFP_MEDIAPLAYER_STATE_PLAYING;
        if (playing_ || state == MFP_MEDIAPLAYER_STATE_PAUSED) {
            requested_ = false;
            videoReady_ = surface_ != nullptr;
            if (speedPending_) {
                speedPending_ = false;
                if (!setSpeed(speed_)) speed_ = normalSpeed;
            }
            if (queuedSeek_) {
                const auto fraction = stepFrame_.header().width ? stepFrame_.videoFrameInfo().timestamp100ns % ticksPerMs : 0;
                setPosition(*queuedSeek_, fraction);
                queuedSeek_.reset();
                stepFrame_ = {};
                seekApplied = true;
            }
        }
    }
    if (events.ended.exchange(false)) {
        ended_ = true;
        playing_ = false;
        requested_ = false;
    }
    PROPVARIANT value{};
    if (!seekApplied && !queuedSeek_ && !stepFrame_.header().width &&
        SUCCEEDED(player_->GetPosition(timeFormat, &value))) position_ = ticks(value) / ticksPerMs;
    PropVariantClear(&value);
    if (SUCCEEDED(player_->GetDuration(timeFormat, &value))) {
        const auto valueMs = ticks(value) / ticksPerMs;
        if (valueMs) duration_ = valueMs;
    }
    PropVariantClear(&value);
    return oldPlaying != playing_ || oldReady != videoReady_ || oldPosition != position_ ||
        oldDuration != duration_ || oldSpeed != speed_ || seekApplied;
}
void MediaRenderer::syncVideo(D2DContext& gfx) {
    if (!videoReady_ || !hasRect(videoBounds_) || stepFrame_.header().width) {
        if (IsWindowVisible(surface_)) ShowWindow(surface_, SW_HIDE);
        return;
    }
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
