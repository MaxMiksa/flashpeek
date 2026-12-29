#include "RenderBudget.h"
#include "ImageRenderer.h"
#include <utility>
#include "RichSupport.h"
#include "UiInput.h"
#include "../core/ThemeTokens.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <mutex>
#include <propvarutil.h>
#include <wincodec.h>
#include <wrl/implements.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <thumbcache.h>
#if defined(_M_X64) || defined(_M_IX86)
#include <intrin.h>
#endif

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace fp::ui {
namespace {
// WIC makes many small synchronous reads on large JPEG/PNG files. Keep one
// bounded window on the verified handle, not a mapping or a whole-file copy.
// Only the built-in still decoders below borrow the handle and cancellation
// token; both outlive the decoder and its frame during load().
class ImageStream final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IStream> {
    HANDLE file_;
    CancelToken cancel_;
    uint64_t size_, pos_ = 0, start_ = 0;
    DWORD length_ = 0;
    BYTE data_[64 * 1024];
public:
    ImageStream(HANDLE file, uint64_t size, CancelToken cancel) : file_(file), cancel_(cancel), size_(size) {}
    HRESULT STDMETHODCALLTYPE Read(void* dest, ULONG bytes, ULONG* read) override {
        if (read) *read = 0;
        if (!dest && bytes) return STG_E_INVALIDPOINTER;
        ULONG done = 0;
        while (done < bytes && pos_ < size_) {
            if (pos_ < start_ || pos_ - start_ >= length_) {
                if (cancel_ && cancel_->load()) return E_ABORT;
                LARGE_INTEGER at{};
                at.QuadPart = pos_;
                length_ = 0;
                if (!SetFilePointerEx(file_, at, nullptr, FILE_BEGIN) ||
                    !ReadFile(file_, data_, static_cast<DWORD>(std::min<uint64_t>(sizeof(data_), size_ - pos_)),
                              &length_, nullptr) || !length_)
                    return STG_E_READFAULT;
                start_ = pos_;
            }
            const ULONG offset = static_cast<ULONG>(pos_ - start_);
            const ULONG part = std::min(bytes - done, length_ - offset);
            std::memcpy(static_cast<BYTE*>(dest) + done, data_ + offset, part);
            done += part;
            pos_ += part;
        }
        if (read) *read = done;
        return done == bytes ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER delta, DWORD origin, ULARGE_INTEGER* result) override {
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        const auto base = origin == STREAM_SEEK_CUR ? pos_ : origin == STREAM_SEEK_END ? size_ : 0;
        const auto next = base + delta.QuadPart;
        if (next > INT64_MAX) return STG_E_INVALIDFUNCTION;
        pos_ = next;
        if (result) result->QuadPart = next;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* info, DWORD) override {
        if (!info) return STG_E_INVALIDPOINTER;
        *info = {};
        info->type = STGTY_STREAM;
        info->cbSize.QuadPart = size_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Revert() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }
};

unsigned orientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> meta;
    if (FAILED(frame->GetMetadataQueryReader(&meta))) return 1;
    for (const auto key : {L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}"}) {
        PROPVARIANT value{};
        const HRESULT hr = meta->GetMetadataByName(key, &value);
        const unsigned result = value.vt == VT_UI2 ? value.uiVal :
                                (value.vt == VT_UI4 ? value.ulVal : 0u);
        PropVariantClear(&value);
        if (SUCCEEDED(hr) && result >= 1 && result <= 8) return result;
    }
    return 1;
}

bool verifiedImage(HANDLE file, const FileIdentity& expected) noexcept {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!expected.valid || GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info)) return false;
    constexpr DWORD unsafe = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
        FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_DIRECTORY;
    const auto combine = [](DWORD high, DWORD low) { return (static_cast<uint64_t>(high) << 32) | low; };
    if ((info.dwFileAttributes & unsafe) || expected.volumeSerial != info.dwVolumeSerialNumber ||
        expected.fileIndex != combine(info.nFileIndexHigh, info.nFileIndexLow) ||
        expected.size != combine(info.nFileSizeHigh, info.nFileSizeLow) ||
        expected.lastWriteTime != combine(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime))
        return false;
    wchar_t finalPath[8]{};
    // Network redirectors don't expose a local volume GUID. The buffer is
    // deliberately tiny; a required length also confirms the volume exists.
    const DWORD length = GetFinalPathNameByHandleW(file, finalPath, ARRAYSIZE(finalPath), VOLUME_NAME_GUID);
    return length != 0;
}

UINT metaNumber(IWICMetadataQueryReader* metadata, const wchar_t* key, UINT fallback) {
    PROPVARIANT value{};
    if (metadata && SUCCEEDED(metadata->GetMetadataByName(key, &value))) {
        if (value.vt == VT_UI1) fallback = value.bVal;
        if (value.vt == VT_UI2) fallback = value.uiVal;
        if (value.vt == VT_UI4) fallback = value.ulVal;
        if (value.vt == VT_BOOL) fallback = value.boolVal != VARIANT_FALSE ? 1u : 0u;
    }
    PropVariantClear(&value);
    return fallback;
}

uint32_t little(const uint8_t* p, unsigned bytes) noexcept {
    uint32_t n = 0;
    for (unsigned i = 0; i < bytes; ++i) n |= static_cast<uint32_t>(p[i]) << (8 * i);
    return n;
}
void putLittle(uint8_t* p, uint32_t value, unsigned bytes) noexcept {
    for (unsigned i = 0; i < bytes; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
}
bool tag(const uint8_t* p, const char* name) noexcept { return std::memcmp(p, name, 4) == 0; }

struct WebpAnimation {
    struct Unmap { void operator()(const uint8_t* p) const noexcept { UnmapViewOfFile(p); } };
    struct Frame {
        size_t offset, bytes;
        UINT x, y, width, height, delay;
        bool dispose, replace, alphaChunk;
    };
    std::unique_ptr<const uint8_t, Unmap> data;
    std::vector<Frame> frames;
    UINT width = 0, height = 0;
};

// The Windows WebP codec can expose only the poster. Index the animation
// container in a read-only mapping and let WIC decode individual still frames.
std::unique_ptr<WebpAnimation> openWebpAnimation(HANDLE file, uint64_t bytes) {
    if (bytes < 30 || bytes > 64 * 1024 * 1024) return {};
    std::unique_ptr<void, LocalInput::Close> map(CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr));
    if (!map) return {};
    auto a = std::make_unique<WebpAnimation>();
    a->data.reset(static_cast<const uint8_t*>(MapViewOfFile(map.get(), FILE_MAP_READ, 0, 0, 0)));
    if (!a->data) return {};
    const auto* p = a->data.get();
    if (!tag(p, "RIFF") || !tag(p + 8, "WEBP") || !tag(p + 12, "VP8X") ||
        little(p + 16, 4) != 10 || !(p[20] & 2)) return {};
    const auto end = static_cast<size_t>(little(p + 4, 4)) + 8;
    if (end < 30 || end > bytes) return {};
    a->width = little(p + 24, 3) + 1;
    a->height = little(p + 27, 3) + 1;
    if (uint64_t{a->width} * a->height > 50000000) return {};
    for (size_t off = 30; end - off >= 8;) {
        const auto length = static_cast<size_t>(little(p + off + 4, 4));
        const auto payload = off + 8;
        const auto padded = length + (length & 1);
        if (padded > end - payload) return {};
        if (tag(p + off, "ANMF")) {
            if (length < 24) return {};
            const uint8_t* f = p + payload;
            WebpAnimation::Frame frame{payload + 16, length - 16,
                little(f, 3) * 2, little(f + 3, 3) * 2,
                little(f + 6, 3) + 1, little(f + 9, 3) + 1, little(f + 12, 3),
                (f[15] & 1) != 0, (f[15] & 2) != 0, tag(f + 16, "ALPH")};
            if (frame.x + frame.width > a->width || frame.y + frame.height > a->height) return {};
            a->frames.push_back(frame);
            if (a->frames.size() == 4096) break; // Bounded index on very long animations.
        }
        off = payload + padded;
    }
    return a->frames.size() > 1 ? std::move(a) : nullptr;
}

HRESULT createMemoryDecoder(IWICImagingFactory* wic, std::span<uint8_t> data,
                            ComPtr<IWICBitmapDecoder>& decoder) {
    ComPtr<IWICStream> stream;
    HRESULT hr = wic->CreateStream(&stream);
    if (FAILED(hr)) return hr;
    hr = stream->InitializeFromMemory(data.data(), static_cast<DWORD>(data.size()));
    if (FAILED(hr)) return hr;
    return wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
}

struct FreePixels { void operator()(void* p) const noexcept { VirtualFree(p, 0, MEM_RELEASE); } };

