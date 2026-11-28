#define NOMINMAX
#include <windows.h>
#include <wincodec.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace {
constexpr UINT maxSide = 2048, maxPixels = 3000000, maxSourcePixels = 12000000;
constexpr ULONGLONG maxImageBytes = 12ull << 20, maxVideoRead = 48ull << 20;

void check(HRESULT hr) { if (FAILED(hr)) throw hr; }
void require(bool condition) { if (!condition) throw E_INVALIDARG; }
enum class Limit { Pixels = 3, Bytes = 4 };

struct File {
    HANDLE handle;
    explicit File(HANDLE value) : handle(value) {}
    ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};

// Media Foundation gets a seekable handle, not a URL it can reopen or resolve.
// Keep every read on that handle and cap decoder read-ahead across all seeks.
class Source final : public IStream {
    File file;
    ULONGLONG size, budget;
    LONG refs = 1;
    SRWLOCK lock = SRWLOCK_INIT;
    struct Lock {
        SRWLOCK* lock;
        explicit Lock(SRWLOCK& value) : lock(&value) { AcquireSRWLockExclusive(lock); }
        ~Lock() { ReleaseSRWLockExclusive(lock); }
    };
public:
    Source(HANDLE handle, ULONGLONG length, ULONGLONG limit)
        : file(handle), size(length), budget(limit) {}
    ULONGLONG Length() const { return size; }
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
        Lock guard(lock);
        if (read) *read = 0;
        if (!count) return S_OK;
        if (count > budget) return STG_E_READFAULT;
        DWORD done = 0;
        if (!ReadFile(file.handle, buffer, count, &done, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
        budget -= done;
        if (read) *read = done;
        return done == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* position) override {
        Lock guard(lock);
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        LARGE_INTEGER at{};
        if (!SetFilePointerEx(file.handle, move, &at, origin)) return HRESULT_FROM_WIN32(GetLastError());
        if (position) position->QuadPart = static_cast<ULONGLONG>(at.QuadPart);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* out, DWORD) override {
        if (!out) return E_POINTER;
        *out = {};
        out->type = STGTY_STREAM;
        out->cbSize.QuadPart = size;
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
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }
};

ComPtr<Source> openLocal(const wchar_t* path, ULONGLONG budget) {
    const std::wstring input(path);
    require(input.size() >= 4 && input[1] == L':' && input[2] == L'\\' &&
        input.find(L':', 2) == std::wstring::npos);
    const auto drive = GetDriveTypeW(input.substr(0, 3).c_str());
    require(drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_CDROM || drive == DRIVE_RAMDISK);
    const DWORD attributes = GetFileAttributesW(path);
    constexpr DWORD rejected = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT |
        FILE_ATTRIBUTE_OFFLINE | 0x00440000;
    require(attributes != INVALID_FILE_ATTRIBUTES && !(attributes & rejected));
    File file(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_RANDOM_ACCESS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    require(file.handle != INVALID_HANDLE_VALUE && GetFileType(file.handle) == FILE_TYPE_DISK);
    BY_HANDLE_FILE_INFORMATION info{};
    require(GetFileInformationByHandle(file.handle, &info) && !(info.dwFileAttributes & rejected));
    std::vector<wchar_t> resolved(input.size() + 6);
    const DWORD len = GetFinalPathNameByHandleW(file.handle, resolved.data(),
        static_cast<DWORD>(resolved.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    require(len == input.size() + 4 && _wcsnicmp(resolved.data(), L"\\\\?\\", 4) == 0 &&
        _wcsicmp(resolved.data() + 4, path) == 0);
    LARGE_INTEGER length{};
    require(GetFileSizeEx(file.handle, &length) && length.QuadPart > 0);
    ComPtr<Source> source;
    source.Attach(new Source(file.handle, static_cast<ULONGLONG>(length.QuadPart), budget));
    file.handle = INVALID_HANDLE_VALUE;
    return source;
}

struct Size { UINT w, h; };
Size bounded(Size source) {
    require(source.w && source.h);
    if (source.w > 8192 || source.h > 8192 || source.w * source.h > maxSourcePixels) throw Limit::Pixels;
    const double scale = std::min({1., double(maxSide) / std::max(source.w, source.h),
        std::sqrt(double(maxPixels) / (source.w * source.h))});
    return {std::max(1u, static_cast<UINT>(source.w * scale)),
        std::max(1u, static_cast<UINT>(source.h * scale))};
}

// EXIF describes where stored pixels belong in display coordinates.
enum class Orientation { normal = 1, mirror, halfTurn, flip, transpose, clockwise, transverse, counterclockwise };
bool swapsAxes(Orientation orientation) { return orientation >= Orientation::transpose; }

Orientation jpegOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) return Orientation::normal;
    PROPVARIANT value{};
    const HRESULT hr = reader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &value);
    const USHORT orientation = SUCCEEDED(hr) && value.vt == VT_UI2 ? value.uiVal : 1;
    PropVariantClear(&value);
    return orientation >= 1 && orientation <= 8 ? static_cast<Orientation>(orientation) : Orientation::normal;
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
    const UINT stride = (w * 3u + 3u) & ~3u;
    std::vector<BYTE> pixels(stride * h);
    if (FAILED(transform->CopyPixels(nullptr, w, h, &format, WICBitmapTransformRotate0,
        stride, static_cast<UINT>(pixels.size()), pixels.data()))) return {};
    ComPtr<IWICBitmap> decoded;
    check(wic->CreateBitmapFromMemory(w, h, format, stride, static_cast<UINT>(pixels.size()), pixels.data(), &decoded));
    return decoded;
}

void encode(IWICImagingFactory* wic, Raster& raster, Size full, const wchar_t* output,
    bool jpeg, Orientation orientation) {
    if (swapsAxes(orientation)) std::swap(full.w, full.h);
    const Size target = raster.size;
    ComPtr<IWICStream> stream;
    check(wic->CreateStream(&stream));
    check(stream->InitializeFromFilename(output, GENERIC_WRITE));
    ComPtr<IWICBitmapEncoder> encoder;
    check(wic->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &encoder));
    check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> properties;
    check(encoder->CreateNewFrame(&frame, &properties));
    if (jpeg && properties) {
        PROPBAG2 property{};
        wchar_t quality[] = L"ImageQuality";
        property.pstrName = quality;
        VARIANT value{};
        value.vt = VT_R4;
        value.fltVal = .92f;
        check(properties->Write(1, &property, &value));
    }
    check(frame->Initialize(properties.Get()));
    check(frame->SetSize(target.w, target.h));
    WICPixelFormatGUID format = jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
    check(frame->SetPixelFormat(&format));
    require(format == (jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA));
    check(frame->WritePixels(target.h, raster.stride, static_cast<UINT>(raster.pixels.size()), raster.pixels.data()));
    check(frame->Commit());
    check(encoder->Commit());
    std::printf("{\"width\":%u,\"height\":%u,\"imageWidth\":%u,\"imageHeight\":%u}\n",
        full.w, full.h, target.w, target.h);
}

