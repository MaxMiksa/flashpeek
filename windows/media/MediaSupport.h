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

namespace preview_media {
using Microsoft::WRL::ComPtr;
inline constexpr UINT maxSide = 2048, maxPixels = 3000000;
inline constexpr UINT maxSourceSide = 12000, maxSourcePixels = 50000000, maxRasterPixels = 12000000;
inline constexpr ULONGLONG maxImageBytes = 32ull << 20, maxOutputBytes = 12ull << 20;

inline void check(HRESULT hr) { if (FAILED(hr)) throw hr; }
inline void require(bool condition) { if (!condition) throw E_INVALIDARG; }
inline void checkWin(BOOL ok) { if (!ok) throw HRESULT_FROM_WIN32(GetLastError()); }

struct Size { UINT w, h; };
inline Size bounded(Size source) {
    require(source.w && source.h && source.w <= maxSourceSide && source.h <= maxSourceSide &&
        source.w * source.h <= maxSourcePixels);
    const double scale = std::min({1., double(maxSide) / std::max(source.w, source.h),
        std::sqrt(double(maxPixels) / (source.w * source.h))});
    return {std::max(1u, static_cast<UINT>(source.w * scale)),
        std::max(1u, static_cast<UINT>(source.h * scale))};
}
inline void requireConventionalRaster(Size source) {
    require(source.w <= 8192 && source.h <= 8192 && source.w * source.h <= maxRasterPixels);
}

struct Result { Size full, output; UINT pageCount = 0; };
struct Raster {
    ComPtr<IWICBitmapSource> bitmap;
    Size size;
    WICBitmapTransformOptions orientation = WICBitmapTransformRotate0;
};
struct PdfRaster { Raster raster; UINT pageCount; };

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

HANDLE openLocalDisk(const wchar_t* path, ULONGLONG& length);
void startLimits(bool capMemory);
void publish(IStream* bytes, const wchar_t* output);
ComPtr<IWICBitmapSource> jpegReduced(IWICImagingFactory* wic, IWICBitmapFrameDecode* frame, Size full, Size target);
WICBitmapTransformOptions exifOrientation(UINT value);
bool extendedMode(std::wstring_view mode);
Raster decodeExtended(IWICImagingFactory* wic, IStream* source, ULONGLONG length, std::wstring_view mode);
PdfRaster renderPdf(IWICImagingFactory* wic, IStream* source, ULONGLONG length);
}
