#include "RichSupport.h"
#include <cstring>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <propkey.h>
#include <propsys.h>
#include <shobjidl.h>
#include <thread>
#include <mutex>
#include <utility>

#pragma comment(lib, "shell32.lib")

namespace fp::ui {
SIZE rasterRequestSize(float widthDip, float heightDip, UINT dpi, float zoom) noexcept {
    constexpr float clarity = 1.10f;
    // Quantize to 32 px so minor layout or monitor rounding doesn't invalidate a warm frame.
    const auto pixels = [scale = static_cast<float>(dpi) / 96.0f * clarity * zoom](float dip) {
        constexpr float step = 32.0f;
        return static_cast<LONG>(std::clamp(std::ceil(dip * scale / step) * step, step,
                                            static_cast<float>(worker_protocol::maxSide)));
    };
    return {pixels(widthDip), pixels(heightDip)};
}

bool FrameCache::store(WorkerFrame&& source, const WorkerRequest& key) {
    const auto pixels = source.pixels();
    const auto& h = source.header();
    if (!key.identity.valid || !h.width || !h.height || h.width > key.width || h.height > key.height ||
        h.stride != h.width * 4 || pixels.size() != size_t{h.stride} * h.height ||
        (key.kind == PreviewKind::Pdf && (h.pageIndex != key.page || h.pageCount < key.page))) return false;
    auto path = key.path;
    mapped_ = std::move(source);
    deadline_ = 0;
    path_.swap(path);
    identity_ = key.identity;
    page_ = key.page;
    width_ = key.width;
    height_ = key.height;
    mode_ = key.mode;
    timestampMs_ = key.timestampMs;
    return true;
}
bool FrameCache::reuse(const WorkerRequest& key) noexcept {
    if (expire() || !sameIdentity(identity_, key.identity) ||
        page_ != key.page || (key.kind == PreviewKind::Pdf ? width_ < key.width || height_ < key.height :
                              width_ != key.width || height_ != key.height) ||
        mode_ != key.mode || timestampMs_ != key.timestampMs ||
        CompareStringOrdinal(path_.c_str(), -1, key.path.c_str(), -1, TRUE) != CSTR_EQUAL) return false;
    deadline_ = 0;
    return true;
}
void FrameCache::idle() noexcept { if (pixels()) deadline_ = GetTickCount64() + previewReuseMs; }
bool FrameCache::expire() noexcept {
    if (deadline_ && GetTickCount64() >= deadline_) reset();
    return !pixels();
}
void FrameCache::reset() noexcept {
    mapped_ = {};
    deadline_ = 0;
    std::wstring().swap(path_);
}
bool sameIdentity(const FileIdentity& a, const FileIdentity& b) noexcept {
    return a.valid && b.valid && a.volumeSerial == b.volumeSerial && a.fileIndex == b.fileIndex &&
        a.size == b.size && a.lastWriteTime == b.lastWriteTime;
}

LocalInput LocalInput::open(const std::wstring& path, const FileIdentity& identity) {
    if (!identity.valid || path.size() < 4 || path[1] != L':' || path[2] != L'\\' ||
        path.find_first_of(L":/*?\"<>|", 3) != path.npos || path.find(L'\0') != path.npos) return {};
    const auto extended = L"\\\\?\\" + path;
    const HANDLE raw = CreateFileW(extended.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return {};
    LocalInput input;
    input.pin.reset(raw);
    BY_HANDLE_FILE_INFORMATION info{};
    constexpr DWORD unavailable = FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_REPARSE_POINT |
        FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    if (GetFileType(raw) != FILE_TYPE_DISK || !GetFileInformationByHandle(raw, &info) ||
        (info.dwFileAttributes & unavailable)) return {};
    const auto pair = [](DWORD hi, DWORD lo) { return (static_cast<uint64_t>(hi) << 32) | lo; };
    if (!sameIdentity(identity, {pair(info.nFileSizeHigh, info.nFileSizeLow),
        pair(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime), info.dwVolumeSerialNumber,
        pair(info.nFileIndexHigh, info.nFileIndexLow), true})) return {};
    wchar_t localName[MAX_PATH + 8]{};
    constexpr DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
    const DWORD needed = GetFinalPathNameByHandleW(raw, localName, ARRAYSIZE(localName), flags);
    if (!needed || needed >= 32760) return {};
    if (needed < ARRAYSIZE(localName)) input.path.assign(localName, needed);
    else {
        input.path.resize(needed);
        const DWORD used = GetFinalPathNameByHandleW(raw, input.path.data(), needed, flags);
        if (!used || used >= needed) return {};
        input.path.resize(used);
    }
    if (!input.path.starts_with(L"\\\\?\\") || input.path.size() < 8 ||
        input.path[5] != L':' || input.path[6] != L'\\') return {};
    input.path.erase(0, 4);
    const wchar_t root[]{input.path[0], L':', L'\\', 0};
    const auto drive = GetDriveTypeW(root);
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_CDROM && drive != DRIVE_RAMDISK) return {};
    return input;
}

namespace {
uint64_t pcmOrFlacDuration(const LocalInput& input) noexcept {
    const auto dot = input.path.find_last_of(L'.');
    if (dot == input.path.npos) return 0;
    const auto* extension = input.path.c_str() + dot;
    const bool wave = CompareStringOrdinal(extension, -1, L".wav", -1, TRUE) == CSTR_EQUAL ||
        CompareStringOrdinal(extension, -1, L".wave", -1, TRUE) == CSTR_EQUAL;
    const bool flac = CompareStringOrdinal(extension, -1, L".flac", -1, TRUE) == CSTR_EQUAL;
    if (!wave && !flac) return 0;
    const auto file = input.pin.get();
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length) || length.QuadPart < 12) return 0;
    const auto size = static_cast<uint64_t>(length.QuadPart);
    const auto read = [&](uint64_t at, void* into, DWORD count) {
        if (at > size || count > size - at) return false;
        LARGE_INTEGER where{};
        where.QuadPart = static_cast<LONGLONG>(at);
        DWORD actual = 0;
        return SetFilePointerEx(file, where, nullptr, FILE_BEGIN) &&
            ReadFile(file, into, count, &actual, nullptr) && actual == count;
    };
    uint8_t header[42]{};
    if (flac) {
        if (!read(0, header, sizeof(header)) || std::memcmp(header, "fLaC", 4) != 0 ||
            (header[4] & 0x7f) != 0 || header[5] || header[6] || header[7] != 34) return 0;
        uint64_t stream = 0;
        for (size_t i = 18; i < 26; ++i) stream = (stream << 8) | header[i];
        const auto hz = stream >> 44;
        return hz ? (stream & 0xfffffffffull) * 1000 / hz : 0;
    }
    if (!read(0, header, 12) || std::memcmp(header, "RIFF", 4) != 0 ||
        std::memcmp(header + 8, "WAVE", 4) != 0) return 0;
    const auto le32 = [](const uint8_t* p) {
        return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
    };
    const uint64_t end = std::min(size, uint64_t{le32(header + 4)} + 8);
    uint32_t bytesPerSecond = 0, dataBytes = 0;
    for (uint64_t at = 12, chunks = 0; ++chunks <= 64 && at <= end && end - at >= 8;) {
        if (!read(at, header, 8)) return 0;
        const auto chunk = le32(header + 4);
        if (chunk > end - at - 8) return 0;
        if (std::memcmp(header, "fmt ", 4) == 0 && chunk >= 16) {
            if (!read(at + 8, header, 16)) return 0;
            const auto format = static_cast<unsigned>(header[0]) | (static_cast<unsigned>(header[1]) << 8);
            if (format != 1 && format != 3 && format != 0xfffe) return 0;
            bytesPerSecond = le32(header + 8);
        } else if (std::memcmp(header, "data", 4) == 0) dataBytes = chunk;
        if (bytesPerSecond && dataBytes) return uint64_t{dataBytes} * 1000 / bytesPerSecond;
        at += 8 + uint64_t{chunk} + (chunk & 1u);
    }
    return 0;
}

