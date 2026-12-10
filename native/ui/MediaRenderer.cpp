#include "MediaRenderer.h"
#include "../core/YogaLayout.h"
#include "UiInput.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <utility>

namespace fp::ui {
namespace {
constexpr wchar_t videoClass[] = L"FlashPeek.Native.Playback";
constexpr GUID timeFormat{}; // MFP_POSITIONTYPE_100NS (GUID_NULL).
constexpr uint64_t ticksPerMs = 10000;
constexpr std::array speeds{.5f, 1.0f, 1.25f, 1.5f, 2.0f};
constexpr std::array speedLabels{L"0.5×", L"1×", L"1.25×", L"1.5×", L"2×"};
constexpr size_t normalSpeed = 1;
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
    video_ = doc.kind == PreviewKind::Video;
    if (!duration_) duration_ = doc.mediaDurationMs;
    const auto& m = tokens_.metrics;
    const float width = boxWidth(r);
    const D2D1_RECT_F body{r.left, std::min(r.bottom, std::max(r.top, m.topBarHeight)), r.right, r.bottom};
    content_ = body;
    footer_ = playBar_ = clock_ = {};
    audio_ = nullptr;
    auto controls = body;
    float margin = m.pillBottomMargin;
    const float mediaHeight = m.pillHeight + m.mediaTimelineHeight;
    if (!video_ && width >= 180 && boxHeight(body) >= mediaHeight + 36) {
        const AudioKey key{LayoutBox(body), gfx.dpi(), m.cardPadding, tokens_.spacing.sm, mediaHeight};
        audio_ = &audioLayout_.get(key, [&] {
            const float w = std::min(392.0f, width - 24.0f);
            const float h = std::min(boxHeight(body) - 8, key.controlsHeight + 52 + 2 * key.padding + key.gap);
            const float gap = std::min({key.gap, w * .08f, (h - key.controlsHeight) * .2f});
            const float pad = std::min({key.padding, w * .14f, (h - key.controlsHeight) * .25f});
            FlexTree tree(key.dpi);
            const auto root = tree.root().column().justifyContent(YGJustifyCenter).alignItems(YGAlignCenter);
            const auto card = root.child().column().width(w).height(h).padding(pad).gap(gap);
            const auto headline = card.child().row().flexGrow(1).minHeight(0).gap(gap).alignItems(YGAlignCenter);
            const float cover = std::min(52.0f, h - key.controlsHeight - 2 * pad - gap);
            const auto art = headline.child().width(cover).height(cover);
            const auto meta = headline.child().column().flexGrow(1).minWidth(0).height(cover);
            const auto name = meta.child().flexGrow(1);
            const auto detail = meta.child().flexGrow(1);
            const auto transport = card.child().height(key.controlsHeight);
            tree.compute(width, boxHeight(body));
            const auto at = [&](NodeId node) {
                const auto b = tree.rect(node);
                return D2D1_RECT_F{b.left + body.left, b.top + body.top, b.right + body.left, b.bottom + body.top};
            };
            return AudioLayout{at(card.id()), at(art.id()), at(name.id()), at(detail.id()), at(transport.id())};
        });
        controls = audio_->transport;
        margin = 0;
    }
    const float pillWidth = audio_ ? boxWidth(controls) : std::min(width - 20, video_ ? 480.0f : 388.0f);
    if (pillWidth >= 125 && boxHeight(controls) + gfx.pixelDip() >= mediaHeight + margin) {
        const float controlsHeight = audio_ ? boxHeight(controls) : mediaHeight;
        const float timeBottom = std::min(m.mediaTimelineHeight + 6, controlsHeight * .5f);
        const float inner = pillWidth - 2 * std::min(m.pillPadX, pillWidth * .25f);
        const float speedWidth = std::clamp(inner * .19f, 35.0f, 58.0f);
        const size_t count = video_ ? 8u : 5u;
        const float cell = std::clamp((inner - speedWidth) / static_cast<float>(count - 1), 8.0f, 42.0f);
        std::array<float, maxPillButtons> widths{};
        widths.fill(cell);
        widths[count - 1] = speedWidth;
        const PillKey key{LayoutBox(controls), gfx.dpi(), pillWidth, controlsHeight, margin, m.pillPadX,
            m.pillGap, timeBottom + 2, tokens_.spacing.xs, widths, count};
        const auto& layout = pillLayout_.get(key, [&] { return arrangePill(controls, key); });
        footer_ = layout.bounds;
        if (hasRect(footer_)) {
            const float pad = std::min(m.pillPadX, boxWidth(footer_) * .25f);
            const float left = footer_.left + pad, right = footer_.right - pad;
            const float clockWidth = std::min(118.0f, (right - left) * .49f);
            playBar_ = {left + 2, footer_.top + 4, right - clockWidth - 6, footer_.top + timeBottom};
            clock_ = {right - clockWidth, playBar_.top, right, playBar_.bottom};
        }
        const bool pause = playing_ || requested_;
        size_t index = 0;
        const auto button = [&](Action action, const wchar_t* label, const wchar_t* glyph, const wchar_t* en,
                                const wchar_t* zh, bool active = false) {
            const auto rect = layout.buttons[index++];
            if (boxWidth(rect) >= 4) buttons.add({action, rect, label, doc.zh ? zh : en, glyph, true, active});
        };
        if (video_)
            button(Action::MediaPrevFrame, L"‹", L"\uE892", L"Previous frame (,)", L"上一帧 (,)");
        button(Action::MediaPlay, pause ? L"Pause" : L"Play", pause ? L"\uE769" : L"\uE768",
               L"Play or pause (Space)", L"播放或暂停 (空格)", pause);
        if (video_)
            button(Action::MediaNextFrame, L"›", L"\uE893", L"Next frame (.)", L"下一帧 (.)");
        button(Action::MediaMute, L"Mute", muted_ ? L"\uE74F" : L"\uE767",
               L"Toggle mute", L"切换静音", muted_);
        button(Action::MediaVolumeDown, L"−", L"\uE992", L"Volume down", L"调低音量");
        button(Action::MediaVolumeUp, L"+", L"\uE995", L"Volume up", L"调高音量");
        if (video_)
            button(Action::MediaCopy, L"Copy", L"\uE8C8", L"Copy frame (Ctrl+C)", L"复制当前帧 (Ctrl+C)");
        button(Action::MediaSpeed, speedLabels[speed_], nullptr, L"Playback speed", L"播放速度",
               speed_ != normalSpeed);
    }
    if (video_ && hasRect(footer_))
        content_.bottom = std::max(content_.top, footer_.top - tokens_.spacing.lg);
    videoBounds_ = content_;
    if (surface_) syncVideo(gfx);
}
void MediaRenderer::draw(D2DContext& gfx, const ThemePalette& p, const PreviewDocument& doc) {
    const auto size = gfx.size();
    if (video_) {
        gfx.fill({content_.left, 0, content_.right, size.height}, p.mediaMatte);
        const bool stepped = stepFrame_.header().width != 0;
        const auto& frame = stepped ? stepFrame_.header() : cover_.frame;
        const auto* data = stepped ? stepFrame_.pixels().data() : cover_.pixels();
        if ((!videoReady_ || stepped) && data && hasRect(content_))
            raster_.draw(gfx, data, frame.width, frame.height, content_);
        if (!videoReady_ && !data && hasRect(content_)) {
            const auto text = coverFailed_ ? (doc.zh ? L"未能提取封面 · 可尝试播放" : L"No cover available · Try Play") :
                (doc.zh ? L"正在加载封面…" : L"Loading cover…");
            drawLabel(gfx, UiFont::Heading, text, content_, p.secondaryForeground, true);
        }
    } else if (audio_ && hasRect(audio_->card)) {
        gfx.fill({0, 0, size.width, size.height}, p.mediaMatte);
        gfx.floatingPill(audio_->card, tokens_.metrics.cardRadius, p.rail, p.pillEdge,
                         tokens_.elevation.audioCardShadowAlpha);
        const auto art = audio_->art;
        if (boxWidth(art) >= 20 && boxHeight(art) >= 20) {
            gfx.rounded(art, tokens_.radius.xl, &p.pill, &p.pillEdge);
            const float center = (art.top + art.bottom) * .5f;
            drawIconLabel(gfx, L"\uE8D6", L"♪", art, p.accent);
            if (boxWidth(art) >= 46 && boxHeight(art) >= 46) {
                constexpr std::array wave{3.0f, 6.0f, 10.0f, 7.0f, 13.0f, 5.0f, 3.0f};
                float x = art.left + 8;
                for (const float h : wave) {
                    gfx.rounded({x, center + 16 - h * .5f, x + 3, center + 16 + h * .5f}, 1.5f, &p.accent);
                    x += 5.5f;
                }
            }
        }
        drawLabel(gfx, UiFont::Heading, doc.displayName, audio_->title, p.foreground);
        std::wstring label = doc.extension;
        for (auto& letter : label)
            if (letter >= L'a' && letter <= L'z') letter = static_cast<wchar_t>(letter - L'a' + L'A');
        if (label.empty()) label = doc.zh ? L"音频" : L"Audio";
        if (duration_) label += L"  ·  " + timeLabel(duration_);
        drawLabel(gfx, UiFont::Meta, label, audio_->meta, p.secondaryForeground);
    }
    if (!hasRect(footer_)) return;
    gfx.floatingPill(footer_, std::min(tokens_.radius.pill, boxHeight(footer_) * .5f), p.pill, p.pillEdge,
                     tokens_.elevation.pillShadowAlpha);
    const float y = (playBar_.top + playBar_.bottom) / 2;
    gfx.rounded({playBar_.left, y - 1.5f, playBar_.right, y + 1.5f}, 1.5f, &p.codeBorder);
    const double progress = duration_ ? std::clamp(static_cast<double>(position_) / static_cast<double>(duration_), 0.0, 1.0) : 0.0;
    const float end = playBar_.left + (playBar_.right - playBar_.left) * static_cast<float>(progress);
    if (end > playBar_.left) gfx.rounded({playBar_.left, y - 1.5f, end, y + 1.5f}, 1.5f, &p.accent);
    if (duration_) gfx.rounded({end - 4, y - 4, end + 4, y + 4}, 4, &p.accent);
    const auto label = playbackFailed_ ? (doc.zh ? L"无法播放" : L"Playback unavailable") :
        timeLabel(position_) + L" / " + (duration_ ? timeLabel(duration_) : L"—");
    drawLabel(gfx, UiFont::Meta, label, clock_, playbackFailed_ ? p.warningFg : p.secondaryForeground, true);
    drawHover(gfx, p);
}

void MediaRenderer::drawHover(D2DContext& gfx, const ThemePalette& p) {
    if (!hoverTime_ || !duration_) return;
    const float progress = static_cast<float>(static_cast<double>(*hoverTime_) / static_cast<double>(duration_));
    const float marker = playBar_.left + std::clamp(progress, 0.0f, 1.0f) * (playBar_.right - playBar_.left);
    const float tipCenter = std::clamp(marker, footer_.left + 38, footer_.right - 38);
    const D2D1_RECT_F tip{tipCenter - 36, footer_.top - 21, tipCenter + 36, footer_.top + 1};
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
    volume_ = std::clamp(volume_ + static_cast<float>(direction) * .1f, 0.0f, 1.0f);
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
    if (!video_ || stepFrame_.header().width || (!videoReady_ && !queuedSeek_ && !position_)) return {};
    return clampTimestamp(currentTicks() / ticksPerMs);
}

bool MediaRenderer::copyFrame(HWND owner) const noexcept {
    if (!video_) return false;
    if (stepFrame_.header().width) return copyFrame(owner, stepFrame_);
    return !videoReady_ && !queuedSeek_ && !position_ &&
        copyBgraDib(owner, cover_.pixels(), cover_.frame.width, cover_.frame.height);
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

bool MediaRenderer::seek(D2D1_POINT_2F point) noexcept {
    if (!hasRect(playBar_) || !contains(playBar_, point)) return false;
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
