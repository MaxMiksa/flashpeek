#pragma once
#include "../core/PreviewModel.h"
#include <wincodec.h>
#include <wrl.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <d2d1_3.h>
#include <d3d11.h>
#include <cwchar>
#include <shlwapi.h>
#include <xmllite.h>

#pragma comment(lib, "xmllite.lib")
#pragma comment(lib, "shlwapi.lib")

namespace fp::svg_engine {
using Microsoft::WRL::ComPtr;
namespace {
struct Library {
    explicit Library(const wchar_t* name) : handle(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {}
    ~Library() { if (handle) FreeLibrary(handle); }
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    template<class Function> Function get(const char* name) const noexcept {
        const auto address = handle ? GetProcAddress(handle, name) : nullptr;
        Function result{};
        static_assert(sizeof(result) == sizeof(address));
        std::memcpy(&result, &address, sizeof(result));
        return result;
    }
    HMODULE handle;
};

bool listed(std::wstring_view value, std::wstring_view names) {
    while (!names.empty()) {
        const auto split = names.find(L' ');
        if (value == names.substr(0, split)) return true;
        if (split == names.npos) break;
        names.remove_prefix(split + 1);
    }
    return false;
}
void appendAttribute(std::wstring& xml, std::wstring_view name, std::wstring_view value) {
    xml += L' '; xml += name; xml += L"=\"";
    size_t start = 0;
    for (size_t i = 0; i < value.size(); ++i) {
        const auto c = value[i];
        if (c != L'&' && c != L'<' && c != L'"') continue;
        xml.append(value.substr(start, i - start));
        start = i + 1;
        switch (c) {
        case L'&': xml += L"&amp;"; break;
        case L'<': xml += L"&lt;"; break;
        case L'"': xml += L"&quot;"; break;
        }
    }
    xml.append(value.substr(start));
    xml += L'"';
}

bool safePaint(std::wstring_view value) {
    // A function's arguments are checked against narrower alphabets below.
    size_t p = 0;
    for (; p < value.size() && value[p] != L'('; ++p) {
        switch (value[p]) {
        case L'\\': case L'@': case L'"': case L'\'': case L'/': case L':': return false;
        }
    }
    if (p == value.size()) return true;
    if (!value.ends_with(L')')) return false;
    if (p == 3 && value.starts_with(L"url(#") && value.size() > 6)
        return value.substr(5, value.size() - 6).find_first_not_of(
            L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.:") == value.npos;
    return listed(value.substr(0, p), L"rgb rgba hsl hsla") &&
        value.substr(p + 1, value.size() - p - 2).find_first_not_of(L"0123456789.%+-, \t") == value.npos;
}
constexpr std::wstring_view presentation = L"clip-path clip-rule color display fill fill-opacity fill-rule opacity "
    L"overflow stop-color stop-opacity stroke stroke-dasharray stroke-dashoffset stroke-linecap stroke-linejoin "
    L"stroke-miterlimit stroke-opacity stroke-width visibility";
std::wstring_view trim(std::wstring_view s) {
    const auto first = s.find_first_not_of(L" \r\n\t");
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(L" \r\n\t") - first + 1);
}
std::wstring safeStyle(std::wstring_view value) {
    std::wstring clean;
    while (!value.empty()) {
        const auto sep = value.find(L';');
        const auto part = value.substr(0, sep);
        const auto colon = part.find(L':');
        const auto attr = trim(part.substr(0, colon));
        if (colon != part.npos && listed(attr, presentation) && safePaint(trim(part.substr(colon + 1)))) {
            clean += attr;
            clean += L':';
            clean += trim(part.substr(colon + 1));
            clean += L';';
        }
        if (sep == value.npos) break;
        value.remove_prefix(sep + 1);
    }
    return clean;
}

double dimension(std::wstring_view value) {
    if (value.empty() || value.size() > 48) return 0;
    const std::wstring text(value);
    wchar_t* end = nullptr;
    const auto n = std::wcstod(text.c_str(), &end);
    const auto suffix = trim(end);
    const double scale = suffix.empty() || suffix == L"px" ? 1.0 : suffix == L"in" ? 96.0 :
        suffix == L"cm" ? 96.0 / 2.54 : suffix == L"mm" ? 96.0 / 25.4 :
        suffix == L"pt" ? 96.0 / 72 : suffix == L"pc" ? 16.0 : 0.0;
    return std::isfinite(n) && n > 0 ? n * scale : 0;
}

// Keep the bounded file snapshot, but don't clone it into SHCreateMemStream.
class SvgInput final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, ISequentialStream> {
public:
    explicit SvgInput(std::vector<BYTE> bytes) : bytes_(std::move(bytes)) {}
    HRESULT STDMETHODCALLTYPE Read(void* dest, ULONG count, ULONG* read) override {
        if (read) *read = 0;
        const auto n = static_cast<ULONG>(std::min<size_t>(count, bytes_.size() - pos_));
        if (n) {
            if (!dest) return STG_E_INVALIDPOINTER;
            std::memcpy(dest, bytes_.data() + pos_, n);
            pos_ += n;
        }
        if (read) *read = n;
        return n == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG* written) override {
        if (written) *written = 0;
        return STG_E_ACCESSDENIED;
    }
private:
    std::vector<BYTE> bytes_;
    size_t pos_ = 0;
};

struct SvgMarkup { std::wstring xml; UINT width = 0, height = 0; };
SvgMarkup sanitizeSvg(std::vector<BYTE> input, CancelToken cancel) {
    const auto bytes = input.size();
    const auto stream = Microsoft::WRL::Make<SvgInput>(std::move(input));
    if (!stream) return {};
    ComPtr<IXmlReader> reader;
    if (FAILED(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(reader.GetAddressOf()), nullptr)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_MaxElementDepth, 64)) ||
        FAILED(reader->SetInput(stream.Get()))) return {};
    SvgMarkup svg;
    svg.xml.reserve(bytes + 64);
    svg.xml += wchar_t{0xfeff};
    std::vector<std::wstring> stack;
    // Retain capacity across attributes; XmlLite's name pointer cannot be
    // held across GetValue, and even stroke-width exceeds the small buffer.
    std::wstring key;
    size_t skip = 0, nodes = 0;
    double w = 0, h = 0, viewW = 0, viewH = 0;
    XmlNodeType type{};
    HRESULT status = S_OK;
    while ((status = reader->Read(&type)) == S_OK) {
        if (cancel && cancel->load()) return {};
        if (++nodes > 32000 || svg.xml.size() > 4 * 1024 * 1024) return {};
        if (type != XmlNodeType_Element && type != XmlNodeType_EndElement) continue;
        if (skip) {
            if (type == XmlNodeType_EndElement) --skip;
            else if (!reader->IsEmptyElement()) ++skip;
            continue;
        }
        if (type == XmlNodeType_EndElement) {
            if (stack.empty()) return {};
            svg.xml += L"</"; svg.xml += stack.back(); svg.xml += L'>';
            stack.pop_back();
            continue;
        }
        const wchar_t* raw = nullptr;
        UINT count = 0;
        if (FAILED(reader->GetLocalName(&raw, &count))) return {};
        const std::wstring name(raw, count);
        if (FAILED(reader->GetNamespaceUri(&raw, &count))) return {};
        const bool svgNamespace = !count || std::wstring_view(raw, count) == L"http://www.w3.org/2000/svg";
        const bool root = svg.xml.size() == 1;
        const bool empty = reader->IsEmptyElement() != FALSE;
        if (root && (name != L"svg" || !svgNamespace)) return {};
        // No image/use (resource loads or expansion), script, animation,
        // foreignObject, processing instructions, external CSS or event attrs.
        if (!svgNamespace || (name != L"path" && !listed(name, L"svg g defs symbol clipPath rect circle ellipse line polyline polygon linearGradient radialGradient stop"))) {
            if (!empty) skip = 1;
            continue;
        }
        svg.xml += L'<'; svg.xml += name;
        if (root) svg.xml += L" xmlns=\"http://www.w3.org/2000/svg\"";
        for (HRESULT attr = reader->MoveToFirstAttribute(); attr == S_OK; attr = reader->MoveToNextAttribute()) {
            if (FAILED(reader->GetNamespaceUri(&raw, &count))) return {};
            if (count) continue;
            if (FAILED(reader->GetLocalName(&raw, &count))) return {};
            key.assign(raw, count);
            // Only paint servers and clip paths are referenced by our safe
            // subset. Avoid building D2D's name index for thousands of shapes.
            if (key == L"id" && name != L"linearGradient" && name != L"radialGradient" && name != L"clipPath")
                continue;
            if (FAILED(reader->GetValue(&raw, &count))) return {};
            const std::wstring_view value(raw, count);
            if (key == L"style") {
                const auto css = safeStyle(value);
                if (!css.empty()) appendAttribute(svg.xml, key, css);
            } else if (key == L"x" || key == L"y" || key == L"cx" || key == L"cy" || key == L"r" ||
                       key == L"rx" || key == L"ry" || key == L"d" || key == L"transform") {
                appendAttribute(svg.xml, key, value);
            } else if (key == L"fill" || key == L"stroke" || key == L"stroke-width" || key == L"opacity" || listed(key, presentation)) {
                if (safePaint(trim(value))) appendAttribute(svg.xml, key, value);
            } else if (listed(key, L"id width height viewBox preserveAspectRatio x1 y1 x2 y2 "
                L"points gradientUnits gradientTransform spreadMethod fx fy fr offset clipPathUnits")) {
                appendAttribute(svg.xml, key, value);
                if (root && key == L"width") w = dimension(value);
                if (root && key == L"height") h = dimension(value);
                if (root && key == L"viewBox" && value.size() <= 160) {
                    std::wstring values(value);
                    std::replace(values.begin(), values.end(), L',', L' ');
                    const wchar_t* at = values.c_str();
                    double numbers[4]{};
                    for (auto& n : numbers) {
                        wchar_t* end = nullptr;
                        n = std::wcstod(at, &end);
                        at = end;
                    }
                    if (std::isfinite(numbers[2]) && std::isfinite(numbers[3]) && numbers[2] > 0 && numbers[3] > 0) {
                        viewW = numbers[2]; viewH = numbers[3];
                    }
                }
            }
        }
        if (FAILED(reader->MoveToElement())) return {};
        if (empty) svg.xml += L"/>";
        else { svg.xml += L'>'; stack.push_back(name); }
    }
    if (status != S_FALSE || svg.xml.size() == 1 || !stack.empty() || skip) return {};
    if (!w && h && viewW) w = h * viewW / viewH;
    if (!h && w && viewW) h = w * viewH / viewW;
    if (!w) w = viewW ? viewW : 640;
    if (!h) h = viewH ? viewH : 480;
    if (!std::isfinite(w) || !std::isfinite(h) || w > 100000 || h > 100000) return {};
    svg.width = static_cast<UINT>(std::clamp(std::round(w), 1.0, 100000.0));
    svg.height = static_cast<UINT>(std::clamp(std::round(h), 1.0, 100000.0));
    return svg;
}

HRESULT drawSvg(ID2D1DeviceContext5* context, IStream* markup, D2D1_SIZE_F view, UINT width, UINT height) {
    ComPtr<ID2D1SvgDocument> svg;
    LARGE_INTEGER start{};
    HRESULT hr = markup->Seek(start, STREAM_SEEK_SET, nullptr);
    if (FAILED(hr)) return hr;
    if (FAILED(hr = context->CreateSvgDocument(markup, view, &svg))) return hr;
    context->BeginDraw();
    context->Clear(D2D1::ColorF(0, 0, 0, 0));
    context->SetTransform(D2D1::Matrix3x2F::Scale(static_cast<float>(width) / view.width,
                                                   static_cast<float>(height) / view.height));
    context->DrawSvgDocument(svg.Get());
    return context->EndDraw();
}

HRESULT rasterSvg(IStream* markup, D2D1_SIZE_F view, UINT width, UINT height, uint32_t* pixels) {
    const Library d2d(L"d2d1.dll");
    using CreateFactory = HRESULT (WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
    const auto create = d2d.get<CreateFactory>("D2D1CreateFactory");
    if (!create) return E_NOTIMPL;
    // Prefer the WIC/software target when it exposes the modern context.
    {
        ComPtr<ID2D1Factory> factory;
        ComPtr<IWICImagingFactory> wic;
        ComPtr<IWICBitmap> bitmap;
        ComPtr<ID2D1RenderTarget> target;
        ComPtr<ID2D1DeviceContext5> context;
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (SUCCEEDED(create(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr,
                reinterpret_cast<void**>(factory.GetAddressOf()))) &&
            SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
            SUCCEEDED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)) &&
            SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)) &&
            SUCCEEDED(target.As(&context))) {
            const HRESULT hr = drawSvg(context.Get(), markup, view, width, height);
            if (FAILED(hr)) return hr;
            return bitmap->CopyPixels(nullptr, width * 4, width * height * 4, reinterpret_cast<BYTE*>(pixels));
        }
    }
    // A legacy WIC target normally lacks ID2D1DeviceContext5. Use a
    // software WARP bitmap only on this SVG path; never create a swap chain.
    const Library d3d(L"d3d11.dll");
    const auto createD3D = d3d.get<decltype(&D3D11CreateDevice)>("D3D11CreateDevice");
    if (!createD3D) return E_NOTIMPL;
    ComPtr<ID2D1Factory1> factory;
    HRESULT hr = create(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr,
        reinterpret_cast<void**>(factory.GetAddressOf()));
    if (FAILED(hr)) return hr;
    ComPtr<ID3D11Device> device;
    hr = createD3D(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
        D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (FAILED(hr)) return hr;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> base;
    ComPtr<ID2D1DeviceContext5> context;
    if (FAILED(hr = device.As(&dxgi)) || FAILED(hr = factory->CreateDevice(dxgi.Get(), &d2dDevice)) ||
        FAILED(hr = d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &base)) ||
        FAILED(hr = base.As(&context))) return hr;
    const D2D1_SIZE_U size{width, height};
    const auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    const auto targetProps = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, format, 96, 96);
    const auto readProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format, 96, 96);
    ComPtr<ID2D1Bitmap1> target, readback;
    if (FAILED(hr = context->CreateBitmap(size, nullptr, 0, targetProps, &target))) return hr;
    context->SetTarget(target.Get());
    if (FAILED(hr = drawSvg(context.Get(), markup, view, width, height))) return hr;
    context->SetTarget(nullptr);
    if (FAILED(hr = context->CreateBitmap(size, nullptr, 0, readProps, &readback)) ||
        FAILED(hr = readback->CopyFromBitmap(nullptr, target.Get(), nullptr))) return hr;
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(hr = readback->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return hr;
    for (UINT row = 0; row < height; ++row)
        std::memcpy(pixels + size_t{row} * width, mapped.bits + size_t{row} * mapped.pitch, size_t{width} * 4);
    return readback->Unmap();
}
} // namespace

} // namespace fp::svg_engine