#if defined(_M_X64) || defined(_M_IX86)
// Compact PBGRA in place. Each group is loaded before its (shorter) BGR
// output is written. Opaque groups never touch the sparse mask.
HRESULT unpackRows(const BYTE* in, UINT top, UINT count, UINT width, UINT height,
                   UINT stride, BYTE* bits, UINT& endRow, RECT& bounds, bool straight) {
    const auto shuffle = _mm_setr_epi8(0,1,2,4,5,6,8,9,10,12,13,14,3,7,11,15);
    BYTE* mask = bits + stride * height;
    const auto ensureRow = [&](UINT y) {
        if (y < endRow) return true;
        const UINT start = endRow ? endRow : y;
        endRow = std::min(height, y + 32);
        return VirtualAlloc(mask + start * width, (endRow - start) * width,
                            MEM_COMMIT, PAGE_READWRITE) != nullptr;
    };
    for (UINT y = top; y < top + count; ++y) {
        BYTE* dst = bits + y * stride;
        UINT left = width, right = 0;
        UINT x = 0;
        for (; x + 4 <= width; x += 4, in += 16, dst += 12) {
            const auto pixels = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in));
            auto group = _mm_shuffle_epi8(pixels, shuffle);
            const UINT inverse = ~static_cast<UINT>(_mm_cvtsi128_si32(_mm_srli_si128(group, 12)));
            if (inverse && straight) {
                // WIC BGRA -> PBGRA rounds c*a/255 to nearest. For 8-bit
                // products this is exactly ((c*a + 128) * 257) >> 16.
                const auto a = _mm_shuffle_epi8(pixels, _mm_setr_epi8(
                    3,3,3,3,7,7,7,7,11,11,11,11,15,15,15,15));
                const auto zero = _mm_setzero_si128();
                const auto premultiply = [](__m128i c, __m128i alpha) {
                    const auto product = _mm_mullo_epi16(c, alpha);
                    return _mm_mulhi_epu16(_mm_add_epi16(product, _mm_set1_epi16(128)), _mm_set1_epi16(257));
                };
                const auto lo = premultiply(_mm_unpacklo_epi8(pixels, zero), _mm_unpacklo_epi8(a, zero));
                const auto hi = premultiply(_mm_unpackhi_epi8(pixels, zero), _mm_unpackhi_epi8(a, zero));
                group = _mm_shuffle_epi8(_mm_packus_epi16(lo, hi), shuffle);
            }
            std::memcpy(dst, &group, 12);
            if (!inverse) continue;
            if (!ensureRow(y)) return E_OUTOFMEMORY;
            std::memcpy(mask + y * width + x, &inverse, 4);
            left = std::min(left, x);
            right = x + 4;
        }
        for (; x < width; ++x, in += 4, dst += 3) {
            const BYTE inverse = static_cast<BYTE>(255 - in[3]);
            if (inverse && straight) {
                for (UINT c = 0; c < 3; ++c)
                    dst[c] = static_cast<BYTE>((in[c] * (255 - inverse) + 127) / 255);
            } else {
                std::memmove(dst, in, 3);
            }
            if (!inverse) continue;
            if (!ensureRow(y)) return E_OUTOFMEMORY;
            mask[y * width + x] = inverse;
            left = std::min(left, x);
            right = x + 1;
        }
        if (!right) continue;
        const BYTE* row = mask + y * width;
        while (!row[left]) ++left;
        while (!row[right - 1]) --right;
        bounds.left = std::min(bounds.left, static_cast<LONG>(left));
        bounds.right = std::max(bounds.right, static_cast<LONG>(right));
        bounds.top = std::min(bounds.top, static_cast<LONG>(y));
        bounds.bottom = static_cast<LONG>(y + 1);
    }
    return S_OK;
}
#endif

