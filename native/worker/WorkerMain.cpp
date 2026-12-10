#include "WorkerClient.h"

#include <d3d11.h>
#include <dwrite.h>
#include <dwrite_3.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <shcore.h>
#include <wincodec.h>
#include <windows.data.pdf.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Data.Pdf.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <utility>

namespace {
using namespace fp;
using namespace worker_protocol;
using namespace winrt::Windows::Data::Pdf;
using namespace winrt::Windows::Storage::Streams;
using winrt::check_hresult;
using winrt::check_bool;
using winrt::com_ptr;
using winrt::hresult_error;

struct Close { void operator()(void* h) const { CloseHandle(h); } };
struct Unmap { void operator()(void* p) const { UnmapViewOfFile(p); } };
using Handle = std::unique_ptr<void, Close>;
using Mapping = std::unique_ptr<void, Unmap>;
constexpr uint32_t sourceSideLimit = 32768;
constexpr uint64_t videoPixelLimit = 32ull * 1024 * 1024;
constexpr double pdfSideLimit = 12000;
constexpr double pdfPixelLimit = 50000000;
constexpr double pdfRasterLimit = 12000000;

void require(bool condition) { if (!condition) throw hresult_error(E_INVALIDARG); }

bool localDrivePath(std::wstring_view path) {
    if (path.size() < 4 || !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\' || path.find_first_of(L":/*?\"<>|", 3) != path.npos) return false;
    wchar_t root[] = {path[0], L':', L'\\', 0};
    const auto drive = GetDriveTypeW(root);
    return drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_CDROM || drive == DRIVE_RAMDISK;
}

struct Input {
    explicit Input(const wchar_t* path) {
        std::wstring_view name(path);
        if (name.starts_with(L"\\\\?\\")) name.remove_prefix(4);
        require(localDrivePath(name)); // Never give the URL reader a network URL, device, or ADS.
        const auto extended = std::wstring(L"\\\\?\\") + std::wstring(name);
        const auto raw = CreateFileW(extended.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
        check_bool(raw != INVALID_HANDLE_VALUE);
        pin.reset(raw);
        FILE_ATTRIBUTE_TAG_INFO attr{};
        check_bool(GetFileInformationByHandleEx(pin.get(), FileAttributeTagInfo, &attr, sizeof(attr)));
        constexpr DWORD unavailable = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE |
            FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN |
            FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
        require(GetFileType(pin.get()) == FILE_TYPE_DISK && !(attr.FileAttributes & unavailable));
        resolved.resize(32768);
        const auto length = GetFinalPathNameByHandleW(pin.get(), resolved.data(),
            static_cast<DWORD>(resolved.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        check_bool(length && length < resolved.size());
        resolved.resize(length);
        require(resolved.starts_with(L"\\\\?\\") && localDrivePath(std::wstring_view(resolved).substr(4)));
    }
    Handle pin;
    std::wstring resolved;
};

uint32_t number(std::wstring_view value) {
    require(!value.empty() && value.size() <= 10);
    uint64_t n = 0;
    for (const auto c : value) {
        require(c >= L'0' && c <= L'9');
        n = n * 10 + static_cast<unsigned>(c - L'0');
    }
    require(n && n <= UINT32_MAX);
    return static_cast<uint32_t>(n);
}
uint64_t videoTimestamp(std::wstring_view value) {
    require(!value.empty() && value.size() <= 19);
    uint64_t n = 0;
    for (const auto c : value) {
        require(c >= L'0' && c <= L'9');
        const auto digit = static_cast<unsigned>(c - L'0');
        require(n <= (maxVideoTimestampMs - digit) / 10);
        n = n * 10 + digit;
    }
    return n;
}

struct Size { uint32_t width, height; };
Size fit(double width, double height, uint32_t maxWidth, uint32_t maxHeight, double scaleLimit = 1.) {
    require(width > 0 && height > 0 && width <= sourceSideLimit && height <= sourceSideLimit);
    const auto scale = std::min({1.0, maxWidth / width, maxHeight / height, scaleLimit});
    return {std::clamp(static_cast<uint32_t>(width * scale), 1u, maxWidth),
        std::clamp(static_cast<uint32_t>(height * scale), 1u, maxHeight)};
}

SharedBitmapHeader frameHeader(Size size) {
    SharedBitmapHeader h{};
    h.width = size.width;
    h.height = size.height;
    h.stride = h.width * 4;
    h.dataBytes = h.stride * h.height;
    return h;
}

struct Apartment {
    Apartment() { winrt::init_apartment(winrt::apartment_type::multi_threaded); }
    ~Apartment() { winrt::uninit_apartment(); }
};

SharedBitmapHeader renderPdf(const Input& input, uint32_t pageNumber, uint32_t maxWidth, uint32_t maxHeight,
    uint8_t* pixels) {
    char magic[5]{};
    DWORD read{};
    check_bool(ReadFile(input.pin.get(), magic, sizeof(magic), &read, nullptr));
    require(read == sizeof(magic) && std::memcmp(magic, "%PDF-", sizeof(magic)) == 0);
    IRandomAccessStream stream{nullptr};
    constexpr DWORD readOnly = 0; // Windows::Storage::FileAccessMode::Read
    check_hresult(CreateRandomAccessStreamOnFile(input.resolved.c_str(), readOnly,
        winrt::guid_of<IRandomAccessStream>(), winrt::put_abi(stream)));
    const auto doc = PdfDocument::LoadFromStreamAsync(stream).get();
    const auto count = doc.PageCount();
    require(count <= 20000 && pageNumber <= count);
    const auto page = doc.GetPage(pageNumber - 1);
    const auto logical = page.Size();
    const double width = std::ceil(logical.Width), height = std::ceil(logical.Height);
    require(width > 0 && height > 0 && width <= pdfSideLimit && height <= pdfSideLimit &&
        width * height <= pdfPixelLimit);
    auto h = frameHeader(fit(width, height, maxWidth, maxHeight, std::sqrt(pdfRasterLimit / (width * height))));
    h.pageIndex = pageNumber;
    h.pageCount = count;

    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> context;
    check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
    com_ptr<IPdfRendererNative> renderer;
    check_hresult(PdfCreateRenderer(device.as<IDXGIDevice>().get(), renderer.put()));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = h.width;
    desc.Height = h.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    com_ptr<ID3D11Texture2D> texture;
    check_hresult(device->CreateTexture2D(&desc, nullptr, texture.put()));
    auto params = PdfRenderParams(sc_PdfRenderParamsDefaultSrcRect, h.width, h.height);
    params.BackgroundColor = {1.f, 1.f, 1.f, 1.f};
    check_hresult(renderer->RenderPageToSurface(page.as<::IUnknown>().get(),
        texture.as<IDXGISurface>().get(), POINT{}, &params));

    // Read straight from the renderer's staging surface into the IPC payload.
    // No worker-owned CPU frame, image encoder, or intermediate output file.
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    com_ptr<ID3D11Texture2D> staging;
    check_hresult(device->CreateTexture2D(&desc, nullptr, staging.put()));
    context->CopyResource(staging.get(), texture.get());
    D3D11_MAPPED_SUBRESOURCE raster{};
    check_hresult(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &raster));
    if (raster.pData && raster.RowPitch >= h.stride) {
        const auto* from = static_cast<const uint8_t*>(raster.pData);
        for (uint32_t y = 0; y < h.height; ++y)
            std::memcpy(pixels + size_t{y} * h.stride, from + size_t{y} * raster.RowPitch, h.stride);
    }
    context->Unmap(staging.get(), 0);
    require(raster.pData && raster.RowPitch >= h.stride);
    page.Close();
    return h;
}

struct MediaFoundation {
    MediaFoundation() { check_hresult(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET)); }
    ~MediaFoundation() { MFShutdown(); }
};

struct MediaBuffer {
    explicit MediaBuffer(const com_ptr<IMFMediaBuffer>& value, LONG defaultStride, uint32_t height)
        : buffer(value), planar(value.try_as<IMF2DBuffer2>()), pitch(defaultStride) {
        if (planar) {
            check_hresult(planar->Lock2DSize(MF2DBuffer_LockFlags_Read, &top, &pitch, &base, &length));
        } else {
            check_hresult(buffer->Lock(&base, nullptr, &length));
            const auto start = pitch < 0 ? static_cast<uint64_t>(-int64_t{pitch}) * (height - 1) : 0;
            if (base && start < length) top = base + static_cast<size_t>(start);
        }
    }
    ~MediaBuffer() {
        if (planar) planar->Unlock2D();
        else buffer->Unlock();
    }
    MediaBuffer(const MediaBuffer&) = delete;
    MediaBuffer& operator=(const MediaBuffer&) = delete;

    bool contains(Size size) const {
        const auto begin = reinterpret_cast<uintptr_t>(base);
        const auto scan = reinterpret_cast<uintptr_t>(top);
        if (!base || !top || scan < begin || scan - begin >= length) return false;
        const auto rowBytes = int64_t{size.width} * 4;
        const auto delta = int64_t{size.height - 1} * pitch;
        const auto first = static_cast<int64_t>(scan - begin);
        return std::abs(int64_t{pitch}) >= rowBytes &&
            first + std::min<int64_t>(0, delta) >= 0 &&
            first + std::max<int64_t>(0, delta) + rowBytes <= length;
    }
    com_ptr<IMFMediaBuffer> buffer;
    com_ptr<IMF2DBuffer2> planar;
    BYTE* top = nullptr;
    BYTE* base = nullptr;
    DWORD length = 0;
    LONG pitch;
};

void writeBgra(uint8_t* output, const SharedBitmapHeader& h, const MediaBuffer& raster, Size source) {
    require(raster.contains(source));
    std::array<uint32_t, maxSide> xOffsets{};
    const bool resizeX = h.width != source.width;
    if (resizeX) {
        for (uint32_t x = 0; x < h.width; ++x)
            xOffsets[x] = ((2 * x + 1) * source.width / (2 * h.width)) * 4;
    }
    for (uint32_t y = 0; y < h.height; ++y) {
        const auto row = (2 * y + 1) * source.height / (2 * h.height);
        const auto* src = raster.top + int64_t{raster.pitch} * row;
        auto* dst = output + size_t{h.stride} * y;
        if (!resizeX) {
            std::memcpy(dst, src, h.stride);
            for (uint32_t x = 0; x < h.width; ++x) dst[x * 4 + 3] = 255;
        } else {
            for (uint32_t x = 0; x < h.width; ++x) {
                std::memcpy(dst + x * 4, src + xOffsets[x], 3);
                dst[x * 4 + 3] = 255;
            }
        }
    }
}

uint64_t videoDuration(IMFSourceReader* reader) {
    PROPVARIANT value{};
    const auto hr = reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
        MF_PD_DURATION, &value);
    const auto ms = SUCCEEDED(hr) && value.vt == VT_UI8 ? value.uhVal.QuadPart / 10000 : 0;
    PropVariantClear(&value);
    return ms;
}

bool videoContainer(std::wstring_view file) {
    // Avoid playlist/network manifest sources in the URL-based source resolver.
    constexpr const wchar_t* extensions[] = {L".mp4", L".m4v", L".mov", L".avi", L".wmv", L".asf",
        L".mkv", L".webm", L".mpg", L".mpeg", L".m2v", L".ts", L".mts", L".m2ts",
        L".3gp", L".3g2", L".vob", L".flv", L".ogv"};
    const auto pos = file.find_last_of(L'.');
    return pos != file.npos && std::any_of(std::begin(extensions), std::end(extensions),
        [&](const wchar_t* ext) { return _wcsicmp(file.data() + pos, ext) == 0; });
}

SharedBitmapHeader renderVideo(const Input& input, uint32_t maxWidth, uint32_t maxHeight, uint8_t* pixels,
    std::optional<uint64_t> timestamp = {}) {
    require(videoContainer(input.resolved));
    MediaFoundation mf;
    com_ptr<IMFAttributes> attrs;
    check_hresult(MFCreateAttributes(attrs.put(), 1));
    check_hresult(attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE));
    com_ptr<IMFSourceReader> reader;
    const auto* path = input.resolved.c_str() + (input.resolved.size() < MAX_PATH ? 4 : 0);
    check_hresult(MFCreateSourceReaderFromURL(path, attrs.get(), reader.put()));
    constexpr auto video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    check_hresult(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE));
    check_hresult(reader->SetStreamSelection(video, TRUE));
    com_ptr<IMFMediaType> nativeType;
    check_hresult(reader->GetNativeMediaType(video, 0, nativeType.put()));
    Size native{};
    check_hresult(MFGetAttributeSize(nativeType.get(), MF_MT_FRAME_SIZE, &native.width, &native.height));
    require(native.width && native.height && native.width <= sourceSideLimit && native.height <= sourceSideLimit &&
        uint64_t{native.width} * native.height <= videoPixelLimit);
    const auto duration = videoDuration(reader.get());
    UINT32 rate = 0, rateDenom = 0;
    if (timestamp && (FAILED(MFGetAttributeRatio(nativeType.get(), MF_MT_FRAME_RATE, &rate, &rateDenom)) ||
        !rate || !rateDenom)) rate = rateDenom = 0;