uint64_t audioDuration(const LocalInput& input) {
    if (const auto ms = pcmOrFlacDuration(input)) return ms;
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) return 0;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    ComPtr<IPropertyStore> store;
    if (FAILED(SHGetPropertyStoreFromParsingName(input.path.c_str(), nullptr, GPS_BESTEFFORT, IID_PPV_ARGS(&store))))
        return 0;
    // System.Media.Duration, in 100 ns units. Not every installed format supplies it.
    constexpr PROPERTYKEY duration{{0x64440490, 0x4c8b, 0x11d1,
        {0x8b,0x70,0x08,0x00,0x36,0xb1,0x1a,0x03}}, 3};
    PROPVARIANT value{};
    const auto result = SUCCEEDED(store->GetValue(duration, &value)) && value.vt == VT_UI8
        ? value.uhVal.QuadPart / 10000 : 0;
    PropVariantClear(&value);
    return result;
}
} // namespace

struct RichDecodeQueue::Job {
    Job() : done(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~Job() { if (done) CloseHandle(done); }
    HANDLE done;
    std::mutex gate;
    HWND target = nullptr;
    std::optional<WorkerRequest> pending;
    WorkerCancellation cancellation;
    std::atomic_bool ready = false;
    WorkerPayload payload;

    void decode(const WorkerRequest& request) {
        payload = {};
        payload.kind = request.kind;
        payload.page = request.page;
        const auto event = cancellation.event;
        LARGE_INTEGER start{}, stop{}, frequency{};
        QueryPerformanceCounter(&start);
        try {
            if (cancellation.cancelled()) return;
            const auto input = LocalInput::open(request.path, request.identity);
            if (input && !cancellation.cancelled()) {
                if (request.mode == WorkerMode::Raw)
                    payload.result = WorkerClient::requestRawPreview(input.path, request.width, request.height, 4000, event);
                else if (request.mode == WorkerMode::Font)
                    payload.result = WorkerClient::requestFontSpecimen(input.path, request.width, request.height, 4000, event);
                else if (request.mode == WorkerMode::VideoFrame || request.mode == WorkerMode::VideoCopy)
                    payload.result = WorkerClient::requestVideoFrame(input.path, request.timestampMs, request.width, request.height, 5000, event);
                else if (request.kind == PreviewKind::Pdf)
                    payload.result = WorkerClient::renderPdfPage(input.path, request.page, request.width, request.height, 4000, event);
                else if (request.kind == PreviewKind::Video)
                    payload.result = WorkerClient::extractVideoCover(input.path, request.width, request.height, 5000, event);
                else if (request.kind == PreviewKind::Audio)
                    payload.audioDurationMs = audioDuration(input);
                if (payload.result && !LocalInput::open(request.path, request.identity))
                    payload.result = {};
            }
        } catch (...) {
            payload.result = {};
        }
        if (cancellation.cancelled()) payload.result = {};
        QueryPerformanceCounter(&stop);
        if (QueryPerformanceFrequency(&frequency))
            payload.decodeUs = static_cast<double>(stop.QuadPart - start.QuadPart) * 1000000.0 /
                                    static_cast<double>(frequency.QuadPart);
    }

    void run(WorkerRequest request) {
        for (;;) {
            decode(request);
            // Hand off directly, without waiting for a UI poll or launching
            // another thread. No I/O or decoder work runs under this lock.
            std::lock_guard lock(gate);
            if (pending) {
                request = std::move(*pending);
                pending.reset();
                ResetEvent(cancellation.event);
                continue;
            }
            if (cancellation.cancelled()) payload = {};
            ready.store(true, std::memory_order_release);
            SetEvent(done);
            if (target) PostMessageW(target, richReadyMessage, reinterpret_cast<WPARAM>(done), 0);
            return;
        }
    }
};

void RichDecodeQueue::request(WorkerRequest request, HWND target) {
    if (auto previous = running_) {
        std::lock_guard lock(previous->gate);
        if (!previous->ready.load()) {
            previous->target = target;
            previous->pending.emplace(std::move(request));
            previous->cancellation.cancel();
            return;
        }
        running_.reset();
    }
    auto job = std::make_shared<Job>();
    if (!job->done || !job->cancellation.event) return;
    job->target = target;
    try {
        std::thread(&Job::run, job, std::move(request)).detach();
        running_ = std::move(job);
    } catch (...) {}
}

void RichDecodeQueue::cancel() noexcept {
    if (auto job = running_) {
        std::lock_guard lock(job->gate);
        job->target = nullptr;
        job->pending.reset();
        job->cancellation.cancel();
        if (job->ready.load()) running_.reset();
    }
}

std::optional<WorkerPayload> RichDecodeQueue::poll() {
    if (!running_ || !running_->ready.load(std::memory_order_acquire)) return {};
    auto done = std::exchange(running_, {});
    if (done->cancellation.cancelled()) return {};
    return std::move(done->payload);
}

HANDLE RichDecodeQueue::signal() const noexcept { return running_ ? running_->done : nullptr; }

void RasterView::zoom(int direction) noexcept {
    zoom_ = direction == 0 ? 1.0f : std::clamp(zoom_ * (direction > 0 ? 1.2f : 1.0f / 1.2f), .35f, 5.0f);
    if (zoom_ <= 1.0f) x_ = y_ = 0;
}

void RasterView::draw(D2DContext& gfx, const void* data, uint32_t width, uint32_t height,
                      D2D1_RECT_F viewport, float radius) {
    if (!data || !width || !height) return;
    const float ww = viewport.right - viewport.left, vh = viewport.bottom - viewport.top;
    if (ww <= 0 || vh <= 0) return;
    const float fw = static_cast<float>(width), fh = static_cast<float>(height);
    const float scale = zoom_ * std::min(ww / fw, vh / fh);
    const float w = fw * scale, h = fh * scale;
    const float mx = std::max(0.0f, (w - ww) / 2), my = std::max(0.0f, (h - vh) / 2);
    x_ = std::clamp(x_, -mx, mx);
    y_ = std::clamp(y_, -my, my);
    const float x = viewport.left + (ww - w) / 2 + x_, y = viewport.top + (vh - h) / 2 + y_;
    const auto dest = gfx.pixels({x, y, x + w, y + h});
    const auto band = gfx.bandBounds(), vp = gfx.pixels(viewport);
    RECT visible{}, dcClip{};
    if (!IntersectRect(&visible, &dest, &vp) || !IntersectRect(&visible, &visible, &band)) return;
    const auto clipKind = GetClipBox(gfx.dc(), &dcClip);
    if (clipKind == ERROR || !IntersectRect(&visible, &visible, &dcClip)) return;

    // Sample only the part of the frame written to this band, in the original
    // destination coordinate system so fractional scaling/panning has no seams.
    const int dw = dest.right - dest.left, dh = dest.bottom - dest.top;
    const auto* source = static_cast<const uint32_t*>(data);
    auto* target = gfx.writablePixels() + size_t(visible.top - band.top) * gfx.width();
    const int step = width / dw, remainder = width % dw;
    const int corner = std::clamp(gfx.px(radius), 0, std::min(dw, dh) / 2);
    // Reuse the exact pixel-centre mapping across rows. No persistent
    // allocation, or table for narrow bands, unscaled output or complex clips.
    uint32_t columns[4096];
    const auto span = visible.right - visible.left;
    const bool indexed = clipKind != COMPLEXREGION && dw != static_cast<int>(width) &&
        span <= static_cast<LONG>(std::size(columns)) && visible.bottom - visible.top >= 8;
    if (indexed) {
        const int64_t first = int64_t(visible.left - dest.left) * width + width / 2;
        int index = static_cast<int>(first / dw), error = static_cast<int>(first % dw);
        for (int i = 0; i < span; ++i) {
            columns[i] = index;
            index += step;
            if ((error += remainder) >= dw) { error -= dw; ++index; }
        }
    }
    int previousY = -1, previousLeft = 0, previousRight = 0;
    for (int row = visible.top; row < visible.bottom; ++row, target += gfx.width()) {
        LONG left = visible.left, right = visible.right;
        const auto edgeY = std::min(row - dest.top, dest.bottom - 1 - row);
        if (edgeY < corner) {
            const double arcY = corner - edgeY - .5;
            const auto inset = static_cast<LONG>(std::ceil(corner - std::sqrt(double(corner) * corner - arcY * arcY) - .5));
            left = std::max(left, dest.left + inset);
            right = std::min(right, dest.right - inset);
            if (left >= right) { previousY = -1; continue; }
        }
        const int64_t start = int64_t(left - dest.left) * width + width / 2;
        const int sx = static_cast<int>(start / dw), count = right - left;
        const size_t bytes = size_t(count) * sizeof(uint32_t);
        const int sy = static_cast<int>((int64_t(row - dest.top) * height + height / 2) / dh);
        const auto* scan = source + size_t(sy) * width;
        if (clipKind != COMPLEXREGION && dw == static_cast<int>(width)) {
            std::memcpy(target + left, scan + sx, bytes);
        } else if (clipKind != COMPLEXREGION && sy == previousY && left == previousLeft && right == previousRight) {
            std::memcpy(target + left, target + left - gfx.width(), bytes);
        } else if (indexed) {
            const auto* indices = columns + (left - visible.left);
            for (int i = 0; i < count; ++i) target[left + i] = scan[indices[i]];
        } else {
            for (int col = left, index = sx, error = static_cast<int>(start % dw); col < right; ++col) {
                if (clipKind != COMPLEXREGION || PtVisible(gfx.dc(), col, row)) target[col] = scan[index];
                index += step;
                if ((error += remainder) >= dw) { error -= dw; ++index; }
            }
        }
        previousY = sy;
        previousLeft = left;
        previousRight = right;
    }
}
} // namespace fp::ui