// Read the scaler in source scan order. A WIC flip-rotator above a lazy scaler
// can turn each output scanline into another pass through the JPEG decoder.
HRESULT decodeStill(IWICImagingFactory* wic, IWICBitmapSource* source, unsigned o, bool mayHaveAlpha,
                    UINT width, UINT height, UINT stride, BYTE* bits, RECT& alphaBounds, CancelToken cancel) {
    const UINT colorBytes = stride * height;
    if (!VirtualAlloc(bits, colorBytes, MEM_COMMIT, PAGE_READWRITE)) return E_OUTOFMEMORY;
    WICPixelFormatGUID format{};
    HRESULT hr = source->GetPixelFormat(&format);
    if (FAILED(hr)) return hr;
    const bool bgr = format == GUID_WICPixelFormat24bppBGR;
    if (cancel && cancel->load()) return E_ABORT;
    if (o == 1 && bgr)
        return source->CopyPixels(nullptr, stride, colorBytes, bits);

    bool straight = false;
#if defined(_M_X64) || defined(_M_IX86)
    const bool fast = o == 1 && !bgr && mayHaveAlpha &&
                      IsProcessorFeaturePresent(PF_SSSE3_INSTRUCTIONS_AVAILABLE);
    straight = fast && format == GUID_WICPixelFormat32bppBGRA;
#endif
    ComPtr<IWICFormatConverter> converted;
    if (!bgr && !straight && format != GUID_WICPixelFormat32bppPBGRA) {
        if (FAILED(hr = wic->CreateFormatConverter(&converted))) return hr;
        hr = converted->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                   nullptr, 0.0, WICBitmapPaletteTypeCustom);
        if (FAILED(hr)) return hr;
        source = converted.Get();
    }

    const bool transpose = o >= 5;
    const bool flipX = o == 2 || o == 3 || o == 6 || o == 7;
    const bool flipY = o == 3 || o == 4 || o == 7 || o == 8;
    const UINT sw = transpose ? height : width, sh = transpose ? width : height;
    const UINT channels = bgr ? 3u : 4u;
    const UINT pitch = sw * channels;
    const UINT rows = std::min(sh, std::max(1u, 65536u / pitch));
    std::unique_ptr<BYTE, FreePixels> band(static_cast<BYTE*>(VirtualAlloc(
        nullptr, rows * pitch, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
    if (!band) return E_OUTOFMEMORY;

    // The DIB stores premultiplied BGR. Reserve the optional inverse-alpha
    // plane after it; zero-filled pages represent fully opaque pixels.
    BYTE* mask = bits + colorBytes;
    UINT firstRow = height, endRow = 0;
    RECT bounds{static_cast<LONG>(width), static_cast<LONG>(height), 0, 0};
    for (UINT top = 0; top < sh;) {
        if (cancel && cancel->load()) return E_ABORT;
        UINT count = std::min(rows, sh - top);
        BYTE* buffer = band.get();
#if defined(_M_X64) || defined(_M_IX86)
        // Borrow the unwritten DIB for large CopyPixels calls. Only the
        // last few rows need the separate 64 KiB scratch buffer.
        if (fast && (sh - top) * stride / pitch > count) {
            count = (sh - top) * stride / pitch;
            buffer = bits + top * stride;
        }
#endif
        WICRect rect{0, static_cast<INT>(top), static_cast<INT>(sw), static_cast<INT>(count)};
        hr = source->CopyPixels(&rect, pitch, count * pitch, buffer);
        if (FAILED(hr)) return hr;
        if (bgr && transpose) {
            // EXIF 5..8: write a contiguous span of each destination row.
            // The input columns stay in the small, already decoded band.
            for (UINT sx = 0; sx < sw; ++sx) {
                const UINT y = flipY ? height - 1 - sx : sx;
                const UINT start = flipX ? width - top - count : top;
                BYTE* dst = bits + y * stride + start * 3;
                for (UINT i = 0; i < count; ++i) {
                    const UINT row = flipX ? count - 1 - i : i;
                    std::memcpy(dst + i * 3, buffer + row * pitch + sx * 3, 3);
                }
            }
            top += count;
            continue;
        }
#if defined(_M_X64) || defined(_M_IX86)
        if (fast) {
            hr = unpackRows(buffer, top, count, width, height, stride, bits, endRow, bounds, straight);
            if (FAILED(hr)) return hr;
            top += count;
            continue;
        }
#endif
        const BYTE* in = band.get();
        for (UINT sy = top; sy < top + count; ++sy) {
            for (UINT sx = 0; sx < sw; ++sx, in += channels) {
                UINT x = transpose ? sy : sx, y = transpose ? sx : sy;
                if (flipX) x = width - 1 - x;
                if (flipY) y = height - 1 - y;
                std::memcpy(bits + y * stride + x * 3, in, 3);
                if (bgr || !mayHaveAlpha || in[3] == 255) continue;
                // Commit a contiguous span of rows, including any opaque gaps.
                if (y < firstRow || y >= endRow) {
                    const bool backwards = endRow && y < firstRow;
                    const UINT start = backwards ? (y / 32) * 32 : (endRow ? endRow : y);
                    const UINT end = backwards ? firstRow : std::min(height, y + 32);
                    if (!VirtualAlloc(mask + start * width, (end - start) * width, MEM_COMMIT, PAGE_READWRITE))
                        return E_OUTOFMEMORY;
                    firstRow = std::min(firstRow, start);
                    endRow = std::max(endRow, end);
                }
                mask[y * width + x] = static_cast<BYTE>(255 - in[3]);
                bounds.left = std::min(bounds.left, static_cast<LONG>(x));
                bounds.right = std::max(bounds.right, static_cast<LONG>(x + 1));
                bounds.top = std::min(bounds.top, static_cast<LONG>(y));
                bounds.bottom = std::max(bounds.bottom, static_cast<LONG>(y + 1));
            }
        }
        top += count;
    }
    if (endRow) alphaBounds = bounds;
    return S_OK;
}

std::wstring metadataText(IWICMetadataQueryReader* reader, const wchar_t* first, const wchar_t* second) {
    for (const auto key : {first, second}) {
        PROPVARIANT value{};
        struct Clear { PROPVARIANT& value; ~Clear() { PropVariantClear(&value); } } clear{value};
        if (FAILED(reader->GetMetadataByName(key, &value))) continue;
        std::wstring label;
        for (size_t i = 0; i < 72; ++i) {
            wchar_t ch = 0;
            if (value.vt == VT_LPWSTR && value.pwszVal) ch = value.pwszVal[i];
            else if (value.vt == VT_LPSTR && value.pszVal) {
                const auto c = static_cast<unsigned char>(value.pszVal[i]);
                ch = c < 0x80 ? static_cast<wchar_t>(c) : L'\ufffd';
            }
            if (!ch) break;
            // Metadata is untrusted. Do not let embedded controls or bidi overrides shape the UI.
            if (ch >= L' ' && !(ch >= 0x7f && ch <= 0x9f) &&
                ch != 0x061c && ch != 0x200e && ch != 0x200f &&
                !(ch >= 0x2028 && ch <= 0x202e) && !(ch >= 0x2066 && ch <= 0x2069))
                label += ch;
        }
        const auto start = label.find_first_not_of(L' ');
        if (start != label.npos) return label.substr(start, label.find_last_not_of(L' ') - start + 1);
    }
    return {};
}

uint32_t onChecker(uint32_t p, uint32_t back) noexcept {
    const unsigned inverse = 255u - (p >> 24);
    if (!inverse) return p;
    const uint32_t rb = (((back & 0x00ff00ffu) * inverse + 0x00800080u) >> 8) & 0x00ff00ffu;
    const uint32_t g = (((back & 0x0000ff00u) * inverse + 0x00008000u) >> 8) & 0x0000ff00u;
    return (p & 0x00ffffffu) + rb + g;
}

// GDI's 24 -> 32 bit stretch is costly. For 1:1 and enlargement, reproduce
// COLORONCOLOR's pixel-center sampling directly in the visible back buffer.
void stretchBgr(D2DContext& gfx, RECT dest, RECT view, const BYTE* bits, UINT stride,
                UINT width, UINT height) noexcept {
    RECT region{};
    const RECT surface = gfx.bandBounds();
    if (!IntersectRect(&region, &dest, &view) || !IntersectRect(&region, &region, &surface)) return;
    const auto dw = static_cast<UINT>(dest.right - dest.left), dh = static_cast<UINT>(dest.bottom - dest.top);
    const uint64_t start = (uint64_t{2} * (region.left - dest.left) + 1) * width;
    const UINT sx = static_cast<UINT>(start / (2u * dw));
    const UINT phase = static_cast<UINT>(start % (2u * dw));
    auto* back = gfx.writablePixels();
    const size_t count = static_cast<size_t>(region.right - region.left);
    // A scaled scanline shares one pixel-centre map with every other row
    // in this band. Keep offsets relative to sx for clipped, zoomed images.
    UINT offsets[4096];
    const bool indexed = dw != width && count <= std::size(offsets) && region.bottom - region.top >= 8;
    if (indexed) {
        UINT error = phase, offset = 0;
        for (size_t x = 0; x < count; ++x) {
            offsets[x] = offset;
            error += 2u * width;
            if (error >= 2u * dw) { error -= 2u * dw; offset += 3; }
        }
    }
    const BYTE* previous = nullptr;
    for (LONG y = region.top; y < region.bottom; ++y) {
        const auto sy = (uint64_t{2} * (y - dest.top) + 1) * height / (2u * dh);
        const BYTE* src = bits + sy * stride + sx * 3;
        auto* out = back + static_cast<size_t>(y - surface.top) * gfx.width() + region.left;
        // Reuse duplicate scanlines when enlarging. Never read across bands.
        if (src == previous) {
            std::copy_n(out - gfx.width(), count, out);
            continue;
        }
        previous = src;
        if (dw == width) {
            // Unaligned packed BGR loads; the final pixel can end at the
            // allocation boundary, so only read its three color bytes.
            for (size_t x = 1; x < count; ++x, src += 3) {
                uint32_t pixel;
                std::memcpy(&pixel, src, sizeof(pixel));
                *out++ = pixel | 0xff000000u;
            }
            *out = 0xff000000u | src[0] | (UINT{src[1]} << 8) | (UINT{src[2]} << 16);
            continue;
        }
        if (indexed) {
            for (size_t x = 0; x < count; ++x) {
                const auto* p = src + offsets[x];
                out[x] = 0xff000000u | p[0] | (UINT{p[1]} << 8) | (UINT{p[2]} << 16);
            }
            continue;
        }
        UINT error = phase;
        for (LONG x = region.left; x < region.right; ++x) {
            *out++ = 0xff000000u | src[0] | (UINT{src[1]} << 8) | (UINT{src[2]} << 16);
            error += 2u * width;
            if (error >= 2u * dw) { error -= 2u * dw; src += 3; }
        }
    }
}
}  // namespace

struct ImageRenderer::Animation {
    std::unique_ptr<void, LocalInput::Close> file;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> decoder;
    std::unique_ptr<WebpAnimation> webp;
    UINT count = 0, index = 0, delay = 100, canvasWidth = 0, canvasHeight = 0, disposal = 0;
    RECT previous{};
    bool gif = false;
    std::unique_ptr<uint32_t, FreePixels> scratch, undo;
    std::unique_ptr<uint8_t, FreePixels> encoded;
    size_t scratchBytes = 0, undoBytes = 0, encodedBytes = 0;

};

ImageRenderer::ImageRenderer(const DesignTokens& tokens) noexcept : tokens_(tokens) {}
ImageRenderer::~ImageRenderer() { releasePixels(); }

UINT ImageRenderer::animationDelay() const noexcept { return animation_ ? animation_->delay : 0; }
void ImageRenderer::stopAnimation() noexcept {
    if (!animation_) return;
    animation_.reset();
    identity_ = {}; // A stopped animation must not become a cached still.
}
bool ImageRenderer::advance() {
    if (!animation_) return false;
    auto& a = *animation_;
    if (!verifiedImage(a.file.get(), identity_)) { stopAnimation(); return false; }
    const UINT next = (a.index + 1) % a.count;
    if (FAILED(paintAnimationFrame(nullptr, next))) { stopAnimation(); return false; }
    return true;
}

HRESULT ImageRenderer::beginAnimation(PreviewDocument& doc, std::unique_ptr<Animation> state,
                                      IWICBitmapFrameDecode* first) {
    if (!state->canvasWidth || !state->canvasHeight ||
        uint64_t{state->canvasWidth} * state->canvasHeight > 50000000) return WINCODEC_ERR_BADIMAGE;
    const SIZE size = bounded(state->canvasWidth, state->canvasHeight);
    width_ = static_cast<UINT>(size.cx);
    height_ = static_cast<UINT>(size.cy);
    pixels_ = static_cast<uint32_t*>(VirtualAlloc(nullptr, size_t{width_} * height_ * 4,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!pixels_) return E_OUTOFMEMORY;
    doc.imageWidth = intrinsicWidth_ = state->canvasWidth;
    doc.imageHeight = intrinsicHeight_ = state->canvasHeight;
    identity_ = doc.identity;
    animation_ = std::move(state);
    const HRESULT hr = paintAnimationFrame(first, 0);
    if (FAILED(hr)) releasePixels();
    return hr;
}

HRESULT ImageRenderer::paintAnimationFrame(IWICBitmapFrameDecode* first, UINT index) {
    auto& a = *animation_;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame = first;
    UINT x = 0, y = 0, delay = 100, disposal = 0;
    bool replace = !a.gif;
    if (a.webp) {
        const auto& f = a.webp->frames[index];
        x = f.x; y = f.y; delay = f.delay; disposal = f.dispose ? 2u : 0u; replace = f.replace;
        const size_t header = f.alphaChunk ? 30 : 12;
        const size_t length = header + f.bytes;
        if (!ensureFrameBuffer(a.encoded, a.encodedBytes, length)) return E_OUTOFMEMORY;
        auto* bytes = a.encoded.get();
        std::memset(bytes, 0, header);
        std::memcpy(bytes, "RIFF", 4);
        putLittle(bytes + 4, static_cast<uint32_t>(length - 8), 4);
        std::memcpy(bytes + 8, "WEBP", 4);
        if (f.alphaChunk) {
            std::memcpy(bytes + 12, "VP8X", 4);
            bytes[16] = 10; bytes[20] = 0x10;
            putLittle(bytes + 24, f.width - 1, 3);
            putLittle(bytes + 27, f.height - 1, 3);
        }
        std::memcpy(bytes + header, a.webp->data.get() + f.offset, f.bytes);
        const HRESULT hr = createMemoryDecoder(a.wic.Get(), {bytes, length}, decoder);
        if (FAILED(hr)) return hr;
        if (FAILED(decoder->GetFrame(0, &frame))) return WINCODEC_ERR_BADIMAGE;
    } else {
        if (!frame && FAILED(a.decoder->GetFrame(index, &frame))) return WINCODEC_ERR_BADIMAGE;
        if (a.gif) {
            ComPtr<IWICMetadataQueryReader> meta;
            if (SUCCEEDED(frame->GetMetadataQueryReader(&meta))) {
                x = metaNumber(meta.Get(), L"/imgdesc/Left", 0);
                y = metaNumber(meta.Get(), L"/imgdesc/Top", 0);
                delay = std::min(200u, metaNumber(meta.Get(), L"/grctlext/Delay", 10)) * 10;
                disposal = metaNumber(meta.Get(), L"/grctlext/Disposal", 0);
                replace = metaNumber(meta.Get(), L"/grctlext/TransparencyFlag", 1) == 0;
            }
        }
    }
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || !w || !h || x >= a.canvasWidth || y >= a.canvasHeight ||
        w > a.canvasWidth - x || h > a.canvasHeight - y ||
        (a.webp && (w != a.webp->frames[index].width || h != a.webp->frames[index].height)))
        return WINCODEC_ERR_BADIMAGE;
    const auto mapX = [&](UINT u) { return static_cast<LONG>((uint64_t{u} * width_ + a.canvasWidth / 2) / a.canvasWidth); };
    const auto mapY = [&](UINT v) { return static_cast<LONG>((uint64_t{v} * height_ + a.canvasHeight / 2) / a.canvasHeight); };
    const RECT r{mapX(x), mapY(y), mapX(x + w), mapY(y + h)};
    const auto fw = static_cast<UINT>(r.right - r.left), fh = static_cast<UINT>(r.bottom - r.top);
    ComPtr<IWICBitmapSource> src = frame;
    ComPtr<IWICFormatConverter> convert;
    if (fw && fh) {
        if (fw != w || fh != h) {
            ComPtr<IWICBitmapScaler> scaler;
            HRESULT hr = a.wic->CreateBitmapScaler(&scaler);
            if (FAILED(hr)) return hr;
            hr = scaler->Initialize(src.Get(), fw, fh, WICBitmapInterpolationModeFant);
            if (FAILED(hr)) return hr;
            src = scaler;
        }
        HRESULT hr = a.wic->CreateFormatConverter(&convert);
        if (FAILED(hr)) return hr;
        hr = convert->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                 nullptr, 0.0, WICBitmapPaletteTypeCustom);
        if (FAILED(hr)) return hr;
    }

    const UINT bytes = fw * fh * 4;
    const bool direct = bytes && (replace || index == 0) && !r.left && !r.top &&
        fw == width_ && fh == height_ && disposal != 3;
    if (bytes) {
        uint32_t* out = pixels_;
        if (!direct) {
            if (!ensureFrameBuffer(a.scratch, a.scratchBytes, bytes)) return E_OUTOFMEMORY;
            out = a.scratch.get();
        }
        const HRESULT hr = convert->CopyPixels(nullptr, fw * 4, bytes, reinterpret_cast<BYTE*>(out));
        if (FAILED(hr)) return hr;
    }
    if (!direct) {
        if (index == 0) std::fill_n(pixels_, size_t{width_} * height_, 0u);
        else if (a.disposal == 2 || (a.disposal == 3 && a.undo)) {
            const auto oldW = static_cast<size_t>(a.previous.right - a.previous.left);
            for (LONG row = a.previous.top; row < a.previous.bottom; ++row) {
                auto* out = pixels_ + static_cast<size_t>(row) * width_ + a.previous.left;
                if (a.disposal == 3)
                    std::copy_n(a.undo.get() + static_cast<size_t>(row - a.previous.top) * oldW, oldW, out);
                else std::fill_n(out, oldW, 0u);
            }
        }
    }
    if (disposal == 3 && bytes && !ensureFrameBuffer(a.undo, a.undoBytes, bytes)) return E_OUTOFMEMORY;
    if (bytes && !direct) {
        for (UINT row = 0; row < fh; ++row) {
            auto* out = pixels_ + (static_cast<size_t>(r.top) + row) * width_ + r.left;
            const auto* in = a.scratch.get() + static_cast<size_t>(row) * fw;
            if (disposal == 3) std::copy_n(out, fw, a.undo.get() + static_cast<size_t>(row) * fw);
            if (replace) std::copy_n(in, fw, out);
            else for (UINT col = 0; col < fw; ++col) {
                const auto p = in[col];
                if (p >= 0xff000000u) out[col] = p;
                else if (p) {
                    const auto q = out[col], inv = 255u - (p >> 24);
                    const auto channel = [&](unsigned shift) { return ((((q >> shift) & 255u) * inv + 127u) / 255u) << shift; };
                    out[col] = p + (channel(0) | channel(8) | channel(16) | channel(24));
                }
            }
        }
    }
    a.previous = r;
    a.disposal = disposal;
    a.index = index;
    a.delay = std::clamp(delay, 20u, 2000u);
    scanAlpha();
    return S_OK;
}

