#include "MediaSupport.h"
#include <cstring>

namespace preview_media {
namespace {
UINT le16(const BYTE* p) { return p[0] | (UINT(p[1]) << 8); }
UINT le32(const BYTE* p) { return le16(p) | (le16(p + 2) << 16); }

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

WICBitmapTransformOptions tiffOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) return WICBitmapTransformRotate0;
    PROPVARIANT value{};
    const HRESULT hr = reader->GetMetadataByName(L"/ifd/{ushort=274}", &value);
    const auto rotation = exifOrientation(SUCCEEDED(hr) && value.vt == VT_UI2 ? value.uiVal : 1);
    PropVariantClear(&value);
    return rotation;
}

// WebP's WIC decoder doesn't expose EXIF consistently across OS/codec versions.
// Read only the orientation entry from IFD0; don't follow any other EXIF links.
UINT webpExif(IStream* source, ULONGLONG at, UINT length) {
    BYTE header[8];
    if (length < sizeof(header)) return 1;
    seek(source, at);
    readExact(source, header, sizeof(header));
    if (!std::memcmp(header, "Exif\0\0", 6)) {
        at += 6;
        length -= 6;
        if (length < sizeof(header)) return 1;
        seek(source, at);
        readExact(source, header, sizeof(header));
    }
    const bool little = header[0] == 'I' && header[1] == 'I';
    if (!little && (header[0] != 'M' || header[1] != 'M')) return 1;
    const auto word = [=](const BYTE* p) { return little ? le16(p) : (UINT(p[0]) << 8) | p[1]; };
    if (word(header + 2) != 42) return 1;
    const auto offset = little ? le32(header + 4) : bigEndian(header + 4);
    if (offset < 8 || offset > length - 2) return 1;
    seek(source, at + offset);
    BYTE tag[12];
    readExact(source, tag, 2);
    const UINT count = word(tag);
    if (count > 4096 || count > (length - offset - 2) / sizeof(tag)) return 1;
    for (UINT i = 0; i < count; ++i) {
        readExact(source, tag, sizeof(tag));
        if (word(tag) == 274 && word(tag + 2) == 3 &&
            (little ? le32(tag + 4) : bigEndian(tag + 4)) == 1) return word(tag + 8);
    }
    return 1;
}

WICBitmapTransformOptions staticWebp(IStream* source, ULONGLONG length) {
    BYTE header[12];
    readExact(source, header, sizeof(header));
    require(!std::memcmp(header, "RIFF", 4) && !std::memcmp(header + 8, "WEBP", 4) &&
        le32(header + 4) + 8ull == length);
    UINT orientation = 1;
    ULONGLONG at = 12;
    for (UINT chunks = 0; at < length; ++chunks) {
        require(chunks < 16384 && length - at >= 8);
        seek(source, at);
        readExact(source, header, 8);
        const UINT size = le32(header + 4);
        const ULONGLONG padded = ULONGLONG(size) + (size & 1);
        require(padded <= length - at - 8 && std::memcmp(header, "ANIM", 4) && std::memcmp(header, "ANMF", 4));
        if (!std::memcmp(header, "VP8X", 4)) {
            BYTE ext[10];
            require(size == sizeof(ext));
            readExact(source, ext, sizeof(ext));
            require(!(ext[0] & 0x02)); // Animation flag.
            const auto dim = [](const BYTE* p) { return 1 + le16(p) + (UINT(p[2]) << 16); };
            const Size canvas{dim(ext + 4), dim(ext + 7)};
            bounded(canvas);
            requireConventionalRaster(canvas);
        }
        if (!std::memcmp(header, "EXIF", 4)) orientation = webpExif(source, at + 8, size);
        at += 8 + padded;
    }
    seek(source);
    return exifOrientation(orientation);
}