    com_ptr<IMFMediaType> rgb;
    check_hresult(MFCreateMediaType(rgb.put()));
    check_hresult(rgb->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    check_hresult(rgb->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32));
    check_hresult(reader->SetCurrentMediaType(video, nullptr, rgb.get()));

    LONGLONG target = 0;
    if (timestamp) {
        const auto at = duration && *timestamp >= duration ? duration - 1 : *timestamp;
        target = static_cast<LONGLONG>(at * 10000);
        if (target) {
            PROPVARIANT position{};
            position.vt = VT_I8;
            position.hVal.QuadPart = target;
            check_hresult(reader->SetCurrentPosition(GUID_NULL, position));
        }
    }
    const auto emit = [&](IMFSample* sample, LONGLONG position) {
        com_ptr<IMFMediaType> type;
        check_hresult(reader->GetCurrentMediaType(video, type.put()));
        GUID subtype{};
        check_hresult(type->GetGUID(MF_MT_SUBTYPE, &subtype));
        require(subtype == MFVideoFormat_RGB32);
        Size source{};
        check_hresult(MFGetAttributeSize(type.get(), MF_MT_FRAME_SIZE, &source.width, &source.height));
        require(uint64_t{source.width} * source.height <= videoPixelLimit);
        auto h = frameHeader(fit(source.width, source.height, maxWidth, maxHeight));

        UINT32 encodedStride = 0;
        LONG stride = 0;
        if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &encodedStride))) {
            static_assert(sizeof(stride) == sizeof(encodedStride));
            std::memcpy(&stride, &encodedStride, sizeof(stride));
        } else {
            check_hresult(MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, source.width, &stride));
        }
        DWORD buffers = 0;
        check_hresult(sample->GetBufferCount(&buffers));
        com_ptr<IMFMediaBuffer> media;
        if (buffers == 1) check_hresult(sample->GetBufferByIndex(0, media.put()));
        else check_hresult(sample->ConvertToContiguousBuffer(media.put()));
        const MediaBuffer raster(media, stride, source.height);
        writeBgra(pixels, h, raster, source);
        const VideoInfo info{duration, source.width, source.height};
        if (timestamp) {
            VideoFrameInfo timing;
            timing.video = info;
            timing.timestamp100ns = static_cast<uint64_t>(std::max<LONGLONG>(0, position));
            timing.timestampMs = timing.timestamp100ns / 10000;
            timing.fpsNumerator = rate;
            timing.fpsDenominator = rateDenom;
            LONGLONG delta = 0;
            if (SUCCEEDED(sample->GetSampleDuration(&delta)) && delta > 0 && delta <= 600000000)
                timing.frameStep100ns = static_cast<uint64_t>(delta);
            else if (rate) timing.frameStep100ns = std::max<uint64_t>(1, (10000000ull * rateDenom) / rate);
            timing.frameStepMs = static_cast<uint32_t>(std::clamp<uint64_t>(timing.frameStep100ns / 10000, 1, UINT32_MAX));
            std::memcpy(pixels + h.dataBytes, &timing, sizeof(timing));
        } else std::memcpy(pixels + h.dataBytes, &info, sizeof(info));
        return h;
    };

    // Media Foundation seeks to a sync point, not necessarily the requested
    // frame. Decode forward; near EOF return the last available frame.
    com_ptr<IMFSample> last;
    LONGLONG lastPosition = 0;
    for (unsigned n = 0; n < (timestamp ? 600u : 120u); ++n) {
        com_ptr<IMFSample> sample;
        DWORD flags = 0;
        LONGLONG position = 0;
        check_hresult(reader->ReadSample(video, 0, nullptr, &flags, &position, sample.put()));
        if (flags & MF_SOURCE_READERF_ERROR) break;
        if (flags & (MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED | MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED)) last = nullptr;
        if (sample) {
            if (!timestamp || position >= target) return emit(sample.get(), position);
            last = std::move(sample);
            lastPosition = position;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (last) return emit(last.get(), lastPosition);
            break;
        }
    }
    throw hresult_error(E_FAIL);
}