// Read the flattened RGB composite, never layer/effect data. Keep just a
// scanline per plane and the viewport-sized DIB. PSD v1, 8/16-bit RGB or grayscale raw/PackBits.
HRESULT ImageRenderer::loadPsd(HANDLE file, PreviewDocument& doc, CancelToken cancel) {
    constexpr auto invalid = WINCODEC_ERR_BADIMAGE;
    uint64_t left = doc.identity.size;
    const auto read = [&](BYTE* data, DWORD bytes) {
        DWORD n = 0;
        if (bytes > left || !ReadFile(file, data, bytes, &n, nullptr) || n != bytes) return false;
        left -= bytes;
        return true;
    };
    const auto be16 = [](const BYTE* p) -> UINT { return UINT{p[0]} * 256 + p[1]; };
    const auto be32 = [&](const BYTE* p) { return (be16(p) << 16) | be16(p + 2); };
    BYTE header[26]{};
    if (!read(header, sizeof(header)) || std::memcmp(header, "8BPS", 4) || be16(header + 4) != 1 ||
        (be16(header + 22) != 8 && be16(header + 22) != 16) ||
        (be16(header + 24) != 3 && be16(header + 24) != 1)) return invalid;
    const UINT planes = be16(header + 24) == 1 ? 1u : 3u;
    const UINT sampleBytes = be16(header + 22) / 8;
    const UINT channels = be16(header + 12), h = be32(header + 14), w = be32(header + 18);
    if (channels < planes || channels > 56 || !w || !h || w > 30000 || h > 30000 ||
        uint64_t{w} * h > 64000000) return invalid;
    for (int i = 0; i < 3; ++i) {
        if (!read(header, 4)) return invalid;
        LARGE_INTEGER skip{};
        skip.QuadPart = be32(header);
        if (skip.LowPart > left || !SetFilePointerEx(file, skip, nullptr, FILE_CURRENT)) return invalid;
        left -= skip.LowPart;
    }
    if (!read(header, 2) || be16(header) > 1) return invalid;
    const bool rle = be16(header) == 1;
    std::vector<BYTE> lengths(rle ? channels * h * 2 : 0);
    if (rle && !read(lengths.data(), static_cast<DWORD>(lengths.size()))) return invalid;
    const auto size = bounded(w, h);
    const UINT tw = static_cast<UINT>(size.cx), th = static_cast<UINT>(size.cy), stride = (tw * 3 + 3) & ~3u;
    std::unique_ptr<uint32_t, FreePixels> bitmap(static_cast<uint32_t*>(
        VirtualAlloc(nullptr, stride * th, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
    if (!bitmap) return E_OUTOFMEMORY;
    const UINT rowBytes = w * sampleBytes;
    std::vector<BYTE> row(rowBytes), packed(rle ? 65535 : 0);
    for (UINT c = 0; c < planes; ++c) {
        UINT dest = 0;
        for (UINT y = 0; y < h; ++y) {
            if (cancel && cancel->load()) return E_ABORT;
            if (rle) {
                const UINT count = be16(lengths.data() + 2 * (c * h + y));
                if (!read(packed.data(), count)) return invalid;
                UINT out = 0;
                for (UINT i = 0; i < count;) {
                    const UINT code = packed[i++];
                    if (code == 128) continue;
                    const UINT n = code < 128 ? code + 1 : 257 - code;
                    if (n > rowBytes - out) return invalid;
                    if (code < 128) {
                        if (n > count - i) return invalid;
                        std::memcpy(row.data() + out, packed.data() + i, n);
                        i += n;
                    } else {
                        if (i == count) return invalid;
                        std::memset(row.data() + out, packed[i++], n);
                    }
                    out += n;
                }
                if (out != rowBytes) return invalid;
            } else if (!read(row.data(), rowBytes)) return invalid;
            if (dest < th && y == dest * h / th) {
                BYTE* line = reinterpret_cast<BYTE*>(bitmap.get()) + dest++ * stride;
                for (UINT x = 0; x < tw; ++x) {
                    const BYTE value = row[(x * w / tw) * sampleBytes]; // big-endian high byte
                    if (planes == 1) line[x * 3] = line[x * 3 + 1] = line[x * 3 + 2] = value;
                    else line[x * 3 + 2 - c] = value;
                }
            }
        }
    }
    pixels_ = bitmap.release();
    width_ = tw;
    height_ = th;
    bgrStride_ = stride;
    doc.imageWidth = intrinsicWidth_ = w;
    doc.imageHeight = intrinsicHeight_ = h;
    identity_ = doc.identity;
    decodedTarget_ = target_;
    return S_OK;
}

// A Shell cache hit is a temporary overview, never the authoritative image.
// Request cache-only pixels, not a thumbnail provider or a new disk entry.
bool ImageRenderer::loadOverview(const PreviewDocument& doc) {
    const auto input = LocalInput::open(doc.sourcePath, doc.identity);
    ComPtr<IShellItem> item;
    ComPtr<IThumbnailCache> cache;
    ComPtr<ISharedBitmap> bitmap;
    WTS_CACHEFLAGS flags{};
    SIZE size{};
    HBITMAP handle{};
    if (!input) return false;
    const auto pidl = ILCreateFromPathW(input.path.c_str());
    if (!pidl) return false;
    const auto created = SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&item));
    ILFree(pidl);
    // WTS_LOWQUALITY is acceptable only for this transient, non-cacheable overview.
    if (FAILED(created) || !item ||
        FAILED(CoCreateInstance(__uuidof(LocalThumbnailCache), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&cache))) ||
        FAILED(cache->GetThumbnail(item.Get(), 1024, WTS_INCACHEONLY, &bitmap, &flags, nullptr)) ||
        !(flags & WTS_CACHED) || !bitmap || FAILED(bitmap->GetSize(&size)) ||
        size.cx < 64 || size.cy < 64 || std::max(size.cx, size.cy) < 256 ||
        size.cx > 2048 || size.cy > 2048 || static_cast<UINT>(size.cx * size.cy) > pixelLimit ||
        std::abs(static_cast<double>(size.cx) * doc.imageHeight - static_cast<double>(size.cy) * doc.imageWidth)
            > std::max(doc.imageWidth, doc.imageHeight) ||
        FAILED(bitmap->GetSharedBitmap(&handle)) || !handle) return false;
    BITMAPINFO dib{};
    dib.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    dib.bmiHeader.biWidth = size.cx;
    dib.bmiHeader.biHeight = -size.cy;
    dib.bmiHeader.biPlanes = 1;
    dib.bmiHeader.biBitCount = 24;
    const UINT stride = (size.cx * 3 + 3) & ~3u;
    std::unique_ptr<uint32_t, FreePixels> surface(static_cast<uint32_t*>(VirtualAlloc(
        nullptr, stride * size.cy, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
    if (!surface) return false;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    const auto rows = GetDIBits(dc, handle, 0, size.cy, surface.get(), &dib, DIB_RGB_COLORS);
    DeleteDC(dc);
    // Shell resolves by name and a cold lookup can outlast a file replacement.
    // Reopen the path, not just the pinned (possibly superseded) handle.
    if (rows != size.cy || !LocalInput::open(doc.sourcePath, doc.identity)) return false;
    pixels_ = surface.release();
    width_ = size.cx;
    height_ = size.cy;
    bgrStride_ = stride;
    intrinsicWidth_ = doc.imageWidth;
    intrinsicHeight_ = doc.imageHeight;
    decodedTarget_ = target_;
    overview_ = true; // No identity: cannot enter the reopen cache.
    return true;
}

HRESULT ImageRenderer::load(PreviewDocument& doc, UINT stagedWidth, UINT stagedHeight, CancelToken cancel,
                            bool allowOverview) {
    releasePixels();
    const std::wstring path = doc.sourcePath.starts_with(L"\\\\?\\") ? doc.sourcePath : L"\\\\?\\" + doc.sourcePath;
    const bool mayAnimate = doc.extension == L"gif" || doc.extension == L"webp";
    const HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    std::unique_ptr<void, LocalInput::Close> file(raw);
    if (!verifiedImage(raw, doc.identity)) return HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
    if (!stagedWidth && doc.extension == L"psd") return loadPsd(raw, doc, cancel);
    // HEIF codecs can allocate hundreds of MiB in a single CopyPixels.
    // A superseded worker may still be inside that call. Serialize only
    // these background decodes, and never start a queued stale request.
    static std::mutex heifDecoder;
    std::unique_lock<std::mutex> slot(heifDecoder, std::defer_lock);
    if (cancel && (doc.extension == L"heic" || doc.extension == L"heif" || doc.extension == L"avif")) {
        slot.lock();
        if (cancel->load()) return E_ABORT;
    }
    ComPtr<IWICImagingFactory> wic;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapDecoder> decoder;
    const bool jpeg = doc.extension == L"jpg" || doc.extension == L"jpeg";
    if (!stagedWidth && doc.identity.size >= 2 * 1024 * 1024 && (jpeg || doc.extension == L"png")) {
        if (cancel && cancel->load()) return E_ABORT;
        auto stream = Microsoft::WRL::Make<ImageStream>(raw, doc.identity.size, cancel);
        if (stream && SUCCEEDED(CoCreateInstance(jpeg ? CLSID_WICJpegDecoder : CLSID_WICPngDecoder,
                                                 nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder)))) {
            hr = decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand);
            if (cancel && cancel->load()) return E_ABORT;
            if (FAILED(hr)) {
                // A mismatched extension must still get normal WIC format detection.
                decoder.Reset();
                if (!SetFilePointerEx(raw, {}, nullptr, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());
            }
        }
    }
    if (!decoder)
        hr = wic->CreateDecoderFromFileHandle(reinterpret_cast<ULONG_PTR>(raw), nullptr,
                                              WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) && doc.extension != L"webp") return hr;
    UINT count = 0;
    if (mayAnimate && decoder) decoder->GetFrameCount(&count);
    if (mayAnimate && count <= 1 && doc.extension == L"webp" && !stagedWidth) {
        if (auto webp = openWebpAnimation(raw, doc.identity.size)) {
            if (cancel) return S_FALSE; // Animated decoders stay in the UI apartment.
            auto state = std::make_unique<Animation>();
            state->file = std::move(file);
            state->wic = wic;
            state->webp = std::move(webp);
            state->count = static_cast<UINT>(state->webp->frames.size());
            state->canvasWidth = state->webp->width;
            state->canvasHeight = state->webp->height;
            if (SUCCEEDED(beginAnimation(doc, std::move(state), nullptr))) return S_OK;
            return WINCODEC_ERR_BADIMAGE;
        }
    }
    if (!decoder) return FAILED(hr) ? hr : E_FAIL;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(hr = decoder->GetFrame(0, &frame))) return hr;
    UINT wide = 0, high = 0;
    if (FAILED(hr = frame->GetSize(&wide, &high))) return hr;
    if (!wide || !high) return WINCODEC_ERR_BADIMAGE;
    if (count > 1 && !stagedWidth) {
        if (cancel) return S_FALSE;
        auto state = std::make_unique<Animation>();
        state->file = std::move(file);
        state->decoder = decoder;
        state->wic = wic;
        state->count = count;
        state->gif = doc.extension == L"gif";
        state->canvasWidth = wide;
        state->canvasHeight = high;
        if (state->gif) {
            ComPtr<IWICMetadataQueryReader> meta;
            if (SUCCEEDED(decoder->GetMetadataQueryReader(&meta))) {
                state->canvasWidth = metaNumber(meta.Get(), L"/logscrdesc/Width", wide);
                state->canvasHeight = metaNumber(meta.Get(), L"/logscrdesc/Height", high);
            }
        }
        return beginAnimation(doc, std::move(state), frame.Get());
    }
    const unsigned o = orientation(frame.Get());
    doc.imageWidth = o >= 5 ? high : wide;
    doc.imageHeight = o >= 5 ? wide : high;
    if ((stagedWidth && doc.imageWidth != stagedWidth) || (stagedHeight && doc.imageHeight != stagedHeight))
        return WINCODEC_ERR_BADIMAGE;

    bool mayHaveAlpha = true;
    WICPixelFormatGUID pixelFormat{};
    GUID container{};
    const uint64_t area = uint64_t{wide} * high;
    // A cold Shell cache-only lookup can take longer than decoding a 12 MP
    // PNG. Avoid both the lookup and the provisional surface for those files.
    const bool tryPngOverview = allowOverview && o == 1 && area >= 24000000;
    if (SUCCEEDED(decoder->GetContainerFormat(&container)) && container != GUID_ContainerFormatGif &&
        (container != GUID_ContainerFormatPng || tryPngOverview) &&
        SUCCEEDED(frame->GetPixelFormat(&pixelFormat))) {
        // Keep PNG conservative (palette/tRNS). Common JPEG and WebP frames
        // need neither a component lookup nor a transparency query.
        if (container != GUID_ContainerFormatPng && pixelFormat == GUID_WICPixelFormat24bppBGR) {
            mayHaveAlpha = false;
        } else if (container != GUID_ContainerFormatPng && pixelFormat != GUID_WICPixelFormat32bppBGRA &&
                   pixelFormat != GUID_WICPixelFormat32bppPBGRA) {
            ComPtr<IWICComponentInfo> info;
            ComPtr<IWICPixelFormatInfo2> pixelInfo;
            BOOL supportsAlpha = TRUE;
            if (SUCCEEDED(wic->CreateComponentInfo(pixelFormat, &info)) && SUCCEEDED(info.As(&pixelInfo)) &&
                SUCCEEDED(pixelInfo->SupportsTransparency(&supportsAlpha)))
                mayHaveAlpha = supportsAlpha != FALSE;
        }
    }

    if (cancel && cancel->load()) return E_ABORT;
    if (allowOverview && o == 1 && pixelFormat == GUID_WICPixelFormat24bppBGR &&
        ((container == GUID_ContainerFormatJpeg && area >= 6000000) ||
         (container == GUID_ContainerFormatPng && tryPngOverview))) {
        const bool hit = loadOverview(doc);
        if (cancel && cancel->load()) {
            if (hit) releasePixels();
            return E_ABORT;
        }
        if (hit) return S_OK;
    }
    if (container == GUID_ContainerFormatJpeg && o == 1 && pixelFormat == GUID_WICPixelFormat24bppBGR) {
        // Let the JPEG codec downsample in the DCT domain. Do not accept a
        // smaller thumbnail or allocate an intermediate full-resolution frame.
        const auto fit = bounded(wide, high);
        UINT w = static_cast<UINT>(fit.cx), h = static_cast<UINT>(fit.cy);
        ComPtr<IWICBitmapSourceTransform> transform;
        auto format = GUID_WICPixelFormat24bppBGR;
        if (wide > w && SUCCEEDED(frame.As(&transform)) &&
            SUCCEEDED(transform->GetClosestSize(&w, &h)) && w == static_cast<UINT>(fit.cx) &&
            h == static_cast<UINT>(fit.cy) && SUCCEEDED(transform->GetClosestPixelFormat(&format)) &&
            format == GUID_WICPixelFormat24bppBGR) {
            const UINT stride = (w * 3 + 3) & ~3u;
            const UINT bytes = stride * h;
            std::unique_ptr<uint32_t, FreePixels> surface(static_cast<uint32_t*>(
                VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
            if (!surface) return E_OUTOFMEMORY;
            if (SUCCEEDED(transform->CopyPixels(nullptr, w, h, &format, WICBitmapTransformRotate0,
                                                stride, bytes, reinterpret_cast<BYTE*>(surface.get())))) {
                if (cancel && cancel->load()) return E_ABORT;
                pixels_ = surface.release();
                bgrStride_ = stride;
                width_ = w;
                height_ = h;
                identity_ = doc.identity;
                decodedTarget_ = target_;
                intrinsicWidth_ = wide;
                intrinsicHeight_ = high;
                return S_OK;
            }
        }
    }
    if (cancel && cancel->load()) return E_ABORT;
    return loadFrame(doc, wic.Get(), frame.Get(), o, mayHaveAlpha, cancel);
}

SIZE ImageRenderer::bounded(UINT wide, UINT high, bool rotated) const noexcept {
    const UINT limitW = rotated ? target_.height : target_.width;
    const UINT limitH = rotated ? target_.width : target_.height;
    const double pixelScale = std::sqrt(pixelLimit / (static_cast<double>(wide) * high));
    const double scale = std::min({1.0, limitW / static_cast<double>(wide), limitH / static_cast<double>(high), pixelScale});
    const auto dimension = [&](UINT side, UINT limit) {
        const double value = side * scale;
        return std::clamp(static_cast<LONG>(scale == pixelScale ? std::floor(value) : std::round(value)),
                          1L, static_cast<LONG>(limit));
    };
    return {dimension(wide, limitW), dimension(high, limitH)};
}

HRESULT ImageRenderer::loadFrame(PreviewDocument& doc, IWICImagingFactory* wic, IWICBitmapSource* input,
                                 unsigned o, bool mayHaveAlpha, CancelToken cancel) {
    ComPtr<IWICBitmapSource> source = input;
    UINT wide = 0, high = 0;
    HRESULT hr = source->GetSize(&wide, &high);
    if (FAILED(hr) || !wide || !high) return WINCODEC_ERR_BADIMAGE;
    const SIZE fit = bounded(wide, high, o >= 5);
    if (static_cast<UINT>(fit.cx) != wide || static_cast<UINT>(fit.cy) != high) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(hr = wic->CreateBitmapScaler(&scaler))) return hr;
        if (FAILED(hr = scaler->Initialize(source.Get(), static_cast<UINT>(fit.cx), static_cast<UINT>(fit.cy),
                                            doc.extension == L"png" && o == 1 &&
                                                wide <= 4u * fit.cx && high <= 4u * fit.cy
                                                ? WICBitmapInterpolationModeLinear : WICBitmapInterpolationModeFant))) return hr;
        source = scaler;
    }
    UINT scaledWidth = 0, scaledHeight = 0;
    if (FAILED(hr = source->GetSize(&scaledWidth, &scaledHeight))) return hr;
    if (o >= 5) std::swap(scaledWidth, scaledHeight);
    if (!scaledWidth || !scaledHeight || scaledWidth > target_.width || scaledHeight > target_.height ||
        static_cast<uint64_t>(scaledWidth) * scaledHeight > pixelLimit) return WINCODEC_ERR_BADIMAGE;
    const UINT stride = (scaledWidth * 3 + 3) & ~3u;
    const UINT bytes = (stride + (mayHaveAlpha ? scaledWidth : 0u)) * scaledHeight;
    std::unique_ptr<uint32_t, FreePixels> surface(static_cast<uint32_t*>(
        VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_READWRITE)));
    if (!surface) return E_OUTOFMEMORY;
    hr = decodeStill(wic, source.Get(), o, mayHaveAlpha, scaledWidth, scaledHeight, stride,
                     reinterpret_cast<BYTE*>(surface.get()), alphaBounds_, cancel);
    if (cancel && cancel->load()) return E_ABORT;
    if (FAILED(hr)) return hr;
    pixels_ = surface.release();
    bgrStride_ = stride;
    width_ = scaledWidth;
    height_ = scaledHeight;
    identity_ = doc.identity;
    decodedTarget_ = target_;
    intrinsicWidth_ = doc.imageWidth;
    intrinsicHeight_ = doc.imageHeight;
    return S_OK;
}

