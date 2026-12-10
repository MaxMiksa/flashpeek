#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <string_view>
#include <memory>
#include <functional>

namespace preview_media {
using Microsoft::WRL::ComPtr;
inline constexpr UINT maxSide = 2048, maxPixels = 3000000;
inline constexpr UINT maxSourceSide = 12000, maxSourcePixels = 50000000, maxRasterPixels = 12000000;
inline constexpr ULONGLONG maxImageBytes = 32ull << 20, maxOutputBytes = 12ull << 20;

inline void check(HRESULT hr) { if (FAILED(hr)) throw hr; }
inline void require(bool condition) { if (!condition) throw E_INVALIDARG; }
inline void checkWin(BOOL ok) { if (!ok) throw HRESULT_FROM_WIN32(GetLastError()); }

enum class Limit { Pixels = 3, Bytes = 4, Unsupported = 5, Codec = 6 };
enum class Orientation { normal = 1, mirror, halfTurn, flip, transpose, clockwise, transverse, counterclockwise };
inline Orientation exifOrientation(UINT value) {
    return value >= 1 && value <= 8 ? static_cast<Orientation>(value) : Orientation::normal;
}

struct Size { UINT w, h; };
inline bool conventionalRaster(Size source) {
    return source.w <= 8192 && source.h <= 8192 && source.w * source.h <= maxRasterPixels;
}
inline Size bounded(Size source, bool wide = false) {
    require(source.w && source.h);
    if (wide ? (source.w > maxSourceSide || source.h > maxSourceSide ||
        source.w * source.h > maxSourcePixels) : !conventionalRaster(source)) throw Limit::Pixels;
    const double scale = std::min({1., double(maxSide) / std::max(source.w, source.h),
        std::sqrt(double(maxPixels) / (source.w * source.h))});
    return {std::max(1u, static_cast<UINT>(source.w * scale)),
        std::max(1u, static_cast<UINT>(source.h * scale))};
}

struct Result { Size full, output; const char* format; UINT pageCount = 0; bool stillOnly = false; };
struct DecodedRaster {
    ComPtr<IWICBitmapSource> bitmap;
    Size size;
    Orientation orientation = Orientation::normal;
    bool stillOnly = false;
};

template<class WriteRows>
void encodeRows(IWICImagingFactory* wic, IStream* output, Size target, bool jpeg, bool alpha,
    float jpegQuality, WriteRows write) {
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
    write(frame.Get());
    check(frame->Commit());
    check(encoder->Commit());
}

struct BitmapWrite {
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICBitmapLock> lock;
    UINT stride = 0, length = 0;
    BYTE* bytes = nullptr;

    BitmapWrite(IWICImagingFactory* wic, Size size, REFWICPixelFormatGUID format) {
        check(wic->CreateBitmap(size.w, size.h, format, WICBitmapCacheOnLoad, &bitmap));
        const WICRect rect{0, 0, static_cast<INT>(size.w), static_cast<INT>(size.h)};
        check(bitmap->Lock(&rect, WICBitmapLockWrite, &lock));
        check(lock->GetStride(&stride));
        check(lock->GetDataPointer(&length, &bytes));
    }
};

struct File {
    HANDLE handle;
    explicit File(HANDLE value) : handle(value) {}
    ~File() { if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};

inline void seek(IStream* stream, ULONGLONG at = 0) {
    LARGE_INTEGER offset{};
    offset.QuadPart = static_cast<LONGLONG>(at);
    check(stream->Seek(offset, STREAM_SEEK_SET, nullptr));
}
inline void readExact(IStream* stream, void* bytes, ULONG size) {
    ULONG read = 0;
    check(stream->Read(bytes, size, &read));
    require(read == size);
}
inline void copyBytes(IStream* input, IStream* output, ULONGLONG count) {
    BYTE buffer[16384];
    while (count) {
        const auto n = static_cast<ULONG>(std::min<ULONGLONG>(count, sizeof(buffer)));
        readExact(input, buffer, n);
        ULONG written = 0;
        check(output->Write(buffer, n, &written));
        require(written == n);
        count -= n;
    }
}
// Return a seekable memory stream positioned just after the copied prefix.
inline ComPtr<IStream> copyPrefix(IStream* input, ULONGLONG count) {
    ComPtr<IStream> copy;
    check(CreateStreamOnHGlobal(nullptr, TRUE, &copy));
    ULARGE_INTEGER size{};
    size.QuadPart = count;
    check(copy->SetSize(size));
    seek(input);
    copyBytes(input, copy.Get(), count);
    return copy;
}
inline UINT bigEndian(const BYTE* bytes) {
    return (UINT(bytes[0]) << 24) | (UINT(bytes[1]) << 16) | (UINT(bytes[2]) << 8) | bytes[3];
}

HANDLE openLocalDisk(const wchar_t* path, ULONGLONG& length, bool sequential = false);
HANDLE startLimits(SIZE_T memory, DWORD milliseconds = 5000);
void stagePlayback(const wchar_t* source, const wchar_t* output, BYTE* digest = nullptr);
void limitMemory(HANDLE job, SIZE_T bytes);
// bytes is the completed CreateStreamOnHGlobal result, not an input stream.
void publish(IStream* bytes, const wchar_t* output, const std::function<void()>& beforeCommit = {});
ComPtr<IWICBitmapSource> jpegReduced(IWICImagingFactory* wic, IWICBitmapFrameDecode* frame, Size full, Size target);
bool extendedMode(std::wstring_view mode);
DecodedRaster decodeExtended(IWICImagingFactory* wic, IStream* source, ULONGLONG length, std::wstring_view mode);
void servePdf(IWICImagingFactory* wic, IStream* source, const wchar_t* output);
Result renderPdf(IWICImagingFactory* wic, IStream* source, IStream* output, UINT pageNumber);
const char* extractPdfText(IStream* source, const wchar_t* output, UINT page);
}