uint64_t inputLength(const Input& input) {
    LARGE_INTEGER length{};
    check_bool(GetFileSizeEx(input.pin.get(), &length));
    require(length.QuadPart >= 0);
    return static_cast<uint64_t>(length.QuadPart);
}

void readAt(const Input& input, uint64_t offset, std::span<BYTE> bytes) {
    LARGE_INTEGER at{};
    at.QuadPart = static_cast<LONGLONG>(offset);
    check_bool(SetFilePointerEx(input.pin.get(), at, nullptr, FILE_BEGIN));
    DWORD read = 0;
    check_bool(ReadFile(input.pin.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr));
    require(read == bytes.size());
}
SharedBitmapHeader readPdfText(const Input& input, uint32_t page, BYTE* payload) {
    SharedBitmapHeader header{};
    header.pageIndex = page;
    const auto length = inputLength(input);
    if (length > pdfTextMaxFileBytes) {
        header.reserved = static_cast<uint32_t>(PdfTextStatus::Limit);
        return header;
    }
    if (!length) {
        header.reserved = static_cast<uint32_t>(PdfTextStatus::Invalid);
        return header;
    }
    const Handle fileMap(CreateFileMappingW(input.pin.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
    check_bool(fileMap != nullptr);
    const Mapping view(MapViewOfFile(fileMap.get(), FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(length)));
    check_bool(view != nullptr);
    const auto result = parsePdfPageText({static_cast<const uint8_t*>(view.get()), static_cast<size_t>(length)}, page);
    header.pageCount = result.pageCount;
    header.reserved = static_cast<uint32_t>(result.status);
    header.dataBytes = static_cast<uint32_t>(result.text.size() * sizeof(wchar_t));
    if (header.dataBytes) std::memcpy(payload, result.text.data(), header.dataBytes);
    return header;
}

uint32_t field(const BYTE* bytes, unsigned count, bool little = false) {
    uint32_t value = 0;
    for (unsigned i = 0; i < count; ++i) value = (value << 8) | bytes[little ? count - 1 - i : i];
    return value;
}

// Follow JPEG segment boundaries (including byte stuffing and restart markers in
// entropy data). An EOI in an EXIF thumbnail or other segment is not our EOI.
size_t jpegLength(std::span<const BYTE> bytes, size_t& budget) {
    bytes = bytes.first(std::min({bytes.size(), size_t{16u << 20}, budget}));
    if (bytes.size() < 4) return 0;
    size_t at = 2;
    bool entropy = false, sawScan = false;
    const auto parse = [&]() -> size_t {
        while (at < bytes.size()) {
            if (entropy) {
                const auto* marker = static_cast<const BYTE*>(
                    std::memchr(bytes.data() + at, 0xff, bytes.size() - at));
                at = marker ? static_cast<size_t>(marker - bytes.data()) : bytes.size();
            }
            if (at == bytes.size() || bytes[at++] != 0xff) return 0;
            while (at < bytes.size() && bytes[at] == 0xff) ++at;
            if (at == bytes.size()) return 0;
            const auto code = bytes[at++];
            if (entropy && (code == 0 || (code >= 0xd0 && code <= 0xd7))) continue;
            if (code == 0xd9) return sawScan ? at : 0;
            entropy = false;
            if (code == 1) continue;
            if (code < 0xc0 || code == 0xd8 || (code >= 0xd0 && code <= 0xd7) ||
                bytes.size() - at < 2) return 0;
            const auto length = field(bytes.data() + at, 2);
            if (length < 2 || length > bytes.size() - at) return 0;
            at += length;
            if (code == 0xda) entropy = sawScan = true;
        }
        return 0;
    };
    const auto length = parse();
    budget -= at;
    return length;
}

struct RawJpeg {
    std::shared_ptr<std::vector<BYTE>> storage; // The WIC stream borrows this memory.
    com_ptr<IWICBitmapFrameDecode> frame;
    Size size;
    uint64_t area() const { return uint64_t{size.width} * size.height; }
};

unsigned jpegOrientation(IWICBitmapFrameDecode* frame) {
    com_ptr<IWICMetadataQueryReader> metadata;
    if (FAILED(frame->GetMetadataQueryReader(metadata.put()))) return 1;
    PROPVARIANT value{};
    const auto hr = metadata->GetMetadataByName(L"/app1/ifd/{ushort=274}", &value);
    const unsigned code = SUCCEEDED(hr) && value.vt == VT_UI2 ? value.uiVal : 1;
    PropVariantClear(&value);
    return code >= 1 && code <= 8 ? code : 1;
}

SharedBitmapHeader decodeRawJpeg(IWICImagingFactory* wic, const RawJpeg& jpeg,
    uint32_t maxWidth, uint32_t maxHeight, BYTE* pixels) {
    const auto orientation = jpegOrientation(jpeg.frame.get());
    const bool swap = orientation >= 5;
    const auto target = fit(jpeg.size.width, jpeg.size.height, swap ? maxHeight : maxWidth,
        swap ? maxWidth : maxHeight);
    auto source = jpeg.frame.as<IWICBitmapSource>();
    if (target.width != jpeg.size.width || target.height != jpeg.size.height) {
        com_ptr<IWICBitmapScaler> scaler;
        check_hresult(wic->CreateBitmapScaler(scaler.put()));
        check_hresult(scaler->Initialize(source.get(), target.width, target.height, WICBitmapInterpolationModeFant));
        source = scaler.as<IWICBitmapSource>();
    }
    com_ptr<IWICFormatConverter> convert;
    check_hresult(wic->CreateFormatConverter(convert.put()));
    check_hresult(convert->Initialize(source.get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
        nullptr, 0., WICBitmapPaletteTypeCustom));
    source = convert.as<IWICBitmapSource>();
    if (orientation != 1) {
        constexpr auto flags = std::to_array<unsigned>({WICBitmapTransformRotate0,
            WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
            WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate90,
            WICBitmapTransformRotate90 | WICBitmapTransformFlipVertical, WICBitmapTransformRotate270});
        com_ptr<IWICBitmapFlipRotator> rotate;
        check_hresult(wic->CreateBitmapFlipRotator(rotate.put()));
        check_hresult(rotate->Initialize(source.get(), static_cast<WICBitmapTransformOptions>(flags[orientation - 1])));
        source = rotate.as<IWICBitmapSource>();
    }
    const auto h = frameHeader(swap ? Size{target.height, target.width} : target);
    check_hresult(source->CopyPixels(nullptr, h.stride, h.dataBytes, pixels));
    return h;
}

SharedBitmapHeader renderRaw(const Input& input, uint32_t maxWidth, uint32_t maxHeight, BYTE* pixels) {
    constexpr uint64_t mib = 1ull << 20;
    const auto size = inputLength(input);
    require(size >= 32);
    BYTE header[96]{};
    readAt(input, 0, std::span(header).first(static_cast<size_t>(std::min<uint64_t>(size, sizeof(header)))));
    const auto magic = field(header, 4);
    const bool raf = std::memcmp(header, "FUJIFILMCCD-RAW ", 16) == 0;
    const bool cr3 = field(header + 4, 4) == 0x66747970 &&
        (field(header + 8, 4) == 0x63726177 || field(header + 8, 4) == 0x63727820);
    const bool tiff = magic == 0x49492a00 || magic == 0x4d4d002a || magic == 0x4949524f ||
        magic == 0x4d4d4f52 || magic == 0x49495352 || magic == 0x49495500;
    require(raf || cr3 || tiff);

    com_ptr<IWICImagingFactory> wic;
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())));
    std::vector<RawJpeg> candidates;
    unsigned attempts = 0;
    size_t scanBudget = 64u << 20;
    auto region = [&](uint64_t offset, uint64_t length) {
        if (attempts >= 48 || scanBudget < 4 || offset >= size || length < 4 ||
            length > size - offset || length > 24 * mib) return;
        auto storage = std::make_shared<std::vector<BYTE>>(static_cast<size_t>(length));
        readAt(input, offset, *storage);
        auto& bytes = *storage;
        for (size_t i = 0; i + 3 < bytes.size() && attempts < 48 && scanBudget >= 4; ++i) {
            if (bytes[i] != 0xff || bytes[i + 1] != 0xd8 || bytes[i + 2] != 0xff ||
                bytes[i + 3] < 0xc0 || bytes[i + 3] == 0xd9) continue;
            ++attempts;
            const auto jpegBytes = jpegLength(std::span(bytes).subspan(i), scanBudget);
            if (!jpegBytes) continue;
            try {
                com_ptr<IWICStream> stream;
                check_hresult(wic->CreateStream(stream.put()));
                check_hresult(stream->InitializeFromMemory(bytes.data() + i, static_cast<DWORD>(jpegBytes)));
                com_ptr<IWICBitmapDecoder> decoder;
                // Never let WIC select a RAW or third-party codec for the source file.
                check_hresult(CoCreateInstance(CLSID_WICJpegDecoder, nullptr, CLSCTX_INPROC_SERVER,
                    IID_PPV_ARGS(decoder.put())));
                check_hresult(decoder->Initialize(stream.get(), WICDecodeMetadataCacheOnDemand));
                RawJpeg jpeg{storage, {}, {}};
                check_hresult(decoder->GetFrame(0, jpeg.frame.put()));
                check_hresult(jpeg.frame->GetSize(&jpeg.size.width, &jpeg.size.height));
                require(jpeg.size.width && jpeg.size.height && jpeg.size.width <= sourceSideLimit &&
                    jpeg.size.height <= sourceSideLimit && jpeg.area() <= 50000000);
                candidates.push_back(std::move(jpeg));
                std::stable_sort(candidates.begin(), candidates.end(),
                    [](const RawJpeg& a, const RawJpeg& b) { return a.area() > b.area(); });
                if (candidates.size() > 6) candidates.pop_back();
                i += jpegBytes - 1;
            } catch (const hresult_error&) {}
        }
    };
    uint64_t metadataBudget = 16 * mib;
    auto explicitRegion = [&](uint64_t offset, uint64_t length) {
        if (offset && length <= metadataBudget && offset < size && length <= size - offset) {
            metadataBudget -= length;
            region(offset, length);
        }
    };
    if (raf) explicitRegion(field(header + 84, 4), field(header + 88, 4));
    if (cr3) {
        constexpr BYTE preview[] = {0xea,0xf4,0x2b,0x5e,0x1c,0x98,0x4b,0x88,0xb9,0xfb,0xb7,0xdc,0x40,0x6e,0x4d,0x16};
        constexpr BYTE thumb[] = {0x85,0xc0,0xb6,0x87,0x82,0x0f,0x11,0xe0,0x81,0x11,0xf4,0xce,0x46,0x2b,0x6a,0x48};
        uint64_t at = 0, end = size;
        bool movie = false;
        for (unsigned i = 0; i < 512 && metadataBudget; ++i) {
            if (movie && at == end) { movie = false; end = size; }
            if (end - at < 8) break;
            BYTE box[16];
            readAt(input, at, std::span(box).first(8));
            uint64_t length = field(box, 4), prefix = 8;
            const auto type = field(box + 4, 4);
            if (!length) length = end - at;
            else if (length == 1 && end - at >= 16) {
                readAt(input, at + 8, std::span(box).first(8));
                length = (uint64_t{field(box, 4)} << 32) | field(box + 4, 4);
                prefix = 16;
            }
            if (length < prefix || length > end - at) break;
            if (!movie && type == 0x6d6f6f76) { end = at + length; at += prefix; movie = true; continue; }
            if (type == 0x75756964 && length >= prefix + sizeof(box)) {
                readAt(input, at + prefix, box);
                if (!std::memcmp(box, preview, sizeof(box)) || !std::memcmp(box, thumb, sizeof(box)))
                    explicitRegion(at + prefix + sizeof(box), length - prefix - sizeof(box));
            }
            at += length;
        }
    }
    if (tiff) {
        const bool little = header[0] == 'I';
        const auto num = [little](const BYTE* p, unsigned n) { return field(p, n, little); };
        std::vector<uint32_t> dirs{num(header + 4, 4)};
        if (std::memcmp(header + 8, "CR\x02", 3) == 0) dirs.push_back(num(header + 12, 4));
        auto add = [&](uint32_t offset) {
            if (offset >= 8 && uint64_t{offset} + 2 <= size && dirs.size() < 16 &&
                std::find(dirs.begin(), dirs.end(), offset) == dirs.end()) dirs.push_back(offset);
        };
        for (size_t i = 0; i < dirs.size() && metadataBudget; ++i) {
            const uint64_t at = dirs[i];
            if (at < 8 || at + 2 > size) continue;
            BYTE countBytes[2];
            readAt(input, at, countBytes);
            const auto count = num(countBytes, 2);
            if (count > 512 || at + 6 + 12ull * count > size) continue;
            std::vector<BYTE> table(count * 12 + 4);
            readAt(input, at + 2, table);
            uint32_t jpeg = 0, length = 0, strip = 0, stripBytes = 0, compression = 0;
            for (unsigned n = 0; n < count; ++n) {
                const auto* row = table.data() + 12 * n;
                const auto tag = num(row, 2), type = num(row + 2, 2), values = num(row + 4, 4);
                const auto value = num(row + 8, type == 3 && values == 1 ? 2 : 4);
                if (values == 1 && (type == 3 || type == 4)) {
                    if (tag == 513) jpeg = value;
                    if (tag == 514) length = value;
                    if (tag == 259) compression = value;
                    if (tag == 273) strip = value;
                    if (tag == 279) stripBytes = value;
                }
                if ((tag == 330 || tag == 34665) && (type == 4 || type == 13) && values && values <= 8) {
                    if (values == 1) add(value);
                    else if (uint64_t{value} + 4 * values <= size) {
                        BYTE offsets[32];
                        readAt(input, value, std::span(offsets).first(4 * values));
                        for (unsigned k = 0; k < values; ++k) add(num(offsets + 4 * k, 4));
                    }
                }
                if (tag == 46 && type == 7 && values > 4) explicitRegion(value, values); // Panasonic JpgFromRaw
            }
            explicitRegion(jpeg, length);
            // Some single-strip TIFF previews use JPEG compression instead of tags 513/514.
            // Require a complete standalone JPEG; never decode TIFF/sensor data.
            if (compression == 6 || compression == 7) explicitRegion(strip, stripBytes);
            add(num(table.data() + count * 12, 4));
        }
    }
    const auto best = [&](bool largeOnly) -> std::optional<SharedBitmapHeader> {
        for (const auto& jpeg : candidates) {
            if (largeOnly && (std::max(jpeg.size.width, jpeg.size.height) < 1024 || jpeg.area() < 512u * 512u))
                continue;
            try { return decodeRawJpeg(wic.get(), jpeg, maxWidth, maxHeight, pixels); }
            catch (const hresult_error&) {}
        }
        return std::nullopt;
    };
    if (const auto frame = best(true)) return *frame;
    const auto head = std::min(size, 24 * mib);
    region(0, head);
    if (size > head) {
        const auto tail = std::min(size - head, 8 * mib);
        region(size - tail, tail);
    }
    if (const auto frame = best(false)) return *frame;
    throw hresult_error(WINCODEC_ERR_BADIMAGE);
}

