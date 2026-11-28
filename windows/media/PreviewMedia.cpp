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
    require(source.w && source.h && source.w <= 8192 && source.h <= 8192 &&
        source.w * source.h <= maxSourcePixels);
    const double scale = std::min({1., double(maxSide) / std::max(source.w, source.h),
        std::sqrt(double(maxPixels) / (source.w * source.h))});
    return {std::max(1u, static_cast<UINT>(source.w * scale)),
        std::max(1u, static_cast<UINT>(source.h * scale))};
}

WICBitmapTransformOptions jpegOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) return WICBitmapTransformRotate0;
    PROPVARIANT value{};
    const HRESULT hr = reader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &value);
    const USHORT orientation = SUCCEEDED(hr) && value.vt == VT_UI2 ? value.uiVal : 1;
    PropVariantClear(&value);
    constexpr WICBitmapTransformOptions orientations[] = {WICBitmapTransformRotate0, WICBitmapTransformRotate0,
        WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
        static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
        WICBitmapTransformRotate90,
        static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal),
        WICBitmapTransformRotate270};
    return orientation <= 8 ? orientations[orientation] : WICBitmapTransformRotate0;
}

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

void encode(IWICImagingFactory* wic, ComPtr<IWICBitmapSource> bitmap, Size full, const wchar_t* output,
    bool jpeg, WICBitmapTransformOptions orientation) {
    Size target = bounded(full);
    Size actual{};
    check(bitmap->GetSize(&actual.w, &actual.h));
    if (jpeg && (actual.w < target.w || actual.h < target.h) &&
        actual.w <= maxSide && actual.h <= maxSide && actual.w * actual.h <= maxPixels) target = actual;
    if (actual.w != target.w || actual.h != target.h) {
        if (!jpeg) {
            ComPtr<IWICFormatConverter> converter;
            check(wic->CreateFormatConverter(&converter));
            check(converter->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppPBGRA,
                WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
            bitmap = converter;
        }
        ComPtr<IWICBitmapScaler> scaler;
        check(wic->CreateBitmapScaler(&scaler));
        check(scaler->Initialize(bitmap.Get(), target.w, target.h, WICBitmapInterpolationModeFant));
        bitmap = scaler;
    }
    if (orientation != WICBitmapTransformRotate0) {
        ComPtr<IWICBitmapFlipRotator> rotate;
        check(wic->CreateBitmapFlipRotator(&rotate));
        check(rotate->Initialize(bitmap.Get(), orientation));
        bitmap = rotate;
        if (orientation & 1) { std::swap(full.w, full.h); std::swap(target.w, target.h); }
    }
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
    if (!jpeg && format != GUID_WICPixelFormat32bppBGRA) throw E_FAIL;
    check(frame->WriteSource(bitmap.Get(), nullptr));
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

void image(IWICImagingFactory* wic, const wchar_t* path, const wchar_t* output, bool jpeg) {
    auto source = openLocal(path, maxImageBytes * 4);
    require(source->Length() <= maxImageBytes);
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
    const Size target = bounded(full);
    const auto orientation = jpeg ? jpegOrientation(frame.Get()) : WICBitmapTransformRotate0;
    auto bitmap = jpeg ? jpegFast(wic, frame.Get(), full, target) : ComPtr<IWICBitmapSource>();
    if (!bitmap) bitmap = frame;
    encode(wic, bitmap, full, output, jpeg, orientation);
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
    check(MFCreateAttributes(&options, 1));
    check(options->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE));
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
    check(outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32));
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
    ComPtr<IMFMediaBuffer> buffer;
    check(sample->ConvertToContiguousBuffer(&buffer));
    LONG stride = 0;
    if (FAILED(outputType->GetUINT32(MF_MT_DEFAULT_STRIDE, reinterpret_cast<UINT*>(&stride))))
        check(MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, full.w, &stride));
    require(stride && stride >= -65536 && stride <= 65536);
    const DWORD step = static_cast<DWORD>(stride < 0 ? -stride : stride);
    require(step >= full.w * 4);
    auto crop = visibleArea(outputType.Get(), full);
    if (crop.Width == static_cast<INT>(full.w) && crop.Height == static_cast<INT>(full.h) &&
        full.w == original.w && full.h == original.h) crop = nativeArea;
    const Size visible{static_cast<UINT>(crop.Width), static_cast<UINT>(crop.Height)};
    const DWORD row = visible.w * 4;
    const DWORD required = step * (full.h - 1) + full.w * 4;
    BYTE* data = nullptr;
    DWORD length = 0;
    std::vector<BYTE> topDown(row * visible.h);
    check(buffer->Lock(&data, nullptr, &length));
    const bool valid = data && length >= required;
    if (valid)
        for (UINT y = 0; y < visible.h; ++y) {
            const UINT at = static_cast<UINT>(crop.Y) + y;
            std::copy_n(data + step * (stride < 0 ? full.h - 1 - at : at) + crop.X * 4,
                row, topDown.data() + row * y);
        }
    check(buffer->Unlock());
    require(valid);
    ComPtr<IWICBitmap> bitmap;
    check(wic->CreateBitmapFromMemory(visible.w, visible.h, GUID_WICPixelFormat32bppBGR, row,
        static_cast<UINT>(topDown.size()), topDown.data(), &bitmap));
    const auto transform = rotation == 90 ? WICBitmapTransformRotate90 : rotation == 180 ? WICBitmapTransformRotate180 :
        rotation == 270 ? WICBitmapTransformRotate270 : WICBitmapTransformRotate0;
    encode(wic, bitmap, visible, output, false, transform);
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
    } catch (HRESULT hr) {
        std::fprintf(stderr, "Preview media error %08lx\n", static_cast<unsigned long>(hr));
        result = 1;
    } catch (...) { result = 1; }
    CoUninitialize();
    if (result) DeleteFileW(argv[3]);
    return result;
}