void ImageRenderer::scanAlpha() noexcept {
    alphaBounds_ = {};
    RECT bounds{static_cast<LONG>(width_), static_cast<LONG>(height_), 0, 0};
    for (UINT y = 0; y < height_; ++y) {
        const auto* row = pixels_ + static_cast<size_t>(y) * width_;
        const auto* end = row + width_;
        const auto* first = std::find_if(row, end, [](uint32_t p) { return p < 0xff000000u; });
        if (first == end) continue;
        const auto* last = end;
        while (last[-1] >= 0xff000000u) --last;
        bounds.left = std::min(bounds.left, static_cast<LONG>(first - row));
        bounds.right = std::max(bounds.right, static_cast<LONG>(last - row));
        bounds.top = std::min(bounds.top, static_cast<LONG>(y));
        bounds.bottom = static_cast<LONG>(y + 1);
    }
    if (!IsRectEmpty(&bounds)) alphaBounds_ = bounds;
}

HRESULT ImageRenderer::loadClipboard(PreviewDocument& doc, IStream* bmp, CancelToken cancel) {
    releasePixels();
    ComPtr<IWICImagingFactory> wic;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(hr = CoCreateInstance(CLSID_WICBmpDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder))) ||
        FAILED(hr = decoder->Initialize(bmp, WICDecodeMetadataCacheOnDemand))) return hr;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(hr = decoder->GetFrame(0, &frame))) return hr;
    if (FAILED(hr = frame->GetSize(&doc.imageWidth, &doc.imageHeight))) return hr;
    return loadFrame(doc, wic.Get(), frame.Get(), 1, true, cancel);
}
void ImageRenderer::adoptStill(ImageRenderer& source) noexcept {
    releasePixels();
    pixels_ = std::exchange(source.pixels_, nullptr);
    overview_ = std::exchange(source.overview_, false);
    width_ = source.width_;
    height_ = source.height_;
    bgrStride_ = source.bgrStride_;
    intrinsicWidth_ = source.intrinsicWidth_;
    intrinsicHeight_ = source.intrinsicHeight_;
    identity_ = source.identity_;
    target_ = decodedTarget_ = source.decodedTarget_;
    alphaBounds_ = source.alphaBounds_;
}