#if defined(FP_SVG_WORKER) && defined(FP_CODECS) && defined(_M_X64)
#include <future>
#include <emmintrin.h>
#include <lunasvg/lunasvg.h>

namespace fp::svg_engine {
// Source-over, using PlutoVG's exact 8-bit premultiplied rounding.
inline void compositeLayer(BYTE* out, const BYTE* src, size_t bytes) {
    const auto zero = _mm_setzero_si128();
    const auto blend = [=](__m128i d, __m128i s) {
        auto a = _mm_shufflelo_epi16(s, 255);
        a = _mm_shufflehi_epi16(a, 255);
        auto x = _mm_mullo_epi16(d, _mm_sub_epi16(_mm_set1_epi16(255), a));
        x = _mm_add_epi16(x, _mm_srli_epi16(x, 8));
        return _mm_add_epi16(s, _mm_srli_epi16(_mm_add_epi16(x, _mm_set1_epi16(128)), 8));
    };
    size_t i = 0;
    for (; i + 16 <= bytes; i += 16) {
        auto s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(s, zero)) == 65535) continue;
        auto d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(out + i));
        auto lo = blend(_mm_unpacklo_epi8(d, zero), _mm_unpacklo_epi8(s, zero));
        auto hi = blend(_mm_unpackhi_epi8(d, zero), _mm_unpackhi_epi8(s, zero));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_packus_epi16(lo, hi));
    }
    for (; i < bytes; ++i) {
        const int x = out[i] * (255 - src[i | 3]);
        out[i] = static_cast<BYTE>(src[i] + ((x + (x >> 8) + 128) >> 8));
    }
}

