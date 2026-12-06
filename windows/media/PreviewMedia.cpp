#include "MediaSupport.h"
#include <fcntl.h>
#include <io.h>
#include <shellapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <strmif.h>
#include <cstring>
#include <limits>
#include <new>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstdio>
#include <string>
#include <vector>
#include <dwrite_3.h>
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

using namespace preview_media;
namespace {
constexpr ULONGLONG maxVideoRead = 48ull << 20;
struct ComApartment {
    ComApartment() { check(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~ComApartment() { CoUninitialize(); }
};

// Media Foundation gets a seekable handle, not a URL it can reopen or resolve.
// Keep every read on that handle and cap decoder read-ahead across all seeks.
class Source final : public IStream {
    struct Shared {
        File file;
        const ULONGLONG size;
        ULONGLONG budget, ioBudget, cacheStart = 0, fileOffset = 0;
        DWORD cached = 0;
        BYTE cache[64 * 1024];
        SRWLOCK lock = SRWLOCK_INIT;
        Shared(HANDLE handle, ULONGLONG length, ULONGLONG limit)
            : file(handle), size(length), budget(limit), ioBudget(limit) {}
        HRESULT readAt(ULONGLONG offset, void* bytes, DWORD length, DWORD& done) {
            if (length > ioBudget) return STG_E_READFAULT;
            LARGE_INTEGER position{};
            position.QuadPart = static_cast<LONGLONG>(offset);
            if (fileOffset != offset && !SetFilePointerEx(file.handle, position, nullptr, FILE_BEGIN))
                return HRESULT_FROM_WIN32(GetLastError());
            fileOffset = offset;
            if (!ReadFile(file.handle, bytes, length, &done, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
            fileOffset += done;
            ioBudget -= done;
            return done ? S_OK : STG_E_READFAULT;
        }
    };
    const std::shared_ptr<Shared> state;
    ULONGLONG at;
    LONG refs = 1;
    struct Lock {
        SRWLOCK* lock;
        explicit Lock(SRWLOCK& value) : lock(&value) { AcquireSRWLockExclusive(lock); }
        ~Lock() { ReleaseSRWLockExclusive(lock); }
    };
    Source(std::shared_ptr<Shared> shared, ULONGLONG offset) : state(std::move(shared)), at(offset) {}
public:
    Source(HANDLE handle, ULONGLONG length, ULONGLONG limit)
        : state(std::make_shared<Shared>(handle, length, limit)), at(0) {}
    void beginRequest(ULONGLONG budget) {
        Lock guard(state->lock);
        state->budget = state->ioBudget = budget;
    }
    ULONGLONG Length() const { return state->size; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_ISequentialStream && iid != IID_IStream) return E_NOINTERFACE;
        *out = static_cast<IStream*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto result = static_cast<ULONG>(InterlockedDecrement(&refs));
        if (!result) delete this;
        return result;
    }
    HRESULT STDMETHODCALLTYPE Read(void* buffer, ULONG count, ULONG* read) override {
        Lock guard(state->lock);
        if (read) *read = 0;
        if (!count) return S_OK;
        if (!buffer) return STG_E_INVALIDPOINTER;
        auto& s = *state;
        const auto wanted = static_cast<ULONG>(std::min<ULONGLONG>(count, at < s.size ? s.size - at : 0));
        if (wanted > s.budget) return STG_E_READFAULT;
        ULONG done = 0;
        auto* destination = static_cast<BYTE*>(buffer);
        while (done < wanted) {
            DWORD n = 0;
            if (at < s.cacheStart || at - s.cacheStart >= s.cached) {
                // Align fills so codecs reading bottom-up scanlines also reuse
                // the buffer. Large requests already amortize the syscall.
                const auto start = at & ~(ULONGLONG(sizeof(s.cache)) - 1);
                const auto length = static_cast<DWORD>(std::min<ULONGLONG>(sizeof(s.cache), s.size - start));
                if (wanted - done >= sizeof(s.cache) || length > s.ioBudget) {
                    const auto hr = s.readAt(at, destination + done, wanted - done, n);
                    if (FAILED(hr)) return hr;
                } else {
                    s.cached = 0;
                    const auto hr = s.readAt(start, s.cache, length, s.cached);
                    if (FAILED(hr)) return hr;
                    s.cacheStart = start;
                    if (at - start >= s.cached) return STG_E_READFAULT;
                }
            }
            if (!n) {
                const auto offset = static_cast<DWORD>(at - s.cacheStart);
                n = std::min(wanted - done, s.cached - offset);
                std::memcpy(destination + done, s.cache + offset, n);
            }
            done += n;
            at += n;
            s.budget -= n;
            if (read) *read = done;
        }
        return done == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* position) override {
        Lock guard(state->lock);
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        const ULONGLONG base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? at : state->size;
        if (move.QuadPart < 0) {
            const auto back = ULONGLONG(-(move.QuadPart + 1)) + 1;
            if (back > base) return STG_E_INVALIDFUNCTION;
            at = base - back;
        } else {
            if (ULONGLONG(move.QuadPart) > ULONGLONG(std::numeric_limits<LONGLONG>::max()) - base)
                return STG_E_INVALIDFUNCTION;
            at = base + move.QuadPart;
        }
        if (position) position->QuadPart = at;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* out, DWORD) override {
        if (!out) return E_POINTER;
        *out = {};
        out->type = STGTY_STREAM;
        out->cbSize.QuadPart = state->size;
        out->grfMode = STGM_READ;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE Revert() override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE Clone(IStream** stream) override {
        if (!stream) return E_POINTER;
        Lock guard(state->lock);
        *stream = new (std::nothrow) Source(state, at);
        return *stream ? S_OK : E_OUTOFMEMORY;
    }
};

// Only the persistent frame protocol accepts a host-supplied generation.
// The path is still opened and checked by the ordinary no-reparse disk lane.
constexpr size_t frameGenerationChars = 88;
std::wstring_view frameGeneration;

ComPtr<Source> openLocal(const wchar_t* path, ULONGLONG budget) {
    ULONGLONG length = 0;
    File file(openLocalDisk(path, length));
    if (!frameGeneration.empty()) {
        BY_HANDLE_FILE_INFORMATION info{};
        FILE_BASIC_INFO basic{};
        checkWin(GetFileInformationByHandle(file.handle, &info));
        checkWin(GetFileInformationByHandleEx(file.handle, FileBasicInfo, &basic, sizeof(basic)));
        wchar_t generation[frameGenerationChars + 1];
        const auto chars = swprintf_s(generation, L"%08lx%08lx%08lx%08lx%08lx%08lx%08lx%08lx%08lx%016llx",
            info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
            info.ftCreationTime.dwHighDateTime, info.ftCreationTime.dwLowDateTime,
            info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime, info.nFileSizeHigh, info.nFileSizeLow,
            static_cast<ULONGLONG>(basic.ChangeTime.QuadPart));
        require(chars == static_cast<int>(frameGenerationChars) && frameGeneration == generation);
        // Transfer from a verified, non-replaceable open to another handle to
        // the SAME file. Keep writes out of the decoder but permit rename/delete.
        const auto shared = ReOpenFile(file.handle, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, 0);
        checkWin(shared != INVALID_HANDLE_VALUE);
        CloseHandle(file.handle);
        file.handle = shared;
    }
    ComPtr<Source> source;
    source.Attach(new Source(file.handle, length, budget));
    file.handle = INVALID_HANDLE_VALUE;
    return source;
}

bool swapsAxes(Orientation orientation) { return orientation >= Orientation::transpose; }

Orientation jpegOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) return Orientation::normal;
    PROPVARIANT value{};
    const HRESULT hr = reader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &value);
    const USHORT orientation = SUCCEEDED(hr) && value.vt == VT_UI2 ? value.uiVal : 1;
    PropVariantClear(&value);
    return exifOrientation(orientation);
}

struct Raster {
    Size size;
    UINT stride;
    std::vector<BYTE> pixels;
    Raster(Size size, UINT channels) : size(size), stride(size.w * channels), pixels(stride * size.h) {}
};

// Use one explicit mapping after scaling, independent of codec-native rotation support and
// stride rules. Each source row is written along a row or column of the final raster.
class Transform {
    int origin = 0, dx, dy;
public:
    Size size;
    Transform(Size input, Orientation orientation, UINT channels) : size(input) {
        if (swapsAxes(orientation)) std::swap(size.w, size.h);
        const int step = static_cast<int>(channels), stride = static_cast<int>(size.w * channels);
        const int right = stride - step, bottom = static_cast<int>(size.h - 1) * stride;
        dx = step; dy = stride;
        switch (orientation) {
            case Orientation::mirror: origin = right; dx = -step; break;
            case Orientation::halfTurn: origin = bottom + right; dx = -step; dy = -stride; break;
            case Orientation::flip: origin = bottom; dy = -stride; break;
            case Orientation::transpose: dx = stride; dy = step; break;
            case Orientation::clockwise: origin = right; dx = stride; dy = -step; break;
            case Orientation::transverse: origin = bottom + right; dx = -stride; dy = -step; break;
            case Orientation::counterclockwise: origin = bottom; dx = -stride; dy = step; break;
            default: break;
        }
    }
    int offset(UINT x, UINT y) const { return origin + static_cast<int>(x) * dx + static_cast<int>(y) * dy; }
};

ComPtr<IWICBitmapSource> jpegFast(IWICImagingFactory* wic, IWICBitmapFrameDecode* frame, Size full, Size target) {
    ComPtr<IWICBitmapSourceTransform> transform;
    if (FAILED(frame->QueryInterface(IID_PPV_ARGS(&transform)))) return {};
    UINT w = target.w, h = target.h;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(transform->GetClosestSize(&w, &h))) return {};
    if (w == full.w && h == full.h) {
        w = (full.w + 1) / 2;
        h = (full.h + 1) / 2;
        if (FAILED(transform->GetClosestSize(&w, &h))) return {};
    }
    // Don't upscale a native half-resolution JPEG when it's already close to the target.
    if (w * 10 < target.w * 9 || h * 10 < target.h * 9 || w > full.w || h > full.h ||
        w * h >= full.w * full.h || FAILED(transform->GetClosestPixelFormat(&format)) ||
        format != GUID_WICPixelFormat24bppBGR) return {};
    BitmapWrite decoded(wic, {w, h}, format);
    if (FAILED(transform->CopyPixels(nullptr, w, h, &format, WICBitmapTransformRotate0,
        decoded.stride, decoded.length, decoded.bytes))) return {};
    return decoded.bitmap;
}

void encodePixels(IWICImagingFactory* wic, IStream* output, Size target, UINT stride, BYTE* pixels,
    bool jpeg, bool alpha, float jpegQuality = .92f) {
    ComPtr<IWICBitmapEncoder> encoder;
    check(wic->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &encoder));
    check(encoder->Initialize(output, WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> properties;
    check(encoder->CreateNewFrame(&frame, &properties));
    if (properties) {
        PROPBAG2 property{};
        wchar_t quality[] = L"ImageQuality", filter[] = L"FilterOption";
        VARIANT value{};
        property.pstrName = jpeg ? quality : filter;
        if (jpeg) {
            value.vt = VT_R4;
            value.fltVal = jpegQuality;
        } else {
            value.vt = VT_UI1;
            value.bVal = WICPngFilterNone;
        }
        check(properties->Write(1, &property, &value));
    }
    check(frame->Initialize(properties.Get()));
    check(frame->SetSize(target.w, target.h));
    const auto& pixelFormat = alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
    auto format = pixelFormat;
    check(frame->SetPixelFormat(&format));
    require(format == pixelFormat);
    check(frame->WritePixels(target.h, stride, stride * target.h, pixels));
    check(frame->Commit());
    check(encoder->Commit());
}

Result encode(IWICImagingFactory* wic, Raster& raster, Size full, IStream* output, bool alpha,
    Orientation orientation) {
    if (swapsAxes(orientation)) std::swap(full.w, full.h);
    const auto target = raster.size;
    if (!alpha && raster.stride == target.w * 4) {
        // Compact opaque BGRA in place. Each destination trails its source.
        auto* pixels = raster.pixels.data();
        for (UINT i = 0; i < target.w * target.h; ++i) {
            pixels[i * 3] = pixels[i * 4];
            pixels[i * 3 + 1] = pixels[i * 4 + 1];
            pixels[i * 3 + 2] = pixels[i * 4 + 2];
        }
        raster.stride = target.w * 3;
    }
    encodePixels(wic, output, target, raster.stride, raster.pixels.data(), !alpha, alpha);
    return {full, target, alpha ? "png" : "jpg"};
}

void staticPng(Source* source) {
    BYTE header[33]{};
    ULONG n = 0;
    check(source->Read(header, sizeof(header), &n));
    require(n == sizeof(header) && bigEndian(header) == 0x89504e47 && bigEndian(header + 4) == 0x0d0a1a0a &&
        bigEndian(header + 8) == 13 && bigEndian(header + 12) == 0x49484452);
    bounded({bigEndian(header + 16), bigEndian(header + 20)});
    ULONGLONG at = sizeof(header), length = source->Length();
    for (int chunks = 0; chunks < 16384 && at + 12 <= length; ++chunks) {
        LARGE_INTEGER offset{};
        offset.QuadPart = static_cast<LONGLONG>(at);
        check(source->Seek(offset, STREAM_SEEK_SET, nullptr));
        check(source->Read(header, 8, &n));
        require(n == 8);
        const UINT size = bigEndian(header), type = bigEndian(header + 4);
        require(size <= length - at - 12);
        if (type == 0x6163544c || type == 0x6663544c || type == 0x66644154) throw Limit::Unsupported;
        at += 12ull + size;
        if (type == 0x49454e44) {
            require(size == 0 && at == length);
            check(source->Seek({}, STREAM_SEEK_SET, nullptr));
            return;
        }
    }
    throw E_INVALIDARG;
}

ComPtr<IWICBitmapSource> convert(IWICImagingFactory* wic, IWICBitmapSource* source, const GUID& format) {
    WICPixelFormatGUID actual{};
    check(source->GetPixelFormat(&actual));
    if (actual == format) return ComPtr<IWICBitmapSource>(source);
    ComPtr<IWICFormatConverter> converter;
    check(wic->CreateFormatConverter(&converter));
    check(converter->Initialize(source, format, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    return converter;
}

Raster imageRaster(IWICImagingFactory* wic, ComPtr<IWICBitmapSource> bitmap, Size target, bool alpha,
    Orientation orientation) {
    const auto& format = alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
    Size actual{};
    check(bitmap->GetSize(&actual.w, &actual.h));
    if (actual.w != target.w || actual.h != target.h) {
        bitmap = convert(wic, bitmap.Get(), alpha ? GUID_WICPixelFormat32bppPBGRA : format);
        ComPtr<IWICBitmapScaler> scaler;
        check(wic->CreateBitmapScaler(&scaler));
        const auto interpolation = actual.w <= target.w * 2 && actual.h <= target.h * 2
            ? WICBitmapInterpolationModeLinear : WICBitmapInterpolationModeFant;
        check(scaler->Initialize(bitmap.Get(), target.w, target.h, interpolation));
        bitmap = scaler;
    }
    bitmap = convert(wic, bitmap.Get(), format);
    const UINT channels = alpha ? 4u : 3u;
    Raster pixels(target, channels);
    // A single full-rectangle CopyPixels is valid even for odd, subsampled JPEGs.
    check(bitmap->CopyPixels(nullptr, pixels.stride, static_cast<UINT>(pixels.pixels.size()), pixels.pixels.data()));
    if (orientation == Orientation::normal) return pixels;
    const Transform transform(target, orientation, channels);
    Raster result(transform.size, channels);
    const UINT tile = swapsAxes(orientation) ? 32u : std::max(target.w, target.h);
    for (UINT by = 0; by < target.h; by += tile)
        for (UINT bx = 0; bx < target.w; bx += tile)
            for (UINT y = by; y < std::min(by + tile, target.h); ++y)
                for (UINT x = bx; x < std::min(bx + tile, target.w); ++x)
                    std::copy_n(pixels.pixels.data() + y * pixels.stride + x * channels, channels,
                        result.pixels.data() + transform.offset(x, y));
    return result;
}

bool canHaveAlpha(IWICImagingFactory* wic, IWICBitmapSource* bitmap) {
    WICPixelFormatGUID format{};
    check(bitmap->GetPixelFormat(&format));
    ComPtr<IWICComponentInfo> component;
    ComPtr<IWICPixelFormatInfo2> info;
    BOOL transparent = FALSE;
    if (FAILED(wic->CreateComponentInfo(format, &component)) || FAILED(component.As(&info)) ||
        FAILED(info->SupportsTransparency(&transparent))) return true;
    if (transparent) return true;
    ComPtr<IWICPalette> palette;
    return SUCCEEDED(wic->CreatePalette(&palette)) && SUCCEEDED(bitmap->CopyPalette(palette.Get())) &&
        SUCCEEDED(palette->HasAlpha(&transparent)) && transparent;
}

bool hasAlpha(IWICImagingFactory* wic, IWICBitmapSource* source, Raster& raster) {
    for (size_t at = 3; at < raster.pixels.size(); at += 4)
        if (raster.pixels[at] != 255) return true;
    Size full{};
    check(source->GetSize(&full.w, &full.h));
    if (full.w * full.h == raster.size.w * raster.size.h) return false;
    // Downsampling can round a tiny translucent region up to opaque.
    auto rgba = convert(wic, source, GUID_WICPixelFormat32bppBGRA);
    constexpr UINT rows = 16;
    Raster strip({full.w, rows}, 4);
    for (UINT y = 0; y < full.h; y += rows) {
        const UINT height = std::min(rows, full.h - y);
        const WICRect rect{0, static_cast<INT>(y), static_cast<INT>(full.w), static_cast<INT>(height)};
        check(rgba->CopyPixels(&rect, strip.stride, strip.stride * height, strip.pixels.data()));
        for (size_t at = 3; at < strip.stride * height; at += 4)
            if (strip.pixels[at] != 255) return true;
    }
    return false;
}

Result encodeStill(IWICImagingFactory* wic, ComPtr<IWICBitmapSource> bitmap, Size full, Size target,
    IStream* output, Orientation orientation, bool mayHaveAlpha) {
    auto raster = imageRaster(wic, bitmap, target, mayHaveAlpha, orientation);
    return encode(wic, raster, full, output, mayHaveAlpha && hasAlpha(wic, bitmap.Get(), raster), orientation);
}

#include "RawPreview.inl"
#include "FontPreview.inl"

Result encodePdf(IWICImagingFactory* wic, IStream* output, const PdfRaster& pdf) {
    encodePixels(wic, output, pdf.target, pdf.target.w * 3, pdf.pixels.get(), true, false, .90f);
    return {pdf.full, pdf.target, "jpg", pdf.pageCount};
}

Result image(IWICImagingFactory* wic, const wchar_t* path, IStream* output, std::wstring_view mode, HANDLE job, UINT page) {
    if (mode == L"raw") {
        auto source = openLocal(path, 96ull << 20);
        return rawPreview(wic, source.Get(), output);
    }
    auto source = openLocal(path, maxImageBytes * 4);
    if (source->Length() > maxImageBytes) throw Limit::Bytes;
    if (mode == L"pdf") {
        const auto pdf = renderPdf(source.Get(), page);
        return encodePdf(wic, output, pdf);
    }
    if (extendedMode(mode)) {
        const auto decoded = decodeExtended(wic, source.Get(), source->Length(), mode);
        auto result = encodeStill(wic, decoded.bitmap, decoded.size, bounded(decoded.size), output, decoded.orientation,
            canHaveAlpha(wic, decoded.bitmap.Get()));
        result.stillOnly = decoded.stillOnly;
        return result;
    }
    const bool jpeg = mode == L"jpeg";
    if (!jpeg) staticPng(source.Get());
    ComPtr<IWICBitmapDecoder> decoder;
    check(CoCreateInstance(jpeg ? CLSID_WICJpegDecoder : CLSID_WICPngDecoder, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&decoder)));
    check(decoder->Initialize(source.Get(), WICDecodeMetadataCacheOnDemand));
    UINT frames = 0;
    check(decoder->GetFrameCount(&frames));
    require(frames == 1);
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(0, &frame));
    Size full{};
    check(frame->GetSize(&full.w, &full.h));
    Size target = bounded(full, jpeg);
    const auto orientation = jpeg ? jpegOrientation(frame.Get()) : Orientation::normal;
    ComPtr<IWICBitmapSource> bitmap;
    if (jpeg && !conventionalRaster(full)) {
        // Never fall back to full-raster decode above the conventional limit.
        // Non-interleaved scans can still require full-size DCT coefficients,
        // even when the decoded raster is downsampled. Allow those buffers only
        // after validating the dimensions and recognizing the scan type.
        ComPtr<IWICJpegFrameDecode> jpegFrame;
        WICJpegFrameHeader header{};
        if (SUCCEEDED(frame.As(&jpegFrame)) && SUCCEEDED(jpegFrame->GetFrameHeader(&header)) &&
            header.ScanType != WICJpegScanTypeInterleaved && header.cComponents >= 1 && header.cComponents <= 4) {
            const SIZE_T blocks = SIZE_T((full.w + 31) & ~31u) * ((full.h + 31) & ~31u);
            limitMemory(job, std::max<SIZE_T>(160ull << 20, (64ull << 20) + blocks * header.cComponents * 2));
        }
        bitmap = jpegReduced(wic, frame.Get(), full, target);
        require(bool(bitmap));
    } else if (jpeg && (target.w != full.w || target.h != full.h)) {
        bitmap = jpegFast(wic, frame.Get(), full, target);
    }
    if (bitmap && conventionalRaster(full)) {
        Size native{};
        check(bitmap->GetSize(&native.w, &native.h));
        if ((native.w < target.w || native.h < target.h) &&
            native.w <= maxSide && native.h <= maxSide && native.w * native.h <= maxPixels) target = native;
    } else if (!bitmap) bitmap = frame;
    return encodeStill(wic, bitmap, full, target, output, orientation, !jpeg && canHaveAlpha(wic, bitmap.Get()));
}

struct Foundation {
    Foundation() { check(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET)); }
    ~Foundation() { MFShutdown(); }
};

WICRect visibleArea(IMFMediaType* type, Size frame) {
    for (auto attribute : {MF_MT_MINIMUM_DISPLAY_APERTURE, MF_MT_GEOMETRIC_APERTURE}) {
        MFVideoArea area{};
        UINT count = 0;
        if (FAILED(type->GetBlob(attribute, reinterpret_cast<UINT8*>(&area), sizeof(area), &count)) ||
            count != sizeof(area)) continue;
        const auto x = area.OffsetX.value, y = area.OffsetY.value;
        const auto w = area.Area.cx, h = area.Area.cy;
        if (x >= 0 && y >= 0 && w > 0 && h > 0 && w <= static_cast<LONG>(frame.w) - x &&
            h <= static_cast<LONG>(frame.h) - y) return {x, y, w, h};
    }
    return {0, 0, static_cast<INT>(frame.w), static_cast<INT>(frame.h)};
}

// Request native NV12, then crop, resample and convert directly to the bounded
// poster. No full-sized RGB frame, intermediate texture, or contiguous copy.
class FrameLock {
    IMFMediaBuffer* buffer;
    ComPtr<IMF2DBuffer2> surface;
public:
    BYTE *scan = nullptr, *base = nullptr;
    LONG pitch;
    DWORD length = 0;
    FrameLock(IMFMediaBuffer* buffer, LONG stride) : buffer(buffer), pitch(stride) {
        if (SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(&surface))))
            check(surface->Lock2DSize(MF2DBuffer_LockFlags_Read, &scan, &pitch, &base, &length));
        else {
            check(buffer->Lock(&base, nullptr, &length));
            scan = base;
        }
    }
    ~FrameLock() { if (surface) surface->Unlock2D(); else buffer->Unlock(); }
    FrameLock(const FrameLock&) = delete;
    FrameLock& operator=(const FrameLock&) = delete;
};