bool ImageRenderer::canReuse(const PreviewDocument& doc, SIZE target) const noexcept {
    return cacheable() && (!idleUntil_ || GetTickCount64() < idleUntil_) &&
        sameIdentity(identity_, doc.identity) && decodedTarget_ == Target{static_cast<UINT>(target.cx), static_cast<UINT>(target.cy)};
}

bool ImageRenderer::reuse(PreviewDocument& doc) noexcept {
    if (animation_ || !pixels_ || (idleUntil_ && GetTickCount64() >= idleUntil_) ||
        !sameIdentity(identity_, doc.identity) || decodedTarget_ != target_) return false;
    idleUntil_ = 0;
    doc.imageWidth = intrinsicWidth_;
    doc.imageHeight = intrinsicHeight_;
    return true;
}

void ImageRenderer::idle() noexcept {
    resetView();
    if (pixels_) idleUntil_ = GetTickCount64() + 5000;
}

bool ImageRenderer::expire() noexcept {
    if (!idleUntil_) return true;
    if (GetTickCount64() < idleUntil_) return false;
    releasePixels();
    return true;
}

void ImageRenderer::releasePixels() noexcept {
    animation_.reset();
    if (pixels_) VirtualFree(pixels_, 0, MEM_RELEASE);
    pixels_ = nullptr;
    bgrStride_ = 0;
    overview_ = false;
    width_ = height_ = 0;
    intrinsicWidth_ = intrinsicHeight_ = 0;
    alphaBounds_ = {};
    identity_ = {};
    idleUntil_ = 0;
    exifRead_ = false;
    std::wstring().swap(exifCamera_);
    std::wstring().swap(exifDate_);
    resetView();
}