UINT bigEndian(const BYTE* bytes) {
    return (UINT(bytes[0]) << 24) | (UINT(bytes[1]) << 16) | (UINT(bytes[2]) << 8) | bytes[3];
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
        require(size <= length - at - 12 && type != 0x6163544c && type != 0x6663544c && type != 0x66644154);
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

Raster imageRaster(IWICImagingFactory* wic, ComPtr<IWICBitmapSource> bitmap, Size target, bool jpeg,
    Orientation orientation) {
    const auto& format = jpeg ? GUID_WICPixelFormat24bppBGR : GUID_WICPixelFormat32bppBGRA;
    Size actual{};
    check(bitmap->GetSize(&actual.w, &actual.h));
    if (actual.w != target.w || actual.h != target.h) {
        bitmap = convert(wic, bitmap.Get(), jpeg ? format : GUID_WICPixelFormat32bppPBGRA);
        ComPtr<IWICBitmapScaler> scaler;
        check(wic->CreateBitmapScaler(&scaler));
        check(scaler->Initialize(bitmap.Get(), target.w, target.h, WICBitmapInterpolationModeFant));
        bitmap = scaler;
    }
    bitmap = convert(wic, bitmap.Get(), format);
    const UINT channels = jpeg ? 3u : 4u;
    Raster pixels(target, channels);
    // A single full-rectangle CopyPixels is valid even for odd, subsampled JPEGs.
    check(bitmap->CopyPixels(nullptr, pixels.stride, static_cast<UINT>(pixels.pixels.size()), pixels.pixels.data()));
    if (orientation == Orientation::normal) return pixels;
    const Transform transform(target, orientation, channels);
    Raster result(transform.size, channels);
    for (UINT y = 0; y < target.h; ++y)
        for (UINT x = 0; x < target.w; ++x)
            std::copy_n(pixels.pixels.data() + y * pixels.stride + x * channels, channels,
                result.pixels.data() + transform.offset(x, y));
    return result;
}

void image(IWICImagingFactory* wic, const wchar_t* path, const wchar_t* output, bool jpeg) {
    auto source = openLocal(path, maxImageBytes * 4);
    if (source->Length() > maxImageBytes) throw Limit::Bytes;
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
    Size target = bounded(full);
    const auto orientation = jpeg ? jpegOrientation(frame.Get()) : Orientation::normal;
    auto bitmap = jpeg && (target.w != full.w || target.h != full.h) ?
        jpegFast(wic, frame.Get(), full, target) : ComPtr<IWICBitmapSource>();
    if (bitmap) {
        Size native{};
        check(bitmap->GetSize(&native.w, &native.h));
        if ((native.w < target.w || native.h < target.h) &&
            native.w <= maxSide && native.h <= maxSide && native.w * native.h <= maxPixels) target = native;
    } else bitmap = frame;
    auto raster = imageRaster(wic, bitmap, target, jpeg, orientation);
    encode(wic, raster, full, output, jpeg, orientation);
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

Raster videoRaster(IMFMediaBuffer* buffer, IMFMediaType* type, Size full, WICRect crop,
    Size target, Orientation orientation) {
    UINT stride = MFGetAttributeUINT32(type, MF_MT_DEFAULT_STRIDE, full.w);
    require(stride <= 65536);
    const FrameLock lock(buffer, static_cast<LONG>(stride));
    const UINT uvWidth = (full.w + 1) / 2, uvHeight = (full.h + 1) / 2;
    require(lock.scan && lock.base && lock.pitch >= static_cast<LONG>(uvWidth * 2) && lock.pitch <= 65536);
    const auto offset = reinterpret_cast<UINT_PTR>(lock.scan) - reinterpret_cast<UINT_PTR>(lock.base);
    const auto pitch = static_cast<UINT>(lock.pitch);
    require(offset <= lock.length && ULONGLONG(pitch) * (full.h + uvHeight - 1) + uvWidth * 2 <= lock.length - offset);
    const BYTE* uv = lock.scan + pitch * full.h;
    const auto siting = MFGetAttributeUINT32(type, MF_MT_VIDEO_CHROMA_SITING, MFVideoChromaSubsampling_MPEG2);
    const auto xs = samples(target.w, crop.X, crop.Width, full.w, 1, 0);
    const auto ys = samples(target.h, crop.Y, crop.Height, full.h, 1, 0);
    const auto us = samples(target.w, crop.X, crop.Width, uvWidth, 2,
        siting & MFVideoChromaSubsampling_Horizontally_Cosited ? 0. : .5);
    const auto vs = samples(target.h, crop.Y, crop.Height, uvHeight, 2,
        siting & MFVideoChromaSubsampling_Vertically_Cosited ? 0. : .5);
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
            const int luma = cy * (sy.lerp(sx.lerp(top[sx.low], top[sx.high]),
                sx.lerp(bottom[sx.low], bottom[sx.high])) - (fullRange ? 0 : 16));
            const auto chroma = [&](UINT plane) {
                const UINT a = su.low * 2 + plane, b = su.high * 2 + plane;
                return sv.lerp(su.lerp(uvTop[a], uvTop[b]), su.lerp(uvBottom[a], uvBottom[b])) - 128;
            };
            const int u = chroma(0), v = chroma(1);
            auto* pixel = result.pixels.data() + transform.offset(x, y);
            pixel[0] = channel(luma + bu * u);
            pixel[1] = channel(luma - gu * u - gv * v);
            pixel[2] = channel(luma + rv * v);
        }
    }
    return result;
}