struct SampleAt {
    UINT low, high, weight;
    int lerp(int a, int b) const { return (a * int(256 - weight) + b * int(weight) + 128) >> 8; }
};

std::vector<SampleAt> samples(UINT count, int offset, int span, UINT limit, UINT divisor, double siting) {
    std::vector<SampleAt> result;
    result.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        const double center = offset + (i + .5) * span / count - .5;
        const double position = std::clamp((center - siting) / divisor, 0., double(limit - 1));
        const UINT low = static_cast<UINT>(position);
        result.push_back({low, std::min(low + 1, limit - 1), static_cast<UINT>((position - low) * 256 + .5)});
    }
    return result;
}

template<bool continuous, bool packed = false>
Raster videoRaster(IMFMediaBuffer* buffer, IMFMediaType* type, Size full, WICRect crop,
    Size target, Orientation orientation) {
    constexpr UINT lumaStep = packed ? 2 : 1, chromaStep = packed ? 4 : 2;
    const UINT uvWidth = (full.w + 1) / 2, uvHeight = packed ? full.h : (full.h + 1) / 2;
    const UINT rowBytes = uvWidth * chromaStep;
    UINT stride = MFGetAttributeUINT32(type, MF_MT_DEFAULT_STRIDE, rowBytes);
    require(stride <= 65536);
    const FrameLock lock(buffer, static_cast<LONG>(stride));
    require(lock.scan && lock.base && lock.pitch >= static_cast<LONG>(rowBytes) && lock.pitch <= 65536);
    const auto offset = reinterpret_cast<UINT_PTR>(lock.scan) - reinterpret_cast<UINT_PTR>(lock.base);
    const auto pitch = static_cast<UINT>(lock.pitch);
    require(offset <= lock.length && ULONGLONG(pitch) * ((packed ? 0 : full.h) + uvHeight - 1) + rowBytes <= lock.length - offset);
    const BYTE* uv = packed ? lock.scan : lock.scan + pitch * full.h;
    const auto siting = MFGetAttributeUINT32(type, MF_MT_VIDEO_CHROMA_SITING, MFVideoChromaSubsampling_MPEG2);
    const auto xs = samples(target.w, crop.X, crop.Width, full.w, 1, 0);
    const auto ys = samples(target.h, crop.Y, crop.Height, full.h, 1, 0);
    const auto us = samples(target.w, crop.X, crop.Width, uvWidth, 2,
        siting & MFVideoChromaSubsampling_Horizontally_Cosited ? 0. : .5);
    const auto vs = samples(target.h, crop.Y, crop.Height, uvHeight, packed ? 1 : 2,
        packed || (siting & MFVideoChromaSubsampling_Vertically_Cosited) ? 0. : .5);
    const UINT matrix = MFGetAttributeUINT32(type, MF_MT_YUV_MATRIX, MFVideoTransferMatrix_Unknown);
    const bool bt709 = matrix == MFVideoTransferMatrix_BT709 ||
        (matrix == MFVideoTransferMatrix_Unknown && full.h >= 720);
    const bool bt2020 = matrix == MFVideoTransferMatrix_BT2020_10 || matrix == MFVideoTransferMatrix_BT2020_12;
    const double kr = bt2020 ? .2627 : bt709 ? .2126 : .299, kb = bt2020 ? .0593 : bt709 ? .0722 : .114;
    const bool fullRange = MFGetAttributeUINT32(type, MF_MT_VIDEO_NOMINAL_RANGE, 0) == MFNominalRange_0_255;
    const double c = fullRange ? 256. : 256. * 255 / 224;
    const int cy = fullRange ? 256 : 298, rv = int(2 * (1 - kr) * c + .5), bu = int(2 * (1 - kb) * c + .5);
    const int gu = int(2 * kb * (1 - kb) / (1 - kr - kb) * c + .5);
    const int gv = int(2 * kr * (1 - kr) / (1 - kr - kb) * c + .5);
    const auto channel = [](int value) { return static_cast<BYTE>(std::clamp((value + 128) >> 8, 0, 255)); };
    const Transform transform(target, orientation, 3);
    Raster result(transform.size, 3);
    for (UINT y = 0; y < target.h; ++y) {
        const auto sy = ys[y], sv = vs[y];
        const BYTE *top = lock.scan + pitch * sy.low, *bottom = lock.scan + pitch * sy.high;
        const BYTE *uvTop = uv + pitch * sv.low, *uvBottom = uv + pitch * sv.high;
        for (UINT x = 0; x < target.w; ++x) {
            const auto sx = xs[x], su = us[x];
            const int luma = cy * (sy.lerp(sx.lerp(top[sx.low * lumaStep], top[sx.high * lumaStep]),
                sx.lerp(bottom[sx.low * lumaStep], bottom[sx.high * lumaStep])) - (fullRange ? 0 : 16));
            const auto chroma = [&](UINT plane) {
                const UINT component = packed ? plane * 2 + 1 : plane;
                const UINT a = su.low * chromaStep + component, b = su.high * chromaStep + component;
                return sv.lerp(su.lerp(uvTop[a], uvTop[b]), su.lerp(uvBottom[a], uvBottom[b])) - 128;
            };
            const int u = chroma(0), v = chroma(1);
            auto* pixel = result.pixels.data() +
                (continuous ? y * result.stride + x * 3 : static_cast<UINT>(transform.offset(x, y)));
            pixel[0] = channel(luma + bu * u);
            pixel[1] = channel(luma - gu * u - gv * v);
            pixel[2] = channel(luma + rv * v);
        }
    }
    return result;
}