struct PrivateFont {
    const wchar_t* path;
    explicit PrivateFont(const wchar_t* file) : path(file) {
        if (!AddFontResourceExW(path, FR_PRIVATE, nullptr)) throw hresult_error(E_ACCESSDENIED);
    }
    ~PrivateFont() { RemoveFontResourceExW(path, FR_PRIVATE, nullptr); }
};
struct GdiDelete { void operator()(void* object) const { DeleteObject(object); } };
struct DcDelete { void operator()(HDC dc) const { DeleteDC(dc); } };
using GdiObject = std::unique_ptr<void, GdiDelete>;
struct Selection {
    HDC dc;
    HGDIOBJ old;
    Selection(HDC target, HGDIOBJ object) : dc(target), old(SelectObject(target, object)) {
        check_bool(old && old != HGDI_ERROR);
    }
    ~Selection() { SelectObject(dc, old); }
};

std::wstring fontLabel(IDWriteFontFace* face, const LOGFONTW& lf) {
    com_ptr<IDWriteFontFace3> metadata;
    if (FAILED(face->QueryInterface(IID_PPV_ARGS(metadata.put())))) return lf.lfFaceName;
    auto label = [](const com_ptr<IDWriteLocalizedStrings>& names) -> std::wstring {
        UINT32 index = 0, length = 0;
        BOOL found = FALSE;
        if (FAILED(names->FindLocaleName(L"en-us", &index, &found)) || !found) index = 0;
        if (FAILED(names->GetStringLength(index, &length)) || !length || length > 256) return {};
        std::wstring value(length + 1, L'\0');
        if (FAILED(names->GetString(index, value.data(), length + 1))) return {};
        value.resize(length);
        for (auto& ch : value) if (ch < 32 || ch == 0x7f) ch = L' ';
        return value;
    };
    com_ptr<IDWriteLocalizedStrings> family, style;
    auto name = SUCCEEDED(metadata->GetFamilyNames(family.put())) ? label(family) : std::wstring{};
    if (name.empty()) name = lf.lfFaceName;
    if (SUCCEEDED(metadata->GetFaceNames(style.put()))) {
        const auto suffix = label(style);
        if (!suffix.empty()) name += L" " + suffix;
    }
    return name;
}

