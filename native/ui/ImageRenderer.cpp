#include "ImageRenderer.h"
#include "RichSupport.h"
#include "UiInput.h"
#include "../core/ThemeTokens.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <propvarutil.h>
#include <wincodec.h>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace fp::ui {
namespace {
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

WICBitmapTransformOptions transform(unsigned o) {
    switch (o) {
    case 2: return WICBitmapTransformFlipHorizontal;
    case 3: return WICBitmapTransformRotate180;
    case 4: return WICBitmapTransformFlipVertical;
    case 5: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
    case 6: return WICBitmapTransformRotate90;
    case 7: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
    case 8: return WICBitmapTransformRotate270;
    default: return WICBitmapTransformRotate0;
    }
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
}  // namespace

struct ImageRenderer::Animation {
    std::unique_ptr<void, LocalInput::Close> file;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> decoder;
    std::unique_ptr<WebpAnimation> webp;
    UINT count = 0, index = 0, delay = 100, canvasWidth = 0, canvasHeight = 0, disposal = 0;
    RECT previous{};
    bool gif = false;
    std::unique_ptr<uint32_t, FreePixels> undo; // Only for GIF Restore Previous.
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
    // WIC borrows this memory. Free even large encoded frames with the OS,
    // not with the process heap, after their decoder and frame are released.
    std::unique_ptr<uint8_t, FreePixels> encoded;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame = first;
    UINT x = 0, y = 0, delay = 100, disposal = 0;
    bool replace = !a.gif;
    if (a.webp) {
        const auto& f = a.webp->frames[index];
        x = f.x; y = f.y; delay = f.delay; disposal = f.dispose ? 2u : 0u; replace = f.replace;
        const size_t header = f.alphaChunk ? 30 : 12;
        const size_t length = header + f.bytes;
        encoded.reset(static_cast<uint8_t*>(VirtualAlloc(nullptr, length, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
        if (!encoded) return E_OUTOFMEMORY;
        auto* bytes = encoded.get();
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
    std::unique_ptr<uint32_t, FreePixels> scratch;
    if (bytes) {
        uint32_t* out = pixels_;
        if (!direct) {
            scratch.reset(static_cast<uint32_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
            if (!scratch) return E_OUTOFMEMORY;
            out = scratch.get();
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
    a.undo.reset();
    if (disposal == 3 && bytes)
        a.undo.reset(static_cast<uint32_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
    if (scratch) {
        for (UINT row = 0; row < fh; ++row) {
            auto* out = pixels_ + (static_cast<size_t>(r.top) + row) * width_ + r.left;
            const auto* in = scratch.get() + static_cast<size_t>(row) * fw;
            if (a.undo) std::copy_n(out, fw, a.undo.get() + static_cast<size_t>(row) * fw);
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

HRESULT ImageRenderer::load(PreviewDocument& doc, UINT stagedWidth, UINT stagedHeight) {
    releasePixels();
    const std::wstring path = doc.sourcePath.starts_with(L"\\\\?\\") ? doc.sourcePath : L"\\\\?\\" + doc.sourcePath;
    const bool mayAnimate = doc.extension == L"gif" || doc.extension == L"webp";
    const HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE | (mayAnimate ? FILE_SHARE_WRITE : 0), nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    std::unique_ptr<void, LocalInput::Close> file(raw);
    if (!verifiedImage(raw, doc.identity)) return HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
    ComPtr<IWICImagingFactory> wic;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapDecoder> decoder;
    hr = wic->CreateDecoderFromFileHandle(reinterpret_cast<ULONG_PTR>(raw), nullptr,
                                          WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) && doc.extension != L"webp") return hr;
    UINT count = 0;
    if (mayAnimate && decoder) decoder->GetFrameCount(&count);
    if (mayAnimate && count <= 1 && doc.extension == L"webp" && !stagedWidth) {
        if (auto webp = openWebpAnimation(raw, doc.identity.size)) {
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
    ComPtr<IWICComponentInfo> info;
    ComPtr<IWICPixelFormatInfo2> pixelInfo;
    BOOL supportsAlpha = TRUE;
    GUID container{};
    // Indexed GIF/PNG can carry palette alpha even if their pixel format
    // doesn't advertise a standalone alpha channel.
    if (SUCCEEDED(decoder->GetContainerFormat(&container)) && container != GUID_ContainerFormatPng &&
        container != GUID_ContainerFormatGif && SUCCEEDED(frame->GetPixelFormat(&pixelFormat)) &&
        SUCCEEDED(wic->CreateComponentInfo(pixelFormat, &info)) && SUCCEEDED(info.As(&pixelInfo)) &&
        SUCCEEDED(pixelInfo->SupportsTransparency(&supportsAlpha)))
        mayHaveAlpha = supportsAlpha != FALSE;

    return loadFrame(doc, wic.Get(), frame.Get(), o, mayHaveAlpha);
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
                                 unsigned o, bool mayHaveAlpha) {
    ComPtr<IWICBitmapSource> source = input;
    UINT wide = 0, high = 0;
    HRESULT hr = source->GetSize(&wide, &high);
    if (FAILED(hr) || !wide || !high) return WINCODEC_ERR_BADIMAGE;
    const SIZE fit = bounded(wide, high, o >= 5);
    if (static_cast<UINT>(fit.cx) != wide || static_cast<UINT>(fit.cy) != high) {
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(hr = wic->CreateBitmapScaler(&scaler))) return hr;
        if (FAILED(hr = scaler->Initialize(source.Get(), static_cast<UINT>(fit.cx), static_cast<UINT>(fit.cy),
                                            WICBitmapInterpolationModeFant))) return hr;
        source = scaler;
    }
    if (o != 1) {
        ComPtr<IWICBitmapFlipRotator> rotator;
        if (FAILED(hr = wic->CreateBitmapFlipRotator(&rotator))) return hr;
        if (FAILED(hr = rotator->Initialize(source.Get(), transform(o)))) return hr;
        source = rotator;
    }
    ComPtr<IWICFormatConverter> converted;
    if (FAILED(hr = wic->CreateFormatConverter(&converted))) return hr;
    hr = converted->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                               nullptr, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) return hr;
    UINT scaledWidth = 0, scaledHeight = 0;
    if (FAILED(hr = converted->GetSize(&scaledWidth, &scaledHeight))) return hr;
    if (!scaledWidth || !scaledHeight || scaledWidth > target_.width || scaledHeight > target_.height ||
        static_cast<uint64_t>(scaledWidth) * scaledHeight > pixelLimit) return WINCODEC_ERR_BADIMAGE;
    const UINT stride = scaledWidth * static_cast<UINT>(sizeof(uint32_t));
    const UINT bytes = stride * scaledHeight;
    // WIC writes into the final bounded surface, with no application heap copy.
    pixels_ = static_cast<uint32_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!pixels_) return E_OUTOFMEMORY;
    hr = converted->CopyPixels(nullptr, stride, bytes, reinterpret_cast<BYTE*>(pixels_));
    if (FAILED(hr)) {
        releasePixels();
        return hr;
    }
    width_ = scaledWidth;
    height_ = scaledHeight;
    if (mayHaveAlpha) scanAlpha();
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

HRESULT ImageRenderer::loadClipboard(PreviewDocument& doc, std::span<uint8_t> bmp) {
    releasePixels();
    ComPtr<IWICImagingFactory> wic;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(hr = createMemoryDecoder(wic.Get(), bmp, decoder))) return hr;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(hr = decoder->GetFrame(0, &frame))) return hr;
    if (FAILED(hr = frame->GetSize(&doc.imageWidth, &doc.imageHeight))) return hr;
    return loadFrame(doc, wic.Get(), frame.Get(), 1, true);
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

bool ImageRenderer::copy(HWND owner) const noexcept {
    return copyBgraDib(owner, pixels_, width_, height_, !IsRectEmpty(&alphaBounds_), rotation_);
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
    const float available = bottom - (viewport.top + m.topBarHeight);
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
    DcClip clip(gfx.dc(), view);
    if (dest.left > view.left || dest.top > view.top || dest.right < view.right || dest.bottom < view.bottom)
        gfx.fill(viewport, palette.mediaMatte);
    if (rotation_) {
        drawRotated(gfx, palette, dest, view);
        return;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = static_cast<LONG>(width_);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(height_);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    const bool alpha = !IsRectEmpty(&alphaBounds_);
    const int mode = !alpha && (dw < bmi.bmiHeader.biWidth || dh < -bmi.bmiHeader.biHeight) ? HALFTONE : COLORONCOLOR;
    const int oldMode = SetStretchBltMode(gfx.dc(), mode);
    if (mode == HALFTONE) SetBrushOrgEx(gfx.dc(), 0, 0, nullptr);
    const int drawn = StretchDIBits(gfx.dc(), dest.left, dest.top, dw, dh, 0, 0, static_cast<int>(width_),
                                   static_cast<int>(height_), pixels_, &bmi, DIB_RGB_COLORS, SRCCOPY);
    if (oldMode) SetStretchBltMode(gfx.dc(), oldMode);
    if (drawn <= 0) {
        gfx.fill(viewport, palette.mediaMatte);
        return;
    }
    if (!alpha) return;

    // GDI ignores the alpha byte. Composite only the visible region that can
    // contain transparency, using the original premultiplied scaled pixels.
    const auto left = dest.left + MulDiv(alphaBounds_.left, dw, static_cast<int>(width_)) - 2;
    const auto top = dest.top + MulDiv(alphaBounds_.top, dh, static_cast<int>(height_)) - 2;
    const auto right = dest.left + MulDiv(alphaBounds_.right, dw, static_cast<int>(width_)) + 2;
    const auto bottom = dest.top + MulDiv(alphaBounds_.bottom, dh, static_cast<int>(height_)) + 2;
    RECT region{left, top, right, bottom};
    const RECT surface{0, 0, static_cast<LONG>(gfx.width()), static_cast<LONG>(gfx.height())};
    if (!IntersectRect(&region, &region, &dest) || !IntersectRect(&region, &region, &view) ||
        !IntersectRect(&region, &region, &surface)) return;
    auto* bits = gfx.writablePixels();
    const uint32_t matte = bgra(palette.mediaMatte), edge = bgra(palette.border);
    const unsigned tile = static_cast<unsigned>(std::max(1, gfx.px(10)));
    const uint64_t step = (static_cast<uint64_t>(width_) << 20) / static_cast<unsigned>(dw);
    const uint64_t u0 = step * static_cast<unsigned>(region.left - dest.left);
    for (LONG py = region.top; py < region.bottom; ++py) {
        const auto localY = static_cast<unsigned>(py - dest.top);
        const size_t row = static_cast<size_t>(localY) * height_ / static_cast<unsigned>(dh);
        const auto* source = pixels_ + row * width_;
        auto* out = bits + static_cast<size_t>(py) * gfx.width() + static_cast<size_t>(region.left);
        uint64_t u = u0;
        for (LONG px = region.left; px < region.right; ++px, ++out, u += step) {
            const uint32_t p = source[u >> 20];
            if (p >= 0xff000000u) { *out = p; continue; }
            const uint32_t back = ((static_cast<unsigned>(px - dest.left) / tile + localY / tile) & 1u) ? edge : matte;
            *out = onChecker(p, back);
        }
    }
}

void ImageRenderer::drawRotated(D2DContext& gfx, const ThemePalette& palette, RECT dest, RECT view) const noexcept {
    RECT region{};
    const RECT surface{0, 0, static_cast<LONG>(gfx.width()), static_cast<LONG>(gfx.height())};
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
        auto* out = bits + static_cast<size_t>(y) * gfx.width() + static_cast<size_t>(region.left);
        const uint32_t* base = rotation_ == 1 ? pixels_ + size_t{height_ - 1} * width_ + sy :
            rotation_ == 2 ? pixels_ + size_t{height_ - 1 - sy} * width_ + width_ - 1 :
            pixels_ + width_ - 1 - sy;
        const auto stride = rotation_ == 1 ? -static_cast<ptrdiff_t>(width_) :
            rotation_ == 2 ? ptrdiff_t{-1} : static_cast<ptrdiff_t>(width_);
        uint64_t u = step * start + step / 2;
        auto localX = start;
        for (LONG x = region.left; x < region.right; ++x, ++out, ++localX, u += step) {
            const uint32_t p = base[static_cast<ptrdiff_t>(u >> 24) * stride];
            *out = p >= 0xff000000u ? p : onChecker(p, ((localX / tile + localY / tile) & 1u) ? edge : matte);
        }
    }
}
}  // namespace fp::ui