// Only canonical output from the XmlLite allowlist. A fractional-opacity
// group already renders in isolation. Never split a normal paint sequence.
inline bool renderSvgLayers(std::string_view xml, UINT w, UINT h, BYTE* pixels) {
    if (xml.size() < 65536 || w*h > 750000 || !xml.ends_with("</svg>") ||
        xml.find('&') != xml.npos || xml.size() > 1024*1024 ||
        xml.find(" style=") != xml.npos || xml.find(" clip-path=") != xml.npos ||
        xml.find("<svg", 1) != xml.npos || xml.find("<clipPath") != xml.npos) return false;
    // Do not interpret a '>' embedded in an attribute as a tag boundary.
    bool quoted = false;
    for (char c : xml) {
        if (c == '"') quoted = !quoted;
        if (c == '>' && quoted) return false;
    }
    const auto root = xml.substr(0, xml.find('>'));
    auto fixed = [&](std::string_view attr) {
        auto pos = root.find(attr);
        if (pos == root.npos) return false;
        auto val = root.substr(pos + attr.size());
        auto n = val.find_first_not_of("0123456789");
        return n && n <= 5 && val[0] != '0' && val[n] == '"';
    };
    if (!fixed(" width=\"") || !fixed(" height=\"") || root.find(" opacity=") != root.npos)
        return false;
    xml.remove_suffix(6);
    const auto start = xml.find("<g ");
    if (start == xml.npos || start > 16384) return false;
    auto prefix = xml.substr(0, start);
    if (prefix.find("<g>") != xml.npos || prefix.find("<symbol") != xml.npos) return false;
    const auto defs = prefix.rfind("</defs>");
    const auto shared = prefix.substr(0, defs == xml.npos ? root.size()+1 : defs+7);
    if (prefix.find("<defs") != prefix.rfind("<defs") ||
        (defs == xml.npos && prefix.find("<defs") != xml.npos) ||
        (defs != xml.npos && !shared.substr(root.size()+1).starts_with("<defs>"))) return false;
    // Outside defs, allow only self-closing background shapes. A paint
    // server here would not be visible to the remaining documents.
    auto background = prefix.substr(shared.size());
    while (!background.empty()) {
        const auto end = background.find('>');
        if (end == background.npos || !end || background[end-1] != '/' ||
            background.substr(0, end).find(" id=") != background.npos) return false;
        background.remove_prefix(end+1);
    }
    xml.remove_prefix(start);
    if (xml.find(" id=") != xml.npos || xml.find("<defs") != xml.npos) return false;
    std::vector<std::string_view> groups;
    while (!xml.empty()) {
        const auto end = xml.find("</g>");
        if (end == xml.npos || end < 2048 || groups.size() >= 64 || !xml.starts_with("<g ")) return false;
        const auto group = xml.substr(0, end+4);
        const auto tag = group.substr(0, group.find('>'));
        const auto pos = tag.find(" opacity=\"0.");
        if (pos == tag.npos || group.find("<g", 1) != group.npos) return false;
        auto digits = tag.substr(pos + std::string_view(" opacity=\"0.").size());
        auto n = digits.find_first_not_of("0123456789");
        if (!n || n > 5 || digits[n] != '"' || digits.substr(0, n).starts_with("99")) return false;
        groups.push_back(group);
        xml.remove_prefix(group.size());
    }
    if (groups.size() < 4 || shared.size()*groups.size() > 65536) return false;

    auto paint = [&](size_t i, BYTE* data) {
        std::string part(i ? shared : prefix);
        part += groups[i];
        part += "</svg>";
        auto svg = lunasvg::Document::loadFromData(part);
        if (!svg || !(svg->width() > 0 && svg->height() > 0)) return false;
        lunasvg::Bitmap canvas(data, w, h, w*4);
        if (canvas.isNull()) return false;
        canvas.clear(0);
        svg->render(canvas, lunasvg::Matrix::scaled(w/svg->width(), h/svg->height()));
        return true;
    };
    const size_t bytes = size_t(w)*h*4;
    struct Slot { std::unique_ptr<BYTE[]> data; std::future<bool> job; };
    // Two private output buffers; futures join before their buffers die.
    Slot slots[2];
    auto launch = [&](size_t i) {
        auto& slot = slots[i%2];
        if (!slot.data) slot.data.reset(new BYTE[bytes]);
        slot.job = std::async(std::launch::async, paint, i, slot.data.get());
    };
    try {
        launch(1);
        launch(2);
        if (!paint(0, pixels)) return false;
        for (size_t i = 1; i < groups.size(); ++i) {
            auto& slot = slots[i%2];
            if (!slot.job.get()) {
                std::memset(pixels, 0, bytes);
                return false;
            }
            compositeLayer(pixels, slot.data.get(), bytes);
            if (i+2 < groups.size()) launch(i+2);
        }
    } catch (...) {
        std::memset(pixels, 0, bytes);
        return false;
    }
    return true;
}
} // namespace fp::svg_engine
#endif