const wchar_t* mediaMime(Source* source, std::wstring_view ext, LONGLONG* editOffset = nullptr);

#include "VideoFrame.inl"

bool videoExtension(std::wstring_view ext) {
    return ext == L"mp4" || ext == L"m4v" || ext == L"mov" || ext == L"webm" || ext == L"mkv";
}

ComPtr<IMFSourceReader> sourceReader(Source* source, std::wstring_view ext, const wchar_t* mime,
    bool thumbnail, bool converters) {
    ComPtr<IMFByteStream> bytes;
    check(MFCreateMFByteStreamOnStreamEx(source, &bytes));
    ComPtr<IMFAttributes> streamInfo;
    check(bytes.As(&streamInfo));
    const auto hint = std::wstring(L"media.") + std::wstring(ext);
    check(streamInfo->SetString(MF_BYTESTREAM_ORIGIN_NAME, hint.c_str()));
    check(streamInfo->SetString(MF_BYTESTREAM_CONTENT_TYPE, mime));
    ComPtr<IMFAttributes> options;
    check(MFCreateAttributes(&options, 2));
    if (thumbnail) check(options->SetUINT32(MF_LOW_LATENCY, TRUE));
    if (!converters) check(options->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE));
    ComPtr<IMFSourceReader> reader;
    check(MFCreateSourceReaderFromByteStream(bytes.Get(), options.Get(), &reader));
    return reader;
}

