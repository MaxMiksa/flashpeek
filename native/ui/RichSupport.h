#pragma once
#include "TopOverlay.h"
#include "../worker/WorkerClient.h"
#include <memory>

namespace fp::ui {
bool sameIdentity(const FileIdentity& a, const FileIdentity& b) noexcept;
inline constexpr UINT previewReuseMs = 2500;
SIZE rasterRequestSize(float widthDip, float heightDip, UINT dpi, float zoom = 1.0f) noexcept;

// Pins the inspected local file against replacement while a path-based decoder uses it.
struct LocalInput {
    struct Close { void operator()(void* handle) const noexcept { CloseHandle(handle); } };
    std::unique_ptr<void, Close> pin;
    std::wstring path;
    static LocalInput open(const std::wstring& path, const FileIdentity& identity);
    explicit operator bool() const noexcept { return pin != nullptr; }
};

enum class WorkerMode { Primary, Raw, Font, VideoFrame, VideoCopy };

struct WorkerRequest {
    PreviewKind kind;
    std::wstring path;
    FileIdentity identity;
    uint32_t page = 1;
    uint32_t width = 0, height = 0;
    WorkerMode mode = WorkerMode::Primary;
    uint64_t timestampMs = 0;
};

struct WorkerPayload {
    PreviewKind kind = PreviewKind::None;
    uint32_t page = 0;
    double decodeUs = 0;
    uint64_t audioDurationMs = 0;
    WorkerResult result;
};

// A single validated read-only mapping. The idle deadline
// starts on dismiss, not when the frame was first decoded.
class FrameCache {
public:
    FrameCache() = default;
    FrameCache(const FrameCache&) = delete;
    FrameCache& operator=(const FrameCache&) = delete;
    bool store(WorkerFrame&& frame, const WorkerRequest& key);
    bool reuse(const WorkerRequest& key) noexcept;
    void idle() noexcept;
    bool expire() noexcept;
    void reset() noexcept;
    const void* pixels() const noexcept { return mapped_.pixels().data(); }
    const SharedBitmapHeader& header() const noexcept { return mapped_.header(); }
    const worker_protocol::VideoInfo& video() const noexcept { return mapped_.videoInfo(); }
    SIZE requestSize() const noexcept { return {static_cast<LONG>(width_), static_cast<LONG>(height_)}; }
private:
    WorkerFrame mapped_;
    FileIdentity identity_{};
    std::wstring path_;
    uint32_t page_ = 0, width_ = 0, height_ = 0;
    WorkerMode mode_ = WorkerMode::Primary;
    uint64_t timestampMs_ = 0;
    ULONGLONG deadline_ = 0;
};

inline constexpr UINT richReadyMessage = WM_APP + 23;
// At most one child request in flight, plus the newest pending request.
class RichDecodeQueue {
public:
    void request(WorkerRequest request, HWND target);
    void cancel(HWND successor = nullptr) noexcept;
    std::optional<WorkerPayload> poll();
    HANDLE signal() const noexcept;
private:
    struct Job;
    void launch(WorkerRequest request);
    HWND target_ = nullptr;
    std::shared_ptr<Job> running_;
    std::optional<WorkerRequest> pending_;
};

class RasterView {
public:
    void draw(D2DContext& gfx, const void* data, uint32_t width, uint32_t height,
              D2D1_RECT_F viewport, float radius = 0.0f);
    void zoom(int direction) noexcept;
    void reset() noexcept { *this = {}; }
    void pan(float dx, float dy) noexcept { x_ += dx; y_ += dy; }
    bool canPan() const noexcept { return zoom_ > 1.0f; }
    float scale() const noexcept { return zoom_; }
    void setRequestSize(SIZE size) noexcept { requestSize_ = size; }
    SIZE requestSize() const noexcept { return requestSize_; }
private:
    float zoom_ = 1.0f, x_ = 0, y_ = 0;
    SIZE requestSize_{};
};
} // namespace fp::ui