void ImageRenderer::reset() noexcept {
    releasePixels();
}

void ImageRenderer::resetView() noexcept {
    zoom_ = actualZoom_ = 1.0f;
    panX_ = panY_ = 0.0f;
    rotation_ = 0;
    actualSize_ = showInfo_ = false;
    pill_ = {};
    dimensionLabel_.clear();
    fileSizeLabel_.clear();
    zoomLabel_.clear();
}

void ImageRenderer::zoom(int direction) noexcept {
    const float from = actualSize_ ? actualZoom_ : zoom_;
    actualSize_ = false;
    zoom_ = direction == 0 ? 1.0f :
        std::clamp(from * (direction > 0 ? 1.2f : 1.0f / 1.2f),
                   std::min(0.2f, actualZoom_), std::max(8.0f, actualZoom_ * 2.0f));
    if (zoom_ <= 1.0f) panX_ = panY_ = 0.0f;
}

void ImageRenderer::toggleFit() noexcept {
    actualSize_ = !actualSize_;
    zoom_ = 1.0f;
    panX_ = panY_ = 0.0f;
}

void ImageRenderer::rotate(int direction) noexcept {
    if (!direction) return;
    rotation_ = (rotation_ + (direction > 0 ? 1u : 3u)) & 3u;
    panX_ = panY_ = 0.0f;
}

uint32_t ImageRenderer::pixel(UINT x, UINT y) const noexcept {
    if (!bgrStride_) return pixels_[y * width_ + x];
    const auto* bits = reinterpret_cast<const BYTE*>(pixels_);
    const auto* p = bits + y * bgrStride_ + x * 3;
    const UINT a = y >= static_cast<UINT>(alphaBounds_.top) && y < static_cast<UINT>(alphaBounds_.bottom)
        ? 255u - bits[bgrStride_ * height_ + y * width_ + x] : 255u;
    return p[0] | (UINT{p[1]} << 8) | (UINT{p[2]} << 16) | (a << 24);
}