ComPtr<IMFMediaType> decodedType(bool video) {
    ComPtr<IMFMediaType> type;
    check(MFCreateMediaType(&type));
    check(type->SetGUID(MF_MT_MAJOR_TYPE, video ? MFMediaType_Video : MFMediaType_Audio));
    check(type->SetGUID(MF_MT_SUBTYPE, video ? MFVideoFormat_NV12 : MFAudioFormat_PCM));
    return type;
}

constexpr DWORD videoStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
struct VideoLayout { Size original; WICRect nativeArea; UINT rotation; };

VideoLayout configureVideo(IMFSourceReader* reader, bool exact, bool nv12Rejected, HANDLE frameJob) {
    constexpr DWORD video = videoStream;
    check(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE));
    check(reader->SetStreamSelection(video, TRUE));
    ComPtr<IMFMediaType> native;
    check(reader->GetNativeMediaType(video, 0, &native));
    Size full{};
    check(MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &full.w, &full.h));
    bounded(full); // Reject oversized video before enabling the decoder.
    // Exact 4K seeks retain multiple full-size reference frames. Keep the
    // larger bound limited to explicit large-frame workers, not playback or covers.
    if (frameJob && ULONGLONG(full.w) * full.h > 3000000) limitMemory(frameJob, 384ull << 20);
    const Size original = full;
    const auto nativeArea = visibleArea(native.Get(), original);
    const UINT rotation = MFGetAttributeUINT32(native.Get(), MF_MT_VIDEO_ROTATION, 0);
    auto outputType = decodedType(true);
    const auto status = nv12Rejected ? MF_E_INVALIDMEDIATYPE : reader->SetCurrentMediaType(video, nullptr, outputType.Get());
    if (FAILED(status)) {
        if (exact) throw status;
        // A decoder that can't negotiate the playback format may still
        // supply packed 4:2:2 for a still, on the very same reader.
        check(outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_YUY2));
        check(reader->SetCurrentMediaType(video, nullptr, outputType.Get()));
    }
    ComPtr<ICodecAPI> codecApi;
    if (SUCCEEDED(reader->GetServiceForStream(video, GUID_NULL, IID_PPV_ARGS(&codecApi)))) {
        VARIANT option{};
        option.vt = VT_BOOL;
        option.boolVal = VARIANT_TRUE;
        if (!exact) codecApi->SetValue(&CODECAPI_AVDecVideoThumbnailGenerationMode, &option);
        option.vt = VT_UI4;
        option.ulVal = 1;
        codecApi->SetValue(&CODECAPI_AVDecNumWorkerThreads, &option);
    }
    return {original, nativeArea, rotation};
}