UINT largestIcon(IStream* source, ULONGLONG length) {
    BYTE entry[16];
    readExact(source, entry, 6);
    const UINT count = le16(entry + 4);
    const UINT end = 6 + 16 * count;
    require(le16(entry) == 0 && le16(entry + 2) == 1 && count && count <= 256 && end <= length);
    UINT best = 0, pixels = 0;
    for (UINT i = 0; i < count; ++i) {
        readExact(source, entry, sizeof(entry));
        const UINT start = le32(entry + 12), size = le32(entry + 8);
        require(start >= end && start <= length && size && size <= length - start);
        const UINT area = (entry[0] ? entry[0] : 256u) * (entry[1] ? entry[1] : 256u);
        if (area > pixels) { best = i; pixels = area; }
    }
    seek(source);
    return best;
}

struct GifFirst {
    ComPtr<IStream> stream;
    Size canvas, frame;
    UINT x, y;
    DWORD background = 0;
};

GifFirst firstGif(IStream* source, ULONGLONG length) {
    BYTE header[13];
    readExact(source, header, sizeof(header));
    require(!std::memcmp(header, "GIF89a", 6) || !std::memcmp(header, "GIF87a", 6));
    GifFirst first{};
    first.canvas = {le16(header + 6), le16(header + 8)};
    bounded(first.canvas);
    requireConventionalRaster(first.canvas);
    const UINT colors = (header[10] & 0x80) ? 2u << (header[10] & 7) : 0;
    if (header[11] < colors) {
        BYTE rgb[3];
        seek(source, 13 + 3 * header[11]);
        readExact(source, rgb, sizeof(rgb));
        first.background = 0xff000000u | (UINT(rgb[0]) << 16) | (UINT(rgb[1]) << 8) | rgb[2];
    }
    ULONGLONG at = 13 + 3 * colors;
    auto readAt = [&](void* data, ULONG size) {
        require(at <= length && size <= length - at);
        seek(source, at);
        readExact(source, data, size);
        at += size;
    };
    UINT blocks = 0;
    auto subBlocks = [&] {
        for (;;) {
            BYTE size;
            require(++blocks <= 262144);
            readAt(&size, 1);
            if (!size) return;
            at += size;
        }
    };
    bool transparent = false;
    for (UINT extensions = 0;; ++extensions) {
        require(extensions < 4096);
        BYTE kind;
        readAt(&kind, 1);
        if (kind == 0x2c) break; // Image descriptor.
        require(kind == 0x21);
        readAt(&kind, 1);
        if (kind == 0xf9) {
            BYTE control[6];
            readAt(control, sizeof(control));
            require(control[0] == 4 && !control[5]);
            transparent = (control[1] & 1) != 0;
        } else {
            subBlocks();
            if (kind == 0x01) transparent = false; // Plain text consumes graphic control.
        }
    }
    readAt(header, 9);
    first.x = le16(header); first.y = le16(header + 2);
    first.frame = {le16(header + 4), le16(header + 6)};
    require(first.frame.w && first.frame.h && first.x + first.frame.w <= first.canvas.w &&
        first.y + first.frame.h <= first.canvas.h);
    if (header[8] & 0x80) at += 3 * (2u << (header[8] & 7));
    readAt(header, 1); // LZW minimum code size.
    subBlocks();
    if (transparent) first.background = 0;

    // Give WIC a complete single-image GIF, not the animation. In particular,
    // neither metadata enumeration nor decoder read-ahead can reach frame 2.
    first.stream = copyPrefix(source, at);
    constexpr BYTE trailer = 0x3b;
    check(first.stream->Write(&trailer, 1, nullptr));
    seek(first.stream.Get());
    return first;
}

Raster gifCanvas(IWICImagingFactory* wic, IWICBitmapFrameDecode* frame, Size size, const GifFirst& first) {
    require(size.w == first.frame.w && size.h == first.frame.h);
    if (size.w == first.canvas.w && size.h == first.canvas.h) return {frame, size};
    ComPtr<IWICFormatConverter> rgba;
    check(wic->CreateFormatConverter(&rgba));
    check(rgba->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
        WICBitmapPaletteTypeCustom));
    BitmapWrite canvas(wic, first.canvas, GUID_WICPixelFormat32bppBGRA);
    for (UINT y = 0; y < first.canvas.h; ++y)
        std::fill_n(reinterpret_cast<DWORD*>(canvas.bytes + y * canvas.stride), first.canvas.w, first.background);
    const UINT offset = first.y * canvas.stride + 4 * first.x;
    require(offset < canvas.length);
    check(rgba->CopyPixels(nullptr, canvas.stride, canvas.length - offset, canvas.bytes + offset));
    return {canvas.bitmap, first.canvas};
}
}

