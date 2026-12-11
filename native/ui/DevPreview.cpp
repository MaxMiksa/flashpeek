#include "DevPreview.h"
#ifdef FLASHPEEK_ENABLE_DEV_PREVIEW
#include <algorithm>
#include <cmath>
#include <utility>
#include <wincodec.h>

namespace fp::ui {
namespace {
template<class Group, size_t N>
bool bounded(const Group& group, const design_tokens::detail::TokenField<Group, float> (&fields)[N], float limit) {
    for (const auto& field : fields)
        if (group.*field.member > limit) return false;
    return true;
}

bool usableTheme(const DesignTokens& t) {
    using namespace design_tokens::detail;
    const auto& m = t.metrics;
    const auto& type = t.typography;
    if (!bounded(type, TypographyTokensFields, 128) || !bounded(t.elevation, ElevationTokensFields, 128) ||
        !bounded(t.spacing, SpacingTokensFields, 128) || !bounded(t.radius, RadiusTokensFields, 128) ||
        !bounded(m, MetricTokensFields, 2048)) return false;
    for (const auto& field : TypographyTokensFields)
        if (field.key.ends_with("Size") && type.*field.member < 1) return false;
    return type.pdfLineHeight >= 1 && type.textLineHeightScale >= .5f && type.textLineHeightScale <= 4 &&
        m.outlineRailMinWidth <= m.outlineRailWidth && m.pdfThumbRailMinWidth <= m.pdfThumbRailWidth &&
        m.scrollbarWidth <= m.scrollbarHotWidth && m.scrollbarHotWidth <= 24 &&
        m.topBarHeight >= 16 && m.topBarHeight <= 160 && m.pillHeight >= 12 && m.pillHeight <= 128 &&
        m.mediaTimelineHeight <= 64;
}

void diagnostic(const std::wstring& message) {
    OutputDebugStringW((L"FlashPeek developer preview: " + message + L"\n").c_str());
}

struct WicApartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~WicApartment() { if (SUCCEEDED(status)) CoUninitialize(); }
};

uint32_t over(uint32_t dst, uint32_t src, unsigned opacity) noexcept {
    const unsigned remaining = 255 - (((src >> 24) * opacity + 127) / 255);
    const auto channel = [&](unsigned shift) {
        return ((((src >> shift) & 255) * opacity + ((dst >> shift) & 255) * remaining + 127) / 255) << shift;
    };
    return channel(0) | channel(8) | channel(16);
}
} // namespace

bool differentTypography(const DesignTokens& a, const DesignTokens& b) noexcept {
    for (const auto& field : design_tokens::detail::TypographyTokensFields)
        if (a.typography.*field.member != b.typography.*field.member) return true;
    return false;
}

DevPreview::DevPreview(DevPreviewOptions options) : options_(std::move(options)) {}

void DevPreview::start(HWND window, DesignTokens& current) {
    if (started_) return;
    started_ = true;
    if (!options_.tokenPath.empty()) {
        // Arm first, so an atomic replacement during the initial load isn't lost.
        if (!tokenWatch_.start(options_.tokenPath, {}, [window](bool available) {
            if (available) PostMessageW(window, devTokensChangedMessage, 0, 0);
        }, 60)) diagnostic(L"Could not watch the design token file.");
        DesignTokens candidate;
        if (readTokens(candidate)) current = candidate;
    }
    if (!options_.mockupPath.empty() && !decodeMockup())
        diagnostic(L"Could not decode the mockup image (maximum 24 megapixels).");
}

bool DevPreview::readTokens(DesignTokens& candidate) const {
    if (options_.tokenPath.empty()) return false;
    candidate = defaultDesignTokens();
    std::wstring error;
    if (!loadDesignTokensFile(options_.tokenPath, candidate, error)) {
        diagnostic(error);
        return false;
    }
    if (usableTheme(candidate)) return true;
    diagnostic(L"Token dimensions or ranges are invalid for the UI.");
    return false;
}