bool hasCjkGlyphs(HDC dc, IDWriteFontFace* face, std::wstring_view text) {
    std::vector<WORD> glyphs(text.size());
    const auto count = static_cast<int>(text.size());
    if (GetGlyphIndicesW(dc, text.data(), count, glyphs.data(), GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR ||
        std::find(glyphs.begin(), glyphs.end(), WORD{0xffff}) != glyphs.end()) return false;
    // Also check the file's face directly so a system font with the same
    // family name, or a linked font, can't claim coverage for this specimen.
    std::vector<UINT32> codepoints(text.begin(), text.end());
    return SUCCEEDED(face->GetGlyphIndices(codepoints.data(), static_cast<UINT32>(count), glyphs.data())) &&
        std::find(glyphs.begin(), glyphs.end(), WORD{0}) == glyphs.end();
}

SharedBitmapHeader renderFont(const Input& input, uint32_t maxWidth, uint32_t maxHeight, HANDLE section) {
    const auto length = inputLength(input);
    if (length < 12 || length > (16ull << 20)) throw hresult_error(DWRITE_E_FILEFORMAT);
    BYTE signature[4];
    readAt(input, 0, signature);
    const auto magic = field(signature, 4);
    if (magic != 0x00010000 && magic != 0x4f54544f) throw hresult_error(DWRITE_E_FILEFORMAT);
    const auto* path = input.resolved.c_str() + (input.resolved.size() < MAX_PATH ? 4 : 0);
    com_ptr<IDWriteFactory> factory;
    check_hresult(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(factory.put())));
    com_ptr<IDWriteFontFile> file;
    check_hresult(factory->CreateFontFileReference(path, nullptr, file.put()));
    BOOL supported = FALSE;
    DWRITE_FONT_FILE_TYPE type{};
    DWRITE_FONT_FACE_TYPE faceType{};
    UINT32 count = 0;
    check_hresult(file->Analyze(&supported, &type, &faceType, &count));
    if (!supported || count != 1 || (type != DWRITE_FONT_FILE_TYPE_TRUETYPE && type != DWRITE_FONT_FILE_TYPE_CFF))
        throw hresult_error(DWRITE_E_FILEFORMAT);
    IDWriteFontFile* files[]{file.get()};
    com_ptr<IDWriteFontFace> face;
    check_hresult(factory->CreateFontFace(faceType, 1, files, 0, DWRITE_FONT_SIMULATIONS_NONE, face.put()));
    com_ptr<IDWriteGdiInterop> interop;
    check_hresult(factory->GetGdiInterop(interop.put()));
    LOGFONTW spec{};
    check_hresult(interop->ConvertFontFaceToLOGFONT(face.get(), &spec));
    spec.lfQuality = ANTIALIASED_QUALITY;
    const PrivateFont privateFont(path);

    auto h = frameHeader(fit(1080, 480, maxWidth, maxHeight));
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = static_cast<LONG>(h.width);
    bitmap.bmiHeader.biHeight = -static_cast<LONG>(h.height);
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;
    const std::unique_ptr<std::remove_pointer_t<HDC>, DcDelete> dc(CreateCompatibleDC(nullptr));
    check_bool(dc != nullptr);
    void* bits = nullptr;
    const GdiObject dib(CreateDIBSection(dc.get(), &bitmap, DIB_RGB_COLORS, &bits, section, sizeof(SharedBitmapHeader)));
    // The DIB is backed by the same section as the client view, offset past the header.
    check_bool(dib && bits);
    const Selection canvas(dc.get(), dib.get());
    check_bool(PatBlt(dc.get(), 0, 0, static_cast<int>(h.width), static_cast<int>(h.height), WHITENESS));
    SetBkMode(dc.get(), TRANSPARENT);
    SetTextColor(dc.get(), RGB(32, 37, 45));
    const int margin = static_cast<int>(h.width * 36 / 1080);
    const auto row = [&](std::wstring_view content, unsigned y, unsigned size) {
        if (content.empty()) return;
        spec.lfHeight = -static_cast<LONG>(std::max(1u, h.height * size / 480));
        spec.lfWidth = 0;
        const int countChars = static_cast<int>(content.size());
        const int available = static_cast<int>(h.width) - 2 * margin;
        const int top = static_cast<int>(h.height * y / 480);
        {
            const GdiObject font(CreateFontIndirectW(&spec));
            check_bool(font != nullptr);
            const Selection selected(dc.get(), font.get());
            SIZE extent{};
            check_bool(GetTextExtentPoint32W(dc.get(), content.data(), countChars, &extent));
            if (extent.cx <= available) {
                check_bool(TextOutW(dc.get(), margin, top, content.data(), countChars));
                return;
            }
            spec.lfHeight = -std::max(1L, (-spec.lfHeight * available) / extent.cx);
        }
        const GdiObject font(CreateFontIndirectW(&spec));
        check_bool(font != nullptr);
        const Selection selected(dc.get(), font.get());
        check_bool(TextOutW(dc.get(), margin, top, content.data(), countChars));
    };
    constexpr std::wstring_view cjk = L"中文字体预览 春风又绿江南岸";
    {
        spec.lfHeight = -32;
        spec.lfWidth = 0;
        const GdiObject font(CreateFontIndirectW(&spec));
        check_bool(font != nullptr);
        const Selection selected(dc.get(), font.get());
        if (hasCjkGlyphs(dc.get(), face.get(), cjk)) h.reserved |= fontHasCjk;
    }
    row(fontLabel(face.get(), spec), 35, 64);
    row(L"The quick brown fox jumps over the lazy dog.", 132, 44);
    row(L"0123456789  !?&%@", 225, 48);
    if (h.reserved & fontHasCjk) row(cjk, 323, 54);
    check_bool(GdiFlush());
    auto* pixels = static_cast<BYTE*>(bits);
    for (size_t i = 3; i < h.dataBytes; i += 4) pixels[i] = 255; // GDI leaves alpha unspecified.
    return h;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    Mapping shared;
    HRESULT error = E_FAIL;
    try {
        const bool video = argc == 6 && std::wstring_view(argv[1]) == L"--video-cover";
        const bool videoFrame = argc == 7 && std::wstring_view(argv[1]) == L"--video-frame";
        const bool pdf = argc == 7 && std::wstring_view(argv[1]) == L"--pdf-page";
        const bool pdfThumb = argc == 7 && std::wstring_view(argv[1]) == L"--pdf-thumb";
        const bool pdfText = argc == 5 && std::wstring_view(argv[1]) == L"--pdf-page-text";
        const bool raw = argc == 6 && std::wstring_view(argv[1]) == L"--raw-preview";
        const bool font = argc == 6 && std::wstring_view(argv[1]) == L"--font-specimen";
        require(video || videoFrame || pdf || pdfThumb || pdfText || raw || font);
        const auto page = pdf || pdfThumb || pdfText ? number(argv[3]) : 0;
        const auto timestamp = videoFrame ? videoTimestamp(argv[3]) : 0;
        const auto maxWidth = pdfText ? 0 : number(argv[argc - 3]);
        const auto maxHeight = pdfText ? 0 : number(argv[argc - 2]);
        require(!pdfThumb || (maxWidth <= pdfThumbMaxWidth && maxHeight <= pdfThumbMaxHeight));
        const auto bytes = pdfText ? pdfTextMappingBytes : videoFrame ? videoFrameMappingBytes(maxWidth, maxHeight) :
            mappingBytes(maxWidth, maxHeight, video);
        const std::wstring_view name(argv[argc - 1]);
        require(bytes && name.starts_with(mappingPrefix) && name.size() == mappingPrefix.size() + 38);
        GUID id{};
        check_hresult(CLSIDFromString(name.data() + mappingPrefix.size(), &id));
        // GDI also queries the section when creating the font's mapped DIB.
        const DWORD access = font ? SECTION_QUERY | FILE_MAP_READ | FILE_MAP_WRITE : FILE_MAP_WRITE;
        const Handle section(OpenFileMappingW(access, FALSE, name.data()));
        check_bool(section != nullptr);
        shared.reset(MapViewOfFile(section.get(), FILE_MAP_WRITE, 0, 0, bytes));
        check_bool(shared != nullptr);
        const Input input(argv[2]);
        auto* pixels = static_cast<uint8_t*>(shared.get()) + sizeof(SharedBitmapHeader);
        SharedBitmapHeader header;
        if (pdfText) header = readPdfText(input, page, pixels);
        else {
            const Apartment apartment;
            if (videoFrame) header = renderVideo(input, maxWidth, maxHeight, pixels, timestamp);
            else if (video) header = renderVideo(input, maxWidth, maxHeight, pixels);
            else if (pdf || pdfThumb) header = renderPdf(input, page, maxWidth, maxHeight, pixels);
            else if (raw) header = renderRaw(input, maxWidth, maxHeight, pixels);
            else header = renderFont(input, maxWidth, maxHeight, section.get());
        }
        std::memcpy(shared.get(), &header, sizeof(header));
        return 0;
    } catch (const hresult_error& e) {
        error = static_cast<HRESULT>(e.code());
    } catch (const std::bad_alloc&) {
        error = E_OUTOFMEMORY;
    } catch (...) {}
    if (shared) {
        SharedBitmapHeader header{};
        header.status = static_cast<uint32_t>(error);
        std::memcpy(shared.get(), &header, sizeof(header));
    }
    return static_cast<int>(error);
}