Raster rasterizeVideo(IMFSourceReader* reader, IMFSample* sample, const VideoLayout& layout,
    bool playbackCover, Size& visible, Orientation& orientation) {
    const auto& [original, nativeArea, rotation] = layout;
    Size full{};
    ComPtr<IMFMediaType> outputType;
    check(reader->GetCurrentMediaType(videoStream, &outputType));
    check(MFGetAttributeSize(outputType.Get(), MF_MT_FRAME_SIZE, &full.w, &full.h));
    bounded(full);
    DWORD buffers = 0;
    check(sample->GetBufferCount(&buffers));
    require(buffers == 1);
    ComPtr<IMFMediaBuffer> buffer;
    check(sample->GetBufferByIndex(0, &buffer));
    auto crop = visibleArea(outputType.Get(), full);
    if (crop.Width == static_cast<INT>(full.w) && crop.Height == static_cast<INT>(full.h) &&
        full.w == original.w && full.h == original.h) crop = nativeArea;
    visible = {static_cast<UINT>(crop.Width), static_cast<UINT>(crop.Height)};
    // MF reports how the stored frame has been rotated, counterclockwise.
    // Undo that rotation to recover the MP4 track's display orientation.
    orientation = rotation == MFVideoRotationFormat_90 ? Orientation::clockwise :
        rotation == MFVideoRotationFormat_180 ? Orientation::halfTurn :
        rotation == MFVideoRotationFormat_270 ? Orientation::counterclockwise : Orientation::normal;
    auto target = bounded(visible);
    // The paused launch surface isn't the copyable still: playback and frame
    // stepping keep full source geometry and their existing quality budget.
    const UINT longest = std::max(target.w, target.h);
    if (playbackCover && longest > 1280)
        target = {std::max(1u,target.w * 1280 / longest), std::max(1u,target.h * 1280 / longest)};
    GUID subtype{};
    check(outputType->GetGUID(MF_MT_SUBTYPE, &subtype));
    require(subtype == MFVideoFormat_NV12 || subtype == MFVideoFormat_YUY2);
    return subtype == MFVideoFormat_YUY2 ?
        (orientation == Orientation::normal
            ? videoRaster<true, true>(buffer.Get(), outputType.Get(), full, crop, target, orientation)
            : videoRaster<false, true>(buffer.Get(), outputType.Get(), full, crop, target, orientation)) :
        (orientation == Orientation::normal
            ? videoRaster<true>(buffer.Get(), outputType.Get(), full, crop, target, orientation)
            : videoRaster<false>(buffer.Get(), outputType.Get(), full, crop, target, orientation));
}

Result renderPoster(IWICImagingFactory* wic, ComPtr<IMFSourceReader>& reader, IStream* output,
    FrameInfo* frame, LONGLONG editOffset, bool nv12Rejected = false, bool playbackCover = false,
    HANDLE frameJob = nullptr) {
    constexpr DWORD video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    const auto layout = configureVideo(reader.Get(), frame != nullptr, nv12Rejected, frameJob);
    ComPtr<IMFSample> sample;
    if (frame) sample = seekFrame(reader.Get(), video, *frame, editOffset);
    else for (int i = 0; i < 12 && !sample; ++i) {
        DWORD flags = 0;
        check(reader->ReadSample(video, 0, nullptr, &flags, nullptr, &sample));
        if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) break;
    }
    require(bool(sample));
    Size visible{};
    Orientation orientation{};
    auto raster = rasterizeVideo(reader.Get(), sample.Get(), layout, playbackCover, visible, orientation);
    sample.Reset();
    reader.Reset();
    const auto result = encode(wic, raster, visible, output, false, orientation);
    if (frame && frame->copy) frame->raster = std::make_unique<Raster>(std::move(raster));
    return result;
}

Result poster(IWICImagingFactory* wic, const wchar_t* path, IStream* output, std::wstring_view ext,
    FrameInfo* frame, HANDLE frameJob) {
    require(videoExtension(ext));
    auto source = openLocal(path, frame ? 128ull << 20 : maxVideoRead);
    if (source->Length() > (128ull << 20)) throw Limit::Bytes;
    LONGLONG editOffset = -1;
    const auto mime = mediaMime(source.Get(), ext, frame ? &editOffset : nullptr);
    Foundation media;
    auto reader = sourceReader(source.Get(), ext, mime, !frame || frameJob != nullptr, false);
    return renderPoster(wic, reader, output, frame, editOffset, false, false, frameJob);
}

DWORD be32(const BYTE* p) {
    return (DWORD(p[0]) << 24) | (DWORD(p[1]) << 16) | (DWORD(p[2]) << 8) | p[3];
}

void readAt(Source* source, ULONGLONG at, BYTE* bytes, ULONG length) {
    LARGE_INTEGER offset{};
    offset.QuadPart = static_cast<LONGLONG>(at);
    check(source->Seek(offset, STREAM_SEEK_SET, nullptr));
    readExact(source, bytes, length);
}

// Local ISO/QuickTime media only: reject reference movies and non-self-contained
// track data references before a native URL-based playback engine sees the file.
struct TrackEdit {
    bool video = false;
    UINT scale = 0;
    LONGLONG start = -1;
};