bool DevPreview::decodeMockup() {
    const WicApartment apartment;
    if (FAILED(apartment.status) && apartment.status != RPC_E_CHANGED_MODE) return false;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converted;
    UINT w = 0, h = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(options_.mockupPath.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) || !w || !h ||
        uint64_t{w} * h > 24'000'000 || FAILED(factory->CreateFormatConverter(&converted)) ||
        FAILED(converted->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    std::vector<uint32_t> pixels(size_t{w} * h);
    if (FAILED(converted->CopyPixels(nullptr, w * 4, static_cast<UINT>(pixels.size() * 4),
                                     reinterpret_cast<BYTE*>(pixels.data())))) return false;
    mockup_ = std::move(pixels);
    imageWidth_ = w;
    imageHeight_ = h;
    return true;
}

bool DevPreview::handleMockupKey(WPARAM key, bool repeated) noexcept {
    if (mockup_.empty()) return false;
    switch (key) {
    case 'M': if (!repeated) show_ = !show_; return true;
    case 'D': if (!repeated) split_ = !split_; return true;
    case VK_OEM_4: if (!repeated) options_.opacity = std::max(20u, options_.opacity) - 10; return true;
    case VK_OEM_6: if (!repeated) options_.opacity = std::min(100u, options_.opacity + 10); return true;
    default: return false;
    }
}

void DevPreview::composite(D2DContext& gfx, D2D1_COLOR_F background) {
    const UINT width = gfx.width(), height = gfx.height();
    if (!width || !height) return;
    const double factor = std::min(static_cast<double>(width) / imageWidth_, static_cast<double>(height) / imageHeight_);
    const UINT w = std::clamp(static_cast<UINT>(std::lround(imageWidth_ * factor)), 1u, width);
    const UINT h = std::clamp(static_cast<UINT>(std::lround(imageHeight_ * factor)), 1u, height);
    const UINT x = (width - w) / 2, y = (height - h) / 2;
    if (w != fittedWidth_) {
        columns_.resize(w);
        for (UINT i = 0; i < w; ++i) columns_[i] = static_cast<UINT>(uint64_t{i} * imageWidth_ / w);
        fittedWidth_ = w;
    }
    auto* bits = gfx.writablePixels();
    if (!bits) return;
    const UINT midpoint = split_ ? width / 2 : 0;
    if (split_) {
        const auto matte = bgra(background);
        for (UINT row = 0; row < height; ++row) {
            auto* dest = bits + size_t{row} * width;
            std::fill(dest + midpoint, dest + (row >= y && row < y + h ? std::max(midpoint, x) : width), matte);
            if (row >= y && row < y + h) std::fill(dest + std::max(midpoint, x + w), dest + width, matte);
        }
    }
    const unsigned opacity = split_ ? 255 : (options_.opacity * 255 + 50) / 100;
    if (!opacity) return;
    const auto matte = bgra(background);
    for (UINT row = 0; row < h; ++row) {
        auto* dest = bits + size_t{row + y} * width + x;
        const auto* source = mockup_.data() + static_cast<size_t>(uint64_t{row} * imageHeight_ / h) * imageWidth_;
        for (UINT i = midpoint > x ? midpoint - x : 0; i < w; ++i)
            dest[i] = over(split_ ? matte : dest[i], source[columns_[i]], opacity);
    }
}

void DevPreview::draw(D2DContext& gfx, const ThemePalette& palette) {
    if (!show_ || mockup_.empty()) return;
    composite(gfx, palette.background);
    const auto size = gfx.size();
    const auto& t = gfx.tokens();
    const float inset = t.spacing.sm;
    const float width = split_ ? 108.0f : 164.0f;
    const float h = std::max(23.0f, t.typography.uiMetaSize + 6);
    const D2D1_RECT_F pill{std::max(inset, size.width - width - inset), size.height - h - inset,
                          size.width - inset, size.height - inset};
    if (pill.right <= pill.left || pill.top < 0) return;
    gfx.rounded(pill, t.metrics.badgeRadius, &palette.pill, &palette.pillEdge);
    const auto label = split_ ? std::wstring(L"Mockup Split") :
        L"Mockup " + std::to_wstring(options_.opacity) + L"% (Overlay)";
    drawLabel(gfx, UiFont::Meta, label, pill, palette.secondaryForeground, true);
}

} // namespace fp::ui
#endif
