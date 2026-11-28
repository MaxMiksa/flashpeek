#include "MediaSupport.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <cstdio>
#include <vector>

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
    ULONGLONG length = 0;
    File file(openLocalDisk(path, length));
    ComPtr<Source> source;
    source.Attach(new Source(file.handle, length, budget));
    file.handle = INVALID_HANDLE_VALUE;
    return source;
}

WICBitmapTransformOptions jpegOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) return WICBitmapTransformRotate0;
    PROPVARIANT value{};
    const HRESULT hr = reader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &value);
    const USHORT orientation = SUCCEEDED(hr) && value.vt == VT_UI2 ? value.uiVal : 1;
    PropVariantClear(&value);
    return exifOrientation(orientation);
}

Result encode(IWICImagingFactory* wic, ComPtr<IWICBitmapSource> bitmap, Size full, IStream* output,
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
    ComPtr<IWICBitmapEncoder> encoder;
    check(wic->CreateEncoder(jpeg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &encoder));
    check(encoder->Initialize(output, WICBitmapEncoderNoCache));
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
    return {full, target};
}

void staticPng(Source* source) {
    BYTE header[33]{};
    ULONG n = 0;
    check(source->Read(header, sizeof(header), &n));
    require(n == sizeof(header) && bigEndian(header) == 0x89504e47 && bigEndian(header + 4) == 0x0d0a1a0a &&
        bigEndian(header + 8) == 13 && bigEndian(header + 12) == 0x49484452);
    const Size full{bigEndian(header + 16), bigEndian(header + 20)};
    bounded(full);
    requireConventionalRaster(full);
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

Result image(IWICImagingFactory* wic, const wchar_t* path, IStream* output, std::wstring_view mode) {
    auto source = openLocal(path, maxImageBytes * 4);
    require(source->Length() <= maxImageBytes);
    if (mode == L"pdf") {
        const auto pdf = renderPdf(wic, source.Get(), source->Length());
        auto result = encode(wic, pdf.raster.bitmap, pdf.raster.size, output, false, pdf.raster.orientation);
        result.pageCount = pdf.pageCount;
        return result;
    }
    if (extendedMode(mode)) {
        const auto raster = decodeExtended(wic, source.Get(), source->Length(), mode);
        return encode(wic, raster.bitmap, raster.size, output, false, raster.orientation);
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
    const Size target = bounded(full);
    const auto orientation = jpeg ? jpegOrientation(frame.Get()) : WICBitmapTransformRotate0;
    auto bitmap = jpeg ? jpegReduced(wic, frame.Get(), full, target) : ComPtr<IWICBitmapSource>();
    if (!bitmap) {
        requireConventionalRaster(full);
        bitmap = frame;
    }
    return encode(wic, bitmap, full, output, jpeg, orientation);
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

Result poster(IWICImagingFactory* wic, const wchar_t* path, IStream* output) {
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
    requireConventionalRaster(full);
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
    requireConventionalRaster(full);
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
    return encode(wic, bitmap, visible, output, false, transform);
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 4) return 2;
    const std::wstring_view mode(argv[1]);
    if (mode != L"jpeg" && mode != L"png" && mode != L"poster" && mode != L"pdf" && !extendedMode(mode)) return 2;
    try {
        // Media Foundation uses a separate, established video pipeline.
        startLimits(mode != L"poster");
        ComPtr<IStream> bytes;
        Result result{};
        {
            ComApartment apartment;
            ComPtr<IWICImagingFactory> wic;
            check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
            check(CreateStreamOnHGlobal(nullptr, TRUE, &bytes));
            result = mode == L"poster" ? poster(wic.Get(), argv[2], bytes.Get()) :
                image(wic.Get(), argv[2], bytes.Get(), mode);
        }
        // Codec and apartment teardown completes before anything goes to disk.
        publish(bytes.Get(), argv[3]);
        std::printf("{\"width\":%u,\"height\":%u,\"imageWidth\":%u,\"imageHeight\":%u",
            result.full.w, result.full.h, result.output.w, result.output.h);
        if (result.pageCount) std::printf(",\"pageCount\":%u", result.pageCount);
        std::printf("}\n");
        return 0;
    } catch (HRESULT hr) {
        std::fprintf(stderr, "Preview media error %08lx\n", static_cast<unsigned long>(hr));
    } catch (...) {}
    return 1;
}