void poster(IWICImagingFactory* wic, const wchar_t* path, const wchar_t* output) {
    auto source = openLocal(path, maxVideoRead);
    BYTE header[12]{};
    check(source->Read(header, sizeof(header), nullptr));
    require(header[4] == 'f' && header[5] == 't' && header[6] == 'y' && header[7] == 'p');
    check(source->Seek({}, STREAM_SEEK_SET, nullptr));
    Foundation media;
    ComPtr<IMFByteStream> bytes;
    check(MFCreateMFByteStreamOnStreamEx(source.Get(), &bytes));
    ComPtr<IMFAttributes> streamInfo;
    if (SUCCEEDED(bytes.As(&streamInfo)))
        check(streamInfo->SetString(MF_BYTESTREAM_CONTENT_TYPE, L"video/mp4"));
    ComPtr<IMFAttributes> options;
    check(MFCreateAttributes(&options, 2));
    check(options->SetUINT32(MF_LOW_LATENCY, TRUE));
    check(options->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE));
    ComPtr<IMFSourceReader> reader;
    check(MFCreateSourceReaderFromByteStream(bytes.Get(), options.Get(), &reader));
    constexpr DWORD video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    check(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE));
    check(reader->SetStreamSelection(video, TRUE));
    ComPtr<IMFMediaType> native;
    check(reader->GetNativeMediaType(video, 0, &native));
    GUID subtype{};
    check(native->GetGUID(MF_MT_SUBTYPE, &subtype));
    require(subtype == MFVideoFormat_H264 || subtype == MFVideoFormat_H264_ES);
    Size full{};
    check(MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &full.w, &full.h));
    bounded(full); // Reject oversized video before enabling the decoder.
    const Size original = full;
    const auto nativeArea = visibleArea(native.Get(), original);
    const UINT rotation = MFGetAttributeUINT32(native.Get(), MF_MT_VIDEO_ROTATION, 0);
    ComPtr<IMFMediaType> outputType;
    check(MFCreateMediaType(&outputType));
    check(outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    check(outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    check(reader->SetCurrentMediaType(video, nullptr, outputType.Get()));
    ComPtr<IMFSample> sample;
    for (int i = 0; i < 12 && !sample; ++i) {
        DWORD flags = 0;
        check(reader->ReadSample(video, 0, nullptr, &flags, nullptr, &sample));
        if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) break;
    }
    require(bool(sample));
    outputType.Reset();
    check(reader->GetCurrentMediaType(video, &outputType));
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
    const Size visible{static_cast<UINT>(crop.Width), static_cast<UINT>(crop.Height)};
    // MF reports how the stored frame has been rotated, counterclockwise.
    // Undo that rotation to recover the MP4 track's display orientation.
    const auto orientation = rotation == MFVideoRotationFormat_90 ? Orientation::clockwise :
        rotation == MFVideoRotationFormat_180 ? Orientation::halfTurn :
        rotation == MFVideoRotationFormat_270 ? Orientation::counterclockwise : Orientation::normal;
    auto raster = videoRaster(buffer.Get(), outputType.Get(), full, crop, bounded(visible), orientation);
    buffer.Reset();
    sample.Reset();
    reader.Reset();
    encode(wic, raster, visible, output, true, orientation);
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 4) return 2;
    const std::wstring mode(argv[1]);
    if (mode != L"jpeg" && mode != L"png" && mode != L"poster") return 2;
    // The host creates a unique local request directory before starting us.
    // Never overwrite a file when invoked directly, even on a successful decode.
    File reservation(CreateFileW(argv[3], GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (reservation.handle == INVALID_HANDLE_VALUE) return 2;
    CloseHandle(reservation.handle);
    reservation.handle = INVALID_HANDLE_VALUE;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) { DeleteFileW(argv[3]); return 1; }
    int result = 0;
    try {
        ComPtr<IWICImagingFactory> wic;
        check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
        if (mode == L"poster") poster(wic.Get(), argv[2], argv[3]);
        else image(wic.Get(), argv[2], argv[3], mode == L"jpeg");
    } catch (Limit limit) {
        result = static_cast<int>(limit);
    } catch (HRESULT hr) {
        std::fprintf(stderr, "Preview media error %08lx\n", static_cast<unsigned long>(hr));
        result = hr == STG_E_READFAULT ? static_cast<int>(Limit::Bytes) : 1;
    } catch (...) { result = 1; }
    CoUninitialize();
    if (result) DeleteFileW(argv[3]);
    return result;
}
