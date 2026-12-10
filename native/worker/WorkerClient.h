#pragma once

#include "../core/PreviewModel.h"

#include <span>
#include <string_view>

namespace fp {

namespace worker_protocol {
inline constexpr std::wstring_view mappingPrefix = L"Local\\FlashPeek.Bitmap.";
inline constexpr uint32_t maxSide = 4096;
inline constexpr uint32_t fontHasCjk = 1u;

// The video-only trailer starts at sizeof(SharedBitmapHeader) + dataBytes.
// Use memcpy to read/write it: it need not be naturally aligned.
struct VideoInfo {
    uint64_t durationMs = 0; // Zero if the source does not report a duration.
    uint32_t width = 0;      // Original decoded dimensions, before scaling.
    uint32_t height = 0;
};
static_assert(sizeof(SharedBitmapHeader) == 40 && sizeof(VideoInfo) == 16);

constexpr size_t mappingBytes(uint32_t maxWidth, uint32_t maxHeight, bool video) {
    if (!maxWidth || !maxHeight || maxWidth > maxSide || maxHeight > maxSide) return 0;
    return sizeof(SharedBitmapHeader) + size_t{maxWidth} * maxHeight * 4 +
        (video ? sizeof(VideoInfo) : 0);
}
} // namespace worker_protocol

class WorkerClient;

// Owns the read-only mapped view, not a second copy of the pixel buffer.
// Pixels are top-down, opaque BGRA8; the span is valid while the frame owns it.
class WorkerFrame {
public:
    WorkerFrame() = default;
    ~WorkerFrame();
    WorkerFrame(WorkerFrame&& other) noexcept;
    WorkerFrame& operator=(WorkerFrame&& other) noexcept;
    WorkerFrame(const WorkerFrame&) = delete;
    WorkerFrame& operator=(const WorkerFrame&) = delete;

    const SharedBitmapHeader& header() const { return header_; }
    const worker_protocol::VideoInfo& videoInfo() const { return video_; }
    std::span<const uint8_t> pixels() const;

private:
    friend class WorkerClient;
    const void* view_ = nullptr;
    SharedBitmapHeader header_{};
    worker_protocol::VideoInfo video_{};
};

enum class WorkerStatus { Ok, InvalidRequest, LaunchFailed, TimedOut, DecodeFailed, InvalidFrame };

struct WorkerResult {
    WorkerStatus status = WorkerStatus::InvalidRequest;
    uint32_t nativeError = 0; // Win32 error, or worker exit code (HRESULT on decode failure).
    WorkerFrame frame;
    explicit operator bool() const { return status == WorkerStatus::Ok; }
};

class WorkerClient {
public:
    // Synchronous; call off the UI thread. The timeout covers the child's
    // execution. The worker executable is alongside the calling executable.
    static WorkerResult renderPdfPage(const std::wstring& path, uint32_t page,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs = 4000);
    static WorkerResult extractVideoCover(const std::wstring& path,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs = 5000);
    static WorkerResult requestRawPreview(const std::wstring& path,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs = 4000);
    // Test worker_protocol::fontHasCjk in frame.header().reserved for CJK coverage.
    static WorkerResult requestFontSpecimen(const std::wstring& path,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs = 4000);

private:
    enum class Mode { Pdf, Video, Raw, Font };
    static WorkerResult run(const std::wstring& path, Mode mode, uint32_t page,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs);
};
} // namespace fp