void localTracks(Source* source, ULONGLONG at, ULONGLONG end, int depth, int& budget, bool& found,
    LONGLONG* firstVideoEdit, TrackEdit* track = nullptr) {
    require(depth <= 5);
    while (at < end) {
        require(--budget >= 0 && end - at >= 8);
        BYTE header[16]{};
        readAt(source, at, header, 8);
        ULONGLONG size = be32(header), prefix = 8;
        char name[4];
        std::memcpy(name, header + 4, 4);
        if (size == 1) {
            require(end - at >= 16);
            readAt(source, at + 8, header, 8);
            size = (ULONGLONG(be32(header)) << 32) | be32(header + 4);
            prefix = 16;
        } else if (!size) size = end - at;
        require(size >= prefix && size <= end - at && std::memcmp(name, "rmra", 4) && std::memcmp(name, "cmov", 4));
        const auto body = at + prefix, next = at + size;
        if (!std::memcmp(name, "trak", 4)) {
            TrackEdit edit;
            localTracks(source, body, next, depth + 1, budget, found, firstVideoEdit, firstVideoEdit ? &edit : nullptr);
            if (firstVideoEdit && *firstVideoEdit == -1 && edit.video) {
                *firstVideoEdit = 0;
                if (edit.scale && edit.start > 0 && edit.start / edit.scale < 604800)
                    *firstVideoEdit = edit.start * 10000000 / edit.scale;
            }
        } else if (!std::memcmp(name, "moov", 4) || !std::memcmp(name, "mdia", 4) || !std::memcmp(name, "minf", 4) ||
            !std::memcmp(name, "dinf", 4) || (track && !std::memcmp(name, "edts", 4)))
            localTracks(source, body, next, depth + 1, budget, found, firstVideoEdit, track);
        else if (track && depth == 3 && !std::memcmp(name, "hdlr", 4) && next - body >= 12) {
            readAt(source, body, header, 12);
            track->video = !std::memcmp(header + 8, "vide", 4);
        } else if (track && depth == 3 && !std::memcmp(name, "mdhd", 4) && next - body >= 16) {
            readAt(source, body, header, 16);
            if (header[0] == 0) track->scale = be32(header + 12);
            else if (header[0] == 1 && next - body >= 24) {
                readAt(source, body + 20, header, 4);
                track->scale = be32(header);
            }
        } else if (track && !std::memcmp(name, "elst", 4) && (next - body == 20 || next - body == 28)) {
            // A single unit-rate edit is commonly used to hide the initial
            // presentation offset of B-frames. More complex timelines are
            // left to the container's Media Foundation source.
            BYTE edit[28]{};
            readAt(source, body, edit, static_cast<ULONG>(next - body));
            if (be32(edit + 4) == 1) {
                if (edit[0] == 0 && next - body == 20 && be32(edit + 16) == 0x10000 && !(edit[12] & 0x80))
                    track->start = be32(edit + 12);
                else if (edit[0] == 1 && next - body == 28 && be32(edit + 24) == 0x10000 &&
                    be32(edit + 16) == 0) track->start = be32(edit + 20);
            }
        }
        else if (!std::memcmp(name, "dref", 4)) {
            require(next - body >= 8);
            readAt(source, body, header, 8);
            const auto count = be32(header + 4);
            require(count > 0 && count <= 16 && next - body == 8 + 12ull * count);
            for (DWORD i = 0; i < count; ++i) {
                readAt(source, body + 8 + 12ull * i, header, 12);
                require(be32(header) == 12 && (!std::memcmp(header + 4, "url ", 4) ||
                    !std::memcmp(header + 4, "alis", 4)) && be32(header + 8) == 1);
            }
            found = true;
        }
        at = next;
    }
}

const wchar_t* mediaMime(Source* source, std::wstring_view ext, LONGLONG* editOffset) {
    BYTE header[16];
    readAt(source, 0, header, sizeof(header));
    const wchar_t* mime = nullptr;
    if (ext == L"mp4" || ext == L"m4v" || ext == L"mov" || ext == L"m4a") {
        require(ext == L"mov" || !std::memcmp(header + 4, "ftyp", 4));
        int budget = 4096;
        bool selfContained = false;
        localTracks(source, 0, source->Length(), 0, budget, selfContained, editOffset);
        require(selfContained);
        mime = ext == L"m4a" ? L"audio/mp4" : ext == L"mov" ? L"video/quicktime" : L"video/mp4";
    } else if (ext == L"webm" || ext == L"mkv") {
        require(be32(header) == 0x1a45dfa3);
        mime = ext == L"webm" ? L"video/webm" : L"video/x-matroska";
    } else if (ext == L"mp3" || ext == L"aac") {
        ULONGLONG start = 0;
        if (!std::memcmp(header, "ID3", 3)) {
            require(!(0x80 & (header[6] | header[7] | header[8] | header[9])));
            start = 10ull + ((DWORD(header[6]) << 21) | (DWORD(header[7]) << 14) | (DWORD(header[8]) << 7) | header[9]);
            if (header[5] & 0x10) start += 10;
            readAt(source, start, header, 2);
        }
        require(header[0] == 0xff && (ext == L"mp3" ? (header[1] & 0xe6) == 0xe2 : (header[1] & 0xf6) == 0xf0));
        mime = ext == L"mp3" ? L"audio/mpeg" : L"audio/aac";
    } else if (ext == L"wav") {
        require(!std::memcmp(header, "RIFF", 4) && !std::memcmp(header + 8, "WAVE", 4));
        mime = L"audio/wav";
    } else if (ext == L"flac") {
        require(!std::memcmp(header, "fLaC", 4));
        mime = L"audio/flac";
    } else if (ext == L"ogg") {
        require(!std::memcmp(header, "OggS\0", 5));
        mime = L"audio/ogg";
    } else if (ext == L"wma") {
        const BYTE asf[] = {0x30,0x26,0xb2,0x75,0x8e,0x66,0xcf,0x11,0xa6,0xd9,0x00,0xaa,0x00,0x62,0xce,0x6c};
        require(!std::memcmp(header, asf, sizeof(asf)));
        mime = L"audio/x-ms-wma";
    } else require(false);
    check(source->Seek({}, STREAM_SEEK_SET, nullptr));
    return mime;
}

bool playable(IMFSourceReader* reader, bool video, Size& dimensions, ULONGLONG& duration,
    bool fallback, bool& decoderRejected) {
    ComPtr<IMFMediaType> native;
    const auto stream = static_cast<DWORD>(video ? MF_SOURCE_READER_FIRST_VIDEO_STREAM : MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    check(reader->GetNativeMediaType(stream, 0, &native));
    if (video) {
        check(MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &dimensions.w, &dimensions.h));
        if (!dimensions.w || !dimensions.h || dimensions.w > 4096 || dimensions.h > 4096 ||
            dimensions.w * dimensions.h > 9000000) {
            if (fallback) return false;
            throw Limit::Pixels;
        }
    }
    PROPVARIANT value{};
    const auto status = reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &value);
    duration = SUCCEEDED(status) && value.vt == VT_UI8 ? value.uhVal.QuadPart : 0;
    PropVariantClear(&value);
    if (duration < 10000 || duration > 7ull * 24 * 60 * 60 * 10000000) return false;
    // A native track alone doesn't establish that a decoder is present.
    decoderRejected = FAILED(reader->SetCurrentMediaType(stream, nullptr, decodedType(video).Get()));
    return !decoderRejected;
}

ULONGLONG canonicalPcmDuration(Source* source) {
    // Fast path only for a conventional 44-byte header plus interleaved
    // 16-bit PCM. Any other RIFF layout or codec goes through MF as before.
    const auto length = source->Length();
    BYTE header[44];
    if (length < sizeof(header) + 2) return 0;
    readAt(source, 0, header, sizeof(header));
    seek(source);
    const auto u16 = [&](UINT offset) { return UINT(header[offset]) | UINT(header[offset + 1]) << 8; };
    const auto u32 = [&](UINT offset) { return u16(offset) | u16(offset + 2) << 16; };
    if (std::memcmp(header, "RIFF", 4) || std::memcmp(header + 8, "WAVEfmt ", 8) ||
        std::memcmp(header + 36, "data", 4) || u32(4) != length - 8 ||
        u32(16) != 16 || u16(20) != 1 || u16(34) != 16 || u32(40) != length - sizeof(header)) return 0;
    const auto channels = u16(22), rate = u32(24), frame = u16(32), bytes = u32(40), perSecond = u32(28);
    if (channels < 1 || channels > 2 || rate < 8000 || rate > 192000 || frame != channels * 2 ||
        perSecond != rate * frame || bytes % frame) return 0;
    return ULONGLONG(bytes) * 10000000 / perSecond;
}