WICBitmapTransformOptions exifOrientation(UINT value) {
    constexpr WICBitmapTransformOptions options[] = {WICBitmapTransformRotate0, WICBitmapTransformRotate0,
        WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180, WICBitmapTransformFlipVertical,
        static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
        WICBitmapTransformRotate90,
        static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal),
        WICBitmapTransformRotate270};
    return value <= 8 ? options[value] : WICBitmapTransformRotate0;
}

ComPtr<IWICBitmapSource> jpegReduced(IWICImagingFactory* wic, IWICBitmapFrameDecode* frame, Size full, Size target) {
    ComPtr<IWICBitmapSourceTransform> transform;
    if (FAILED(frame->QueryInterface(IID_PPV_ARGS(&transform)))) return {};
    Size best{};
    // Work in WIC's native DCT sizes only. Never ask a codec fallback to
    // materialize a full-size photo above the conventional raster limit.
    for (const UINT divisor : {8u, 4u, 2u}) {
        Size candidate{(full.w + divisor - 1) / divisor, (full.h + divisor - 1) / divisor};
        if (FAILED(transform->GetClosestSize(&candidate.w, &candidate.h)) || !candidate.w || !candidate.h ||
            candidate.w > full.w || candidate.h > full.h || candidate.w * candidate.h >= full.w * full.h ||
            candidate.w * candidate.h > maxRasterPixels) continue;
        best = candidate;
        if (best.w * 10 >= target.w * 9 && best.h * 10 >= target.h * 9) break;
    }
    if (!best.w) return {};
    // Keep full resolution for small JPEGs where native reduction would make the preview visibly smaller.
    if (full.w <= 8192 && full.h <= 8192 && full.w * full.h <= maxRasterPixels &&
        (best.w * 10 < target.w * 9 || best.h * 10 < target.h * 9)) return {};
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(transform->GetClosestPixelFormat(&format))) return {};
    ComPtr<IWICComponentInfo> component;
    check(wic->CreateComponentInfo(format, &component));
    ComPtr<IWICPixelFormatInfo> pixels;
    check(component.As(&pixels));
    UINT bits = 0;
    check(pixels->GetBitsPerPixel(&bits));
    if (!bits || bits > 32) return {};
    BitmapWrite decoded(wic, best, format);
    if (FAILED(transform->CopyPixels(nullptr, best.w, best.h, &format, WICBitmapTransformRotate0,
        decoded.stride, decoded.length, decoded.bytes))) return {};
    return decoded.bitmap;
}

bool extendedMode(std::wstring_view mode) {
    return mode == L"webp" || mode == L"bmp" || mode == L"gif" || mode == L"ico" || mode == L"tiff";
}

Raster decodeExtended(IWICImagingFactory* wic, IStream* source, ULONGLONG length, std::wstring_view mode) {
    const CLSID& clsid = mode == L"bmp" ? CLSID_WICBmpDecoder : mode == L"gif" ? CLSID_WICGifDecoder :
        mode == L"ico" ? CLSID_WICIcoDecoder : mode == L"tiff" ? CLSID_WICTiffDecoder : CLSID_WICWebpDecoder;
    GifFirst gif{};
    UINT index = 0;
    auto orientation = WICBitmapTransformRotate0;
    if (mode == L"gif") gif = firstGif(source, length);
    if (mode == L"ico") index = largestIcon(source, length);
    if (mode == L"webp") orientation = staticWebp(source, length);
    ComPtr<IWICBitmapDecoder> decoder;
    check(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder)));
    check(decoder->Initialize(gif.stream ? gif.stream.Get() : source, WICDecodeMetadataCacheOnDemand));
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(index, &frame));
    Size full{};
    check(frame->GetSize(&full.w, &full.h));
    bounded(full);
    requireConventionalRaster(full);
    if (gif.stream) return gifCanvas(wic, frame.Get(), full, gif);
    if (mode == L"tiff") orientation = tiffOrientation(frame.Get());
    return {frame, full, orientation};
}
}