bool ImageRenderer::copy(HWND owner) const noexcept {
    if (overview_) return false;
    const bool alpha = !IsRectEmpty(&alphaBounds_);
    if (!bgrStride_) return copyBgraDib(owner, pixels_, width_, height_, alpha, rotation_);
    // Only the clipboard requires an interleaved 32-bit copy of a still.
    std::unique_ptr<uint32_t, FreePixels> expanded(static_cast<uint32_t*>(VirtualAlloc(
        nullptr, width_ * height_ * 4, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
    if (!expanded) return false;
    for (UINT y = 0; y < height_; ++y)
        for (UINT x = 0; x < width_; ++x)
            expanded.get()[y * width_ + x] = pixel(x, y);
    return copyBgraDib(owner, expanded.get(), width_, height_, alpha, rotation_);
}

void ImageRenderer::loadExif(const PreviewDocument& doc) {
    exifRead_ = true;
    if (doc.sourcePath.empty() || !identity_.valid) return;
    const auto input = LocalInput::open(doc.sourcePath, identity_);
    if (!input) return;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateDecoderFromFileHandle(reinterpret_cast<ULONG_PTR>(input.pin.get()), nullptr,
                                               WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetMetadataQueryReader(&reader))) return;
    const auto make = metadataText(reader.Get(), L"/app1/ifd/{ushort=271}", L"/ifd/{ushort=271}");
    exifCamera_ = metadataText(reader.Get(), L"/app1/ifd/{ushort=272}", L"/ifd/{ushort=272}");
    if (!make.empty() && !exifCamera_.starts_with(make))
        exifCamera_ = exifCamera_.empty() ? make : make + L" " + exifCamera_;
    exifDate_ = metadataText(reader.Get(), L"/app1/ifd/exif/{ushort=36867}", L"/ifd/exif/{ushort=36867}");
}

float ImageRenderer::nativePixelDip(float pixelDip) const noexcept {
    // Preserve 1:1 for ordinary images while keeping extreme intrinsic sizes
    // representable in GDI coordinates when a decoder delivered a bounded preview.
    constexpr float maxExtentPx = 1048576.0f;
    const auto longest = std::max(intrinsicWidth_ ? intrinsicWidth_ : width_,
                                  intrinsicHeight_ ? intrinsicHeight_ : height_);
    return pixelDip * std::min(1.0f, maxExtentPx / static_cast<float>(std::max(1u, longest)));
}

void ImageRenderer::arrange(D2DContext& gfx, Buttons& buttons, const PreviewDocument& doc,
                            D2D1_RECT_F viewport, bool svgSource) {
    pill_ = {};
    const float wide = viewport.right - viewport.left, tall = viewport.bottom - viewport.top;
    if (svgSource || !pixels_ || wide <= 0.0f || tall <= 0.0f) return;
    const auto iw = intrinsicWidth_ ? intrinsicWidth_ : width_;
    const auto ih = intrinsicHeight_ ? intrinsicHeight_ : height_;
    const bool sideways = (rotation_ & 1u) != 0;
    const auto sw = static_cast<float>(sideways ? height_ : width_);
    const auto sh = static_cast<float>(sideways ? width_ : height_);
    const float fit = std::min(wide / sw, tall / sh);
    actualZoom_ = (nativePixelDip(gfx.pixelDip()) * static_cast<float>(sideways ? ih : iw) / sw) / fit;
    const auto& m = tokens_.metrics;
    constexpr std::array<float, maxPillButtons> widths{36.0f, 48.0f, 36.0f, 62.0f, 40.0f, 60.0f};
    constexpr float controlsWidth = std::accumulate(widths.begin(), widths.end(), 0.0f);
    const float w = std::min(controlsWidth + 2.0f * m.pillPadX + 5.0f * m.pillGap, wide - tokens_.spacing.lg);
    if (w < 155.0f || tall < m.pillHeight + m.pillBottomMargin) return;
    zoomLabel_ = std::to_wstring(std::lround(std::clamp(scale() * 100.0f, 1.0f, 99999.0f))) + L"%";
    const PillKey key{LayoutBox(viewport), gfx.dpi(), w, m.pillHeight, m.pillBottomMargin,
        m.pillPadX, m.pillGap, tokens_.spacing.xs, tokens_.spacing.xs, widths, 6};
    const auto& layout = pillLayout_.get(key, [&] { return arrangePill(viewport, key); });
    pill_ = layout.bounds;
    dividers_[0] = (layout.buttons[2].right + layout.buttons[3].left) * .5f;
    dividers_[1] = (layout.buttons[4].right + layout.buttons[5].left) * .5f;
    size_t index = 0;
    const auto add = [&](Action action, const wchar_t* label, const wchar_t* glyph, const wchar_t* en,
                         const wchar_t* zh, bool active = false) {
        const auto bounds = layout.buttons[index++];
        if (boxWidth(bounds) >= 4)
            buttons.add({action, bounds, label, doc.zh ? zh : en, glyph, true, active});
    };
    add(Action::ImageZoomOut, L"−", L"\uE71F", L"Zoom out", L"缩小");
    add(Action::ImageFit, zoomLabel_.c_str(), nullptr,
        actualSize_ ? L"Fit to window" : L"Actual size (1:1)",
        actualSize_ ? L"适应窗口" : L"原始大小 (1:1)", actualSize_);
    add(Action::ImageZoomIn, L"+", L"\uE8A3", L"Zoom in", L"放大");
    add(Action::ImageRotate, L"90°", L"\uE7AD" L"90°", L"Rotate (R / L)", L"旋转 (R / L)");
    add(Action::ImageCopy, L"Copy", L"\uE8C8", L"Copy image (Ctrl+C)", L"复制图片 (Ctrl+C)");
    add(Action::ImageInfo, L"EXIF", L"\uE946" L"EXIF", L"Image information", L"图片信息", showInfo_);
    if (showInfo_) {
        if (!exifRead_) loadExif(doc);
        dimensionLabel_ = std::to_wstring((rotation_ & 1u) ? ih : iw) + L" × " +
            std::to_wstring((rotation_ & 1u) ? iw : ih) + L" px";
        if (!doc.extension.empty()) dimensionLabel_ += L"  ·  " + doc.extension;
        fileSizeLabel_ = humanSize(doc.fileSize, doc.zh);
    }
}

void ImageRenderer::draw(D2DContext& gfx, const ThemePalette& palette, D2D1_RECT_F viewport) {
    drawImage(gfx, palette, viewport);
    if (pill_.right <= pill_.left) return;
    const auto& m = tokens_.metrics;
    const auto& e = tokens_.elevation;
    gfx.frostedCapsule(pill_, palette.pill, palette.pillEdge, e.pillShadowAlpha);
    for (const auto x : dividers_)
        gfx.pillDivider(pill_, x, palette.secondaryForeground);
    if (!showInfo_) return;
    const float bottom = pill_.top - tokens_.spacing.sm;
    const float available = bottom - viewport.top;
    const bool camera = !exifCamera_.empty() && available >= 68.0f;
    const bool date = !exifDate_.empty() && available >= (camera ? 87.0f : 68.0f);
    const float h = 49.0f + (camera ? 19.0f : 0.0f) + (date ? 19.0f : 0.0f);
    if (h > available) return;
    const D2D1_RECT_F badge{pill_.left, bottom - h, pill_.right, bottom};
    gfx.floatingPill(badge, m.badgeRadius, palette.pill, palette.pillEdge, e.badgeShadowAlpha);
    D2D1_RECT_F line{badge.left + 12, badge.top + 4, badge.right - 12, badge.top + 26};
    drawLabel(gfx, UiFont::Normal, dimensionLabel_, line, palette.foreground, true);
    const auto transformLabel = fileSizeLabel_ + L"  ·  " + zoomLabel_ +
        L"  ·  " + std::to_wstring(rotation_ * 90u) + L"°";
    const std::wstring* detail[]{&transformLabel, camera ? &exifCamera_ : nullptr, date ? &exifDate_ : nullptr};
    for (const auto* text : detail) {
        if (!text) continue;
        line.top += 19;
        line.bottom += 19;
        drawLabel(gfx, UiFont::Meta, *text, line, palette.secondaryForeground, true);
    }
}

void ImageRenderer::drawImage(D2DContext& gfx, const ThemePalette& palette, D2D1_RECT_F viewport) {
    if (!pixels_) return;
    const float width = viewport.right - viewport.left, height = viewport.bottom - viewport.top;
    if (width <= 0 || height <= 0) return;
    const bool sideways = (rotation_ & 1u) != 0;
    const auto sw = static_cast<float>(sideways ? height_ : width_);
    const auto sh = static_cast<float>(sideways ? width_ : height_);
    const float baseFit = std::min(width / sw, height / sh);
    const auto iw = static_cast<float>(intrinsicWidth_ ? intrinsicWidth_ : width_);
    const auto ih = static_cast<float>(intrinsicHeight_ ? intrinsicHeight_ : height_);
    const float nativeDip = nativePixelDip(gfx.pixelDip());
    const float fit = baseFit * zoom_;
    const float w = actualSize_ ? (sideways ? ih : iw) * nativeDip : sw * fit;
    const float h = actualSize_ ? (sideways ? iw : ih) * nativeDip : sh * fit;
    const float maxX = std::max(0.0f, (w - width) * 0.5f), maxY = std::max(0.0f, (h - height) * 0.5f);
    panX_ = std::clamp(panX_, -maxX, maxX);
    panY_ = std::clamp(panY_, -maxY, maxY);
    const float x = viewport.left + (width - w) * 0.5f + panX_;
    const float y = viewport.top + (height - h) * 0.5f + panY_;
    const RECT dest = gfx.pixels({x, y, x + w, y + h});
    const RECT view = gfx.pixels(viewport);
    const int dw = dest.right - dest.left, dh = dest.bottom - dest.top;
    if (dw <= 0 || dh <= 0) return;
    if (!gfx.intersectsBand(viewport.top, viewport.bottom)) return;
    DcClip clip(gfx.dc(), view);
    // At fit scale, rounding often leaves just one column of matte. Avoid
    // clearing the entire image behind the opaque BGR and checkerboard passes.
    if (dest.left > view.left) gfx.fill({viewport.left, viewport.top, x, viewport.bottom}, palette.mediaMatte);
    if (dest.right < view.right) gfx.fill({x + w, viewport.top, viewport.right, viewport.bottom}, palette.mediaMatte);
    if (dest.top > view.top) gfx.fill({viewport.left, viewport.top, viewport.right, y}, palette.mediaMatte);
    if (dest.bottom < view.bottom) gfx.fill({viewport.left, y + h, viewport.right, viewport.bottom}, palette.mediaMatte);
    if (rotation_) {
        drawRotated(gfx, palette, dest, view);
        return;
    }

    const bool alpha = !IsRectEmpty(&alphaBounds_);
    const bool shrink = static_cast<UINT>(dw) < width_ || static_cast<UINT>(dh) < height_;
    if (bgrStride_ && !shrink) {
        stretchBgr(gfx, dest, view, reinterpret_cast<const BYTE*>(pixels_), bgrStride_, width_, height_);
    } else {
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
        bmi.bmiHeader.biWidth = static_cast<LONG>(width_);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(height_);
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = bgrStride_ ? 24 : 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        const int mode = !alpha && shrink ? HALFTONE : COLORONCOLOR;
        const int oldMode = SetStretchBltMode(gfx.dc(), mode);
        if (mode == HALFTONE) SetBrushOrgEx(gfx.dc(), 0, 0, nullptr);
        const int drawn = StretchDIBits(gfx.dc(), dest.left, dest.top, dw, dh, 0, 0, static_cast<int>(width_),
                                       static_cast<int>(height_), pixels_, &bmi, DIB_RGB_COLORS, SRCCOPY);
        if (oldMode) SetStretchBltMode(gfx.dc(), oldMode);
        if (drawn <= 0) {
            gfx.fill(viewport, palette.mediaMatte);
            return;
        }
    }
    if (!alpha) return;

    // GDI ignores the alpha byte. Composite only the visible region that can
    // contain transparency, using the original premultiplied scaled pixels.
    const auto left = dest.left + MulDiv(alphaBounds_.left, dw, static_cast<int>(width_)) - 2;
    const auto top = dest.top + MulDiv(alphaBounds_.top, dh, static_cast<int>(height_)) - 2;
    const auto right = dest.left + MulDiv(alphaBounds_.right, dw, static_cast<int>(width_)) + 2;
    const auto bottom = dest.top + MulDiv(alphaBounds_.bottom, dh, static_cast<int>(height_)) + 2;
    RECT region{left, top, right, bottom};
    const RECT surface = gfx.bandBounds();
    if (!IntersectRect(&region, &region, &dest) || !IntersectRect(&region, &region, &view) ||
        !IntersectRect(&region, &region, &surface)) return;
    auto* bits = gfx.writablePixels();
    const uint32_t matte = bgra(palette.mediaMatte), edge = bgra(palette.border);
    const unsigned tile = static_cast<unsigned>(std::max(1, gfx.px(10)));
    const uint64_t step = (static_cast<uint64_t>(width_) << 20) / static_cast<unsigned>(dw);
    const uint64_t u0 = step * static_cast<unsigned>(region.left - dest.left);
    for (LONG py = region.top; py < region.bottom; ++py) {
        const auto localY = static_cast<unsigned>(py - dest.top);
        const UINT row = static_cast<UINT>(static_cast<size_t>(localY) * height_ / static_cast<unsigned>(dh));
        auto* out = bits + static_cast<size_t>(py - surface.top) * gfx.width() + static_cast<size_t>(region.left);
        uint64_t u = u0;
        for (LONG px = region.left; px < region.right; ++px, ++out, u += step) {
            const uint32_t p = pixel(static_cast<UINT>(u >> 20), row);
            if (p >= 0xff000000u) { *out = p; continue; }
            const uint32_t back = ((static_cast<unsigned>(px - dest.left) / tile + localY / tile) & 1u) ? edge : matte;
            *out = onChecker(p, back);
        }
    }
}

void ImageRenderer::drawRotated(D2DContext& gfx, const ThemePalette& palette, RECT dest, RECT view) const noexcept {
    RECT region{};
    const RECT surface = gfx.bandBounds();
    if (!IntersectRect(&region, &dest, &view) || !IntersectRect(&region, &region, &surface)) return;
    auto* bits = gfx.writablePixels();
    const bool sideways = (rotation_ & 1u) != 0;
    const UINT rw = sideways ? height_ : width_, rh = sideways ? width_ : height_;
    const auto dw = static_cast<UINT>(dest.right - dest.left), dh = static_cast<UINT>(dest.bottom - dest.top);
    const uint64_t step = (uint64_t{rw} << 24) / dw;
    const auto start = static_cast<UINT>(region.left - dest.left);
    const unsigned tile = static_cast<unsigned>(std::max(1, gfx.px(10)));
    const uint32_t matte = bgra(palette.mediaMatte), edge = bgra(palette.border);
    for (LONG y = region.top; y < region.bottom; ++y) {
        const auto localY = static_cast<UINT>(y - dest.top);
        const UINT sy = static_cast<UINT>((uint64_t{2} * localY + 1) * rh / (uint64_t{2} * dh));
        auto* out = bits + static_cast<size_t>(y - surface.top) * gfx.width() + static_cast<size_t>(region.left);
        uint64_t u = step * start + step / 2;
        auto localX = start;
        for (LONG x = region.left; x < region.right; ++x, ++out, ++localX, u += step) {
            const UINT sx = static_cast<UINT>(u >> 24);
            const uint32_t p = rotation_ == 1 ? pixel(sy, height_ - 1 - sx) :
                rotation_ == 2 ? pixel(width_ - 1 - sx, height_ - 1 - sy) : pixel(width_ - 1 - sy, sx);
            *out = p >= 0xff000000u ? p : onChecker(p, ((localX / tile + localY / tile) & 1u) ? edge : matte);
        }
    }
}
}  // namespace fp::ui