void probeOrPoster(const wchar_t* path, std::wstring_view ext, const wchar_t* output, const wchar_t* staged, bool seekCover) {
    auto source = openLocal(path, 128ull << 20);
    if (source->Length() > (128ull << 20)) throw Limit::Bytes;
    if (output && ext == L"wav") {
        const auto duration = canonicalPcmDuration(source.Get());
        if (duration >= 10000) {
            if (staged) stagePlayback(path, staged);
            std::printf("{\"playable\":true,\"durationMs\":%llu,\"width\":0,\"height\":0}\n", duration / 10000);
            return;
        }
    }
    const auto mime = mediaMime(source.Get(), ext);
    const bool video = videoExtension(ext), fallback = video && output;
    Foundation media;
    auto reader = sourceReader(source.Get(), ext, mime, fallback, true);
    Size dimensions{};
    ULONGLONG duration = 0;
    bool decoderRejected = false;
    if (!playable(reader.Get(), video, dimensions, duration, fallback, decoderRejected)) {
        require(fallback);
        ComPtr<IStream> bytes;
        check(CreateStreamOnHGlobal(nullptr, TRUE, &bytes));
        ComPtr<IWICImagingFactory> wic;
        check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
        const auto result = renderPoster(wic.Get(), reader, bytes.Get(), nullptr, -1, decoderRejected);
        publish(bytes.Get(), output);
        std::printf("{\"poster\":true,\"width\":%u,\"height\":%u,\"imageWidth\":%u,\"imageHeight\":%u,\"format\":\"jpg\"}\n",
            result.full.w, result.full.h, result.output.w, result.output.h);
        return;
    }
    if (output && video && (seekCover || dimensions.w * dimensions.h > 3000000)) {
        // Use the already-negotiated decoder. Never start a second worker,
        // and don't turn a playable video into a notice if no still is available.
        Result cover{};
        bool published = false;
        try {
            ComPtr<IStream> bytes;
            check(CreateStreamOnHGlobal(nullptr, TRUE, &bytes));
            ComPtr<IWICImagingFactory> wic;
            check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
            cover = renderPoster(wic.Get(), reader, bytes.Get(), nullptr, -1, false, true);
            publish(bytes.Get(), output);
            published = true;
        } catch (HRESULT) {
            // Do not catch resource-limit failures. Validated staging is
            // performed outside this block so an I/O failure is not retried.
        }
        if (published) {
            if (staged) stagePlayback(path, staged);
            std::printf("{\"playable\":true,\"cover\":true,\"durationMs\":%llu,\"width\":%u,\"height\":%u,"
                "\"imageWidth\":%u,\"imageHeight\":%u,\"format\":\"jpg\"}\n",
                duration / 10000, cover.full.w, cover.full.h, cover.output.w, cover.output.h);
            return;
        }
    }
    reader.Reset();
    if (staged) stagePlayback(path, staged);
    if (output) std::fputs("{\"playable\":true,", stdout);
    else std::fputc('{', stdout);
    std::printf("\"durationMs\":%llu,\"width\":%u,\"height\":%u}\n", duration / 10000, dimensions.w, dimensions.h);
}

// System bsdtar uses this same inbox library, but its CLI does not enable the
// raw format. Enable only the known compression filter and a single raw entry.
struct RawArchiveInput { IStream* source; BYTE bytes[65536]; };
ptrdiff_t readArchiveBytes(void*, void* context, const void** buffer) {
    auto& input = *static_cast<RawArchiveInput*>(context);
    ULONG count = 0;
    if (FAILED(input.source->Read(input.bytes, sizeof(input.bytes), &count))) return -1;
    *buffer = input.bytes;
    return count;
}

template<class T> T archiveExport(HMODULE module, const char* symbol) {
    const auto address = GetProcAddress(module, symbol);
    require(address != nullptr);
    T function;
    static_assert(sizeof(function) == sizeof(address));
    std::memcpy(&function, &address, sizeof(address));
    return function;
}

void rawArchive(const wchar_t* path, std::wstring_view format) {
    const char* filter = format == L"gz" ? "archive_read_support_filter_gzip" :
        format == L"bz2" ? "archive_read_support_filter_bzip2" :
        format == L"xz" ? "archive_read_support_filter_xz" : nullptr;
    require(filter != nullptr);
    const auto module = LoadLibraryExW(L"archiveint.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) throw Limit::Unsupported;
    using Unary = int(*)(void*);
    const auto create = archiveExport<void*(*)()>(module, "archive_read_new");
    const auto finish = archiveExport<Unary>(module, "archive_read_free");
    const auto open = archiveExport<int(*)(void*, void*, void*, decltype(&readArchiveBytes), void*)>(module, "archive_read_open");
    const auto next = archiveExport<int(*)(void*, void**)>(module, "archive_read_next_header");
    const auto read = archiveExport<ptrdiff_t(*)(void*, void*, size_t)>(module, "archive_read_data");
    auto source = openLocal(path, maxImageBytes);
    RawArchiveInput input{source.Get(), {}};
    const std::unique_ptr<void, Unary> archive(create(), finish);
    require(bool(archive));
    require(archiveExport<Unary>(module, filter)(archive.get()) == 0);
    require(archiveExport<Unary>(module, "archive_read_support_format_raw")(archive.get()) == 0);
    require(archiveExport<Unary>(module, "archive_read_support_format_empty")(archive.get()) == 0);
    require(open(archive.get(), &input, nullptr, readArchiveBytes, nullptr) == 0);
    require(archiveExport<Unary>(module, "archive_filter_count")(archive.get()) == 2);
    void* row = nullptr;
    const int header = next(archive.get(), &row);
    if (header == 1) return; // ARCHIVE_EOF: empty input after decompression.
    require(header == 0);
    checkWin(_setmode(_fileno(stdout), _O_BINARY) != -1);
    BYTE bytes[65536];
    size_t total = 0;
    for (;;) {
        const auto count = read(archive.get(), bytes, sizeof(bytes));
        require(count >= 0 && static_cast<size_t>(count) <= sizeof(bytes));
        if (!count) break;
        total += static_cast<size_t>(count);
        if (total > maxImageBytes) throw Limit::Bytes;
        require(std::fwrite(bytes, 1, static_cast<size_t>(count), stdout) == static_cast<size_t>(count));
    }
    require(next(archive.get(), &row) == 1 && std::fflush(stdout) == 0);
}
}

#include "VideoFrameSession.inl"

