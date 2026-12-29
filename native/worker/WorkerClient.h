#pragma once

#include "../core/PreviewModel.h"
#include "../core/PdfPageText.h"

#include <span>
#include <string_view>

namespace fp {

namespace worker_protocol {
inline constexpr std::wstring_view mappingPrefix = L"Local\\FlashPeek.Bitmap.";
inline constexpr uint32_t maxSide = 4096;
inline constexpr uint32_t fontHasCjk = 1u;
inline constexpr uint32_t pdfThumbMaxWidth = 160, pdfThumbMaxHeight = 220;
inline constexpr uint64_t maxVideoTimestampMs = INT64_MAX / 10000;

// The video-only trailer starts at sizeof(SharedBitmapHeader) + dataBytes.
// Use memcpy to read/write it: it need not be naturally aligned.
struct VideoInfo {
    uint64_t durationMs = 0; // Zero if the source does not report a duration.
    uint32_t width = 0;      // Original decoded dimensions, before scaling.
    uint32_t height = 0;
};
static_assert(sizeof(SharedBitmapHeader) == 40 && sizeof(VideoInfo) == 16);
struct VideoFrameInfo {
    VideoInfo video;
    uint64_t timestampMs = 0;      // Floor of exact 100-ns source time.
    uint64_t timestamp100ns = 0;
    uint64_t frameStep100ns = 330000;
    uint32_t frameStepMs = 33;
    uint32_t fpsNumerator = 0, fpsDenominator = 0; // Zero if not reported.
    uint32_t reserved = 0;
};
static_assert(sizeof(VideoFrameInfo) == 56);

constexpr size_t mappingBytes(uint32_t maxWidth, uint32_t maxHeight, bool video) {
    if (!maxWidth || !maxHeight || maxWidth > maxSide || maxHeight > maxSide) return 0;
    return sizeof(SharedBitmapHeader) + size_t{maxWidth} * maxHeight * 4 +
        (video ? sizeof(VideoInfo) : 0);
}
constexpr size_t videoFrameMappingBytes(uint32_t maxWidth, uint32_t maxHeight) {
    const auto base = mappingBytes(maxWidth, maxHeight, false);
    return base ? base + sizeof(VideoFrameInfo) : 0;
}
// Inert listing only. No file content or extraction paths cross this boundary.
struct TarRow {
    uint64_t size;
    uint32_t folder;
    wchar_t name[512];
};
constexpr size_t tarBytes = sizeof(SharedBitmapHeader) + 500 * sizeof(TarRow);
constexpr size_t pdfTextMappingBytes = sizeof(SharedBitmapHeader) + pdfTextMaxUnits * sizeof(wchar_t);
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

    const SharedBitmapHeader& header() const noexcept { return header_; }
    const worker_protocol::VideoInfo& videoInfo() const noexcept { return video_; }
    const worker_protocol::VideoFrameInfo& videoFrameInfo() const { return videoFrame_; }
    std::span<const uint8_t> pixels() const noexcept;
    // For PDF text replies only. Like pixels(), lives as long as the frame.
    std::wstring_view text() const;
    PdfTextStatus pdfTextStatus() const { return textStatus_; }

private:
    friend class WorkerClient;
    const void* view_ = nullptr;
    SharedBitmapHeader header_{};
    worker_protocol::VideoInfo video_{};
    worker_protocol::VideoFrameInfo videoFrame_{};
    PdfTextStatus textStatus_ = PdfTextStatus::Invalid;
    bool textPayload_ = false;
};

enum class WorkerStatus { Ok, InvalidRequest, LaunchFailed, TimedOut, Cancelled, DecodeFailed, InvalidFrame };

struct WorkerResult {
    WorkerStatus status = WorkerStatus::InvalidRequest;
    uint32_t nativeError = 0; // Win32 error, or worker exit code (HRESULT on decode failure).
    WorkerFrame frame;
    explicit operator bool() const { return status == WorkerStatus::Ok; }
};

// Manual-reset event owned by the shared job, borrowed for one synchronous call.
struct WorkerCancellation {
    WorkerCancellation() = default;
    WorkerCancellation(const WorkerCancellation&) = delete;
    WorkerCancellation& operator=(const WorkerCancellation&) = delete;
    ~WorkerCancellation() { if (event) CloseHandle(event); }
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    void cancel() const { if (event) SetEvent(event); }
    bool cancelled() const { return !event || WaitForSingleObject(event, 0) != WAIT_TIMEOUT; }
};

class WorkerClient {
public:
    // Synchronous; call off the UI thread. The timeout covers the child's
    // execution. The worker executable is alongside the calling executable.
    static WorkerResult renderPdfPage(const std::wstring& path, uint32_t page,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs = 4000, HANDLE cancel = nullptr);
    static WorkerResult extractVideoCover(const std::wstring& path,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs = 5000, HANDLE cancel = nullptr);
    // First decodable frame at/after the requested time; falls back to the
    // last frame at EOF. For stepping, calculate the next request from
    // timestamp100ns and frameStep100ns before flooring to milliseconds.
    static WorkerResult requestVideoFrame(const std::wstring& path, uint64_t timestampMs,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs = 5000, HANDLE cancel = nullptr);
    static WorkerResult requestPdfThumbnail(const std::wstring& path, uint32_t page,
        uint32_t maxWidth = worker_protocol::pdfThumbMaxWidth,
        uint32_t maxHeight = worker_protocol::pdfThumbMaxHeight, uint32_t timeoutMs = 4000, HANDLE cancel = nullptr);
    // WorkerStatus describes transport. A successful transport can contain
    // NoText/Unsupported/Invalid/Limit; consult frame.pdfTextStatus().
    static WorkerResult requestPdfPageText(const std::wstring& path, uint32_t page, uint32_t timeoutMs = 3000, HANDLE cancel = nullptr);
    static WorkerResult requestSvg(const std::wstring& path, uint32_t width, uint32_t height);
    static bool listTar(const std::wstring& path, OverviewDocument& listing);
    static WorkerResult requestRawPreview(const std::wstring& path,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs = 4000, HANDLE cancel = nullptr);
    // Test worker_protocol::fontHasCjk in frame.header().reserved for CJK coverage.
    static WorkerResult requestFontSpecimen(const std::wstring& path,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs = 4000, HANDLE cancel = nullptr);

private:
    enum class Mode { Pdf, Video, Raw, Font, VideoFrame, PdfThumb, PdfText, Tar, Svg };
    static WorkerResult run(const std::wstring& path, Mode mode, uint32_t page,
        uint32_t maxWidth, uint32_t maxHeight, uint32_t timeoutMs, HANDLE cancel, uint64_t timestampMs = 0);
};
} // namespace fp
