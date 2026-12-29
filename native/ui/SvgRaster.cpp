#include "ImageRenderer.h"
#include "RichSupport.h"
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

namespace fp::ui {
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
    for (const auto c : value) {
        switch (c) {
        case L'&': xml += L"&amp;"; break;
        case L'<': xml += L"&lt;"; break;
        case L'"': xml += L"&quot;"; break;
        default: xml += c; break;
        }
    }
    xml += L'"';
}

bool safePaint(std::wstring_view value) {
    if (value.find_first_of(L"\\@\"'") != value.npos) return false;
    const auto p = value.find(L"(");
    if (p == value.npos) return value.find_first_of(L"/:") == value.npos;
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

struct SvgMarkup { std::wstring xml; UINT width = 0, height = 0; };
SvgMarkup sanitizeSvg(IStream* stream, CancelToken cancel) {
    ComPtr<IXmlReader> reader;
    if (FAILED(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(reader.GetAddressOf()), nullptr)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetProperty(XmlReaderProperty_MaxElementDepth, 64)) ||
        FAILED(reader->SetInput(stream))) return {};
    SvgMarkup svg;
    std::vector<std::wstring> stack;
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
            svg.xml += L"</" + stack.back() + L">";
            stack.pop_back();
            continue;
        }
        const wchar_t* raw = nullptr;
        UINT count = 0;
        if (FAILED(reader->GetLocalName(&raw, &count))) return {};
        const std::wstring name(raw, count);
        if (FAILED(reader->GetNamespaceUri(&raw, &count))) return {};
        const bool svgNamespace = !count || std::wstring_view(raw, count) == L"http://www.w3.org/2000/svg";
        const bool root = svg.xml.empty();
        const bool empty = reader->IsEmptyElement() != FALSE;
        if (root && (name != L"svg" || !svgNamespace)) return {};
        // No image/use (resource loads or expansion), script, animation,
        // foreignObject, processing instructions, external CSS or event attrs.
        if (!svgNamespace || !listed(name, L"svg g defs symbol clipPath rect circle ellipse line polyline polygon path linearGradient radialGradient stop")) {
            if (!empty) skip = 1;
            continue;
        }
        svg.xml += L'<'; svg.xml += name;
        if (root) svg.xml += L" xmlns=\"http://www.w3.org/2000/svg\"";
        for (HRESULT attr = reader->MoveToFirstAttribute(); attr == S_OK; attr = reader->MoveToNextAttribute()) {
            if (FAILED(reader->GetNamespaceUri(&raw, &count))) return {};
            if (count) continue;
            if (FAILED(reader->GetLocalName(&raw, &count))) return {};
            const std::wstring key(raw, count);
            if (FAILED(reader->GetValue(&raw, &count))) return {};
            const std::wstring_view value(raw, count);
            if (key == L"style") {
                const auto css = safeStyle(value);
                if (!css.empty()) appendAttribute(svg.xml, key, css);
            } else if (listed(key, presentation)) {
                if (safePaint(trim(value))) appendAttribute(svg.xml, key, value);
            } else if (listed(key, L"id transform x y width height viewBox preserveAspectRatio cx cy r rx ry x1 y1 x2 y2 "
                L"points d gradientUnits gradientTransform spreadMethod fx fy fr offset clipPathUnits")) {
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
    if (status != S_FALSE || svg.xml.empty() || !stack.empty() || skip) return {};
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

HRESULT ImageRenderer::loadSvg(PreviewDocument& doc, CancelToken cancel) {
    constexpr uint64_t limit = 2 * 1024 * 1024;
    releasePixels();
    if (!doc.identity.size || doc.identity.size > limit) return WINCODEC_ERR_BADIMAGE;
    const auto input = LocalInput::open(doc.sourcePath, doc.identity);
    if (!input) return HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
    std::vector<uint8_t> raw(static_cast<size_t>(doc.identity.size));
    DWORD got = 0;
    if (!ReadFile(input.pin.get(), raw.data(), static_cast<DWORD>(raw.size()), &got, nullptr) || got != raw.size())
        return HRESULT_FROM_WIN32(ERROR_READ_FAULT);
    ComPtr<IStream> original;
    original.Attach(SHCreateMemStream(raw.data(), static_cast<UINT>(raw.size())));
    if (!original) return E_OUTOFMEMORY;
    auto svg = sanitizeSvg(original.Get(), cancel);
    if (cancel && cancel->load()) return E_ABORT;
    if (!svg.width || !svg.height) return WINCODEC_ERR_BADIMAGE;
    const auto size = bounded(svg.width, svg.height);
    width_ = static_cast<UINT>(size.cx);
    height_ = static_cast<UINT>(size.cy);
    pixels_ = static_cast<uint32_t*>(VirtualAlloc(nullptr, size_t{width_} * height_ * 4,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!pixels_) return E_OUTOFMEMORY;
    svg.xml.insert(svg.xml.begin(), wchar_t{0xfeff}); // Preserve the source's Unicode attributes.
    ComPtr<IStream> markup;
    markup.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(svg.xml.data()),
        static_cast<UINT>(svg.xml.size() * sizeof(wchar_t))));
    const auto hr = markup ? rasterSvg(markup.Get(), {static_cast<float>(svg.width), static_cast<float>(svg.height)},
        width_, height_, pixels_) : E_OUTOFMEMORY;
    if (FAILED(hr)) { releasePixels(); return hr; }
    if (cancel && cancel->load()) return E_ABORT;
    scanAlpha();
    doc.imageWidth = intrinsicWidth_ = svg.width;
    doc.imageHeight = intrinsicHeight_ = svg.height;
    identity_ = doc.identity;
    decodedTarget_ = target_;
    return S_OK;
}
} // namespace fp::ui