static int runMedia(int argc, wchar_t** argv) {
    if (argc < 4) return 2;
    const std::wstring_view mode(argv[1]);
    if (mode == L"video-frame-session") {
        if ((argc != 5 && argc != 6) || std::wstring_view(argv[3]) != L"--ext" ||
            (argc == 6 && std::wstring_view(argv[5]) != L"--large-frame")) return 2;
        const std::wstring_view input(argv[2]), marker(L":flashpeek-frame-"), ext(argv[4]);
        const auto at = input.rfind(marker);
        if (at == std::wstring_view::npos) return runFrameSession(argv[2], argv[4], argc == 6);
        const auto generation = input.substr(at + marker.size());
        if (generation.size() != frameGenerationChars + 1 + ext.size() || generation[frameGenerationChars] != L'.' ||
            generation.substr(frameGenerationChars + 1) != ext) return 2;
        frameGeneration = generation.substr(0, frameGenerationChars);
        const std::wstring path(input.substr(0, at));
        return runFrameSession(path.c_str(), ext, argc == 6);
    }
    const bool combined = mode == L"probe-or-poster";
    if (!combined && mode != L"jpeg" && mode != L"png" && mode != L"poster" && mode != L"pdf" &&
        mode != L"pdf-lease" && mode != L"pdf-text" && mode != L"probe" && mode != L"archive-raw" && mode != L"stage-playback" && mode != L"stage-playback-verified" &&
        mode != L"raw" && mode != L"font" && mode != L"video-frame" && !extendedMode(mode)) return 2;
    UINT page = mode == L"pdf-text" ? 0 : 1;
    FrameInfo frame;
    bool largeFrame = false;
    FontInfo font;
    std::wstring_view posterExt = L"mp4"; // Original standalone helper invocation.
    if (combined) {
        if ((argc != 6 && argc != 7 && argc != 8) || std::wstring_view(argv[4]) != L"--ext" ||
            (argc == 7 && std::wstring_view(argv[6]) != L"--cover") ||
            (argc == 8 && std::wstring_view(argv[6]) != L"--stage")) return 2;
        posterExt = argv[5];
    } else if (mode == L"video-frame") {
        if (argc < 8 || argc > 10 || std::wstring_view(argv[4]) != L"--ext" ||
            std::wstring_view(argv[6]) != L"--position-ms" || !argv[7][0]) return 2;
        posterExt = argv[5];
        frame.positionMs = 0;
        for (const auto c : std::wstring_view(argv[7])) {
            if (c < L'0' || c > L'9' || frame.positionMs > (604800000 - (c - L'0')) / 10) return 2;
            frame.positionMs = frame.positionMs * 10 + c - L'0';
        }
        for (int i = 8; i < argc; ++i) {
            const std::wstring_view opt(argv[i]);
            if (opt == L"--copy" && !frame.copy) frame.copy = true;
            else if (opt == L"--large-frame" && !largeFrame) largeFrame = true;
            else return 2;
        }
    } else if (mode == L"poster" && argc == 6 && std::wstring_view(argv[4]) == L"--ext") posterExt = argv[5];
    else if (argc != 4) {
        if ((mode != L"pdf" && mode != L"pdf-text") || argc != 6 || std::wstring_view(argv[4]) != L"--page") return 2;
        page = 0;
        for (const auto c : std::wstring_view(argv[5])) {
            if (c < L'0' || c > L'9' || page > (static_cast<UINT>(INT_MAX) - (c - L'0')) / 10) return 2;
            page = page * 10 + (c - L'0');
        }
        if (!page) return 2;
    }
    try {
        if (mode == L"stage-playback" || mode == L"stage-playback-verified") {
            const File job(startLimits(48ull << 20, 6000));
            BYTE digest[32];
            const bool verify = mode == L"stage-playback-verified";
            stagePlayback(argv[2], argv[3], verify ? digest : nullptr);
            if (verify) {
                std::fputs("{\"sha256\":\"", stdout);
                for (auto byte : digest) std::printf("%02x", unsigned(byte));
                std::puts("\"}");
            } else std::puts("{}");
            return 0;
        }
        const DWORD milliseconds = combined && argc == 8 ? 6000 : (combined || mode == L"probe") ? 3500 : mode == L"poster" ? 1250 :
            mode == L"video-frame" ? (largeFrame ? 3200 : 1100) : 5000;
        const File job(startLimits((combined || mode == L"poster" || mode == L"probe" || mode == L"video-frame" ||
            mode == L"raw" ? 256ull : 160ull) << 20, milliseconds));
        ComApartment apartment;
        if (combined || mode == L"probe") {
            probeOrPoster(argv[2], combined ? posterExt : std::wstring_view(argv[3]),
                combined ? argv[3] : nullptr, combined && argc == 8 ? argv[7] : nullptr, combined && argc == 7);
            return 0;
        }
        if (mode == L"archive-raw") {
            rawArchive(argv[2], argv[3]);
            return 0;
        }
        if (mode == L"pdf-lease") {
            auto source = openLocal(argv[2], maxImageBytes * 4);
            if (source->Length() > maxImageBytes) throw Limit::Bytes;
            ComPtr<IWICImagingFactory> wic;
            check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
            servePdf(source.Get(), [&](PdfRaster raster, UINT number) {
                ComPtr<IStream> bytes;
                check(CreateStreamOnHGlobal(nullptr, TRUE, &bytes));
                const auto r = encodePdf(wic.Get(), bytes.Get(), raster);
                publish(bytes.Get(), argv[3]);
                STATSTG stat{};
                check(bytes->Stat(&stat, STATFLAG_NONAME));
                std::printf("{\"width\":%u,\"height\":%u,\"imageWidth\":%u,\"imageHeight\":%u,"
                    "\"format\":\"%s\",\"pageCount\":%u,\"page\":%u,\"imageBytes\":%llu}\n",
                    r.full.w, r.full.h, r.output.w, r.output.h, r.format, r.pageCount, number, stat.cbSize.QuadPart);
                require(!std::fflush(stdout));
            });
            return 0;
        }
        if (mode == L"pdf-text") {
            auto source = openLocal(argv[2], maxImageBytes * 4);
            if (source->Length() > maxImageBytes) throw Limit::Bytes;
            const auto status = extractPdfText(source.Get(), argv[3], page);
            std::printf("{\"status\":\"%s\"}\n", status);
            return 0;
        }
        ComPtr<IStream> bytes;
        check(CreateStreamOnHGlobal(nullptr, TRUE, &bytes));
        Result result{};
        {
            ComPtr<IWICImagingFactory> wic;
            check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
            result = mode == L"font" ? fontPreview(wic.Get(), argv[2], bytes.Get(), font) :
                mode == L"poster" || mode == L"video-frame" ?
                    poster(wic.Get(), argv[2], bytes.Get(), posterExt, mode == L"video-frame" ? &frame : nullptr,
                        largeFrame ? job.handle : nullptr) :
                image(wic.Get(), argv[2], bytes.Get(), mode, job.handle, page);
        }
        // Codecs are released before publishing. A stopped worker cannot leave a partial file.
        publish(bytes.Get(), argv[3]);
        std::printf("{\"width\":%u,\"height\":%u,\"imageWidth\":%u,\"imageHeight\":%u",
            result.full.w, result.full.h, result.output.w, result.output.h);
        std::printf(",\"format\":\"%s\"", result.format);
        if (result.stillOnly) std::printf(",\"stillOnly\":true");
        if (result.pageCount) {
            STATSTG stat{};
            check(bytes->Stat(&stat, STATFLAG_NONAME));
            std::printf(",\"pageCount\":%u,\"page\":%u,\"imageBytes\":%llu", result.pageCount, page, stat.cbSize.QuadPart);
        }
        if (mode == L"font") {
            std::printf(",\"font\":{\"name\":"); jsonString(font.name);
            std::printf(",\"family\":"); jsonString(font.family);
            std::printf(",\"weight\":%u,\"style\":\"%s\",\"hasCjk\":%s}",
                font.weight, font.style, font.hasCjk ? "true" : "false");
        }
        if (mode == L"video-frame") {
            require(frame.timestamp >= 0);
            std::printf(",\"frameTime100ns\":%lld", frame.timestamp);
            if (frame.next >= 0) std::printf(",\"nextPositionMs\":%lld", (frame.next + 9999) / 10000);
            if (frame.raster) std::printf(",\"clipboardStatus\":\"%s\"", copyDib(*frame.raster));
        }
        std::printf("}\n");
        return 0;
    } catch (Limit limit) {
        return static_cast<int>(limit);
    } catch (HRESULT hr) {
        std::fprintf(stderr, "FlashPeekMedia error %08lx\n", static_cast<unsigned long>(hr));
        // MF can omit an unsupported track entirely, so INVALIDSTREAMNUMBER
        // does not prove the container is audio-only. Never stage it as video.
        if (combined && videoExtension(posterExt) && (hr == MF_E_INVALIDSTREAMNUMBER ||
            hr == MF_E_TOPO_CODEC_NOT_FOUND || hr == MF_E_INVALIDMEDIATYPE ||
            hr == MF_E_UNSUPPORTED_BYTESTREAM_TYPE)) return 7;
        if (hr == STG_E_READFAULT) return static_cast<int>(Limit::Bytes);
    } catch (...) {}
    return 1;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;
    // The CRT initializes stdout/stderr from STARTUPINFO's inherited handles
    // even for a GUI executable. In particular, don't attach to any console.
    const int result = runMedia(argc, argv);
    LocalFree(argv);
    return result;
}
