#include "MediaSupport.h"
#include <d3d11.h>
#include <shcore.h>
#include <windows.data.pdf.interop.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <filter.h>
#include <filterr.h>
#include <shobjidl_core.h>
#include <cstdio>
#include <cstring>
#include <string>

namespace preview_media {
namespace {
using namespace winrt::Windows::Data::Pdf;
using namespace winrt::Windows::Storage::Streams;

IRandomAccessStream randomAccess(IStream* stream) {
    IRandomAccessStream result{nullptr};
    check(CreateRandomAccessStreamOverStream(stream, BSOS_DEFAULT,
        winrt::guid_of<IRandomAccessStream>(), winrt::put_abi(result)));
    return result;
}

struct Apartment {
    Apartment() { winrt::init_apartment(winrt::apartment_type::multi_threaded); }
    ~Apartment() { winrt::uninit_apartment(); }
};

// All COM/WinRT objects stay in one helper, one apartment and one document.
struct RenderDevice {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IPdfRendererNative> renderer;
    void ensure() {
        if (renderer) return;
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
        ComPtr<IDXGIDevice> dxgi;
        check(device.As(&dxgi));
        check(PdfCreateRenderer(dxgi.Get(), &renderer));
    }
};

void renderPage(RenderDevice& gpu, const PdfPage& page, Size target, IWICImagingFactory* wic, IStream* output) {
    gpu.ensure();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = target.w;
    desc.Height = target.h;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> texture;
    check(gpu.device->CreateTexture2D(&desc, nullptr, &texture));
    ComPtr<IDXGISurface> surface;
    check(texture.As(&surface));
    PDF_RENDER_PARAMS params = PdfRenderParams(sc_PdfRenderParamsDefaultSrcRect, target.w, target.h);
    // PDF pages are flattened to opaque white before converting to 24bpp BGR.
    params.BackgroundColor = {1.f, 1.f, 1.f, 1.f};
    check(gpu.renderer->RenderPageToSurface(page.as<::IUnknown>().get(), surface.Get(), POINT{}, &params));

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    check(gpu.device->CreateTexture2D(&desc, nullptr, &staging));
    gpu.context->CopyResource(staging.Get(), texture.Get());
    surface.Reset();
    texture.Reset();
    encodeRows(wic, output, target, true, false, .90f, [&](IWICBitmapFrameEncode* frame) {
        const UINT stride = target.w * 3;
        constexpr UINT rows = 16; // A JPEG MCU row, at most 96 KiB of BGR.
        const std::unique_ptr<BYTE[]> strip(new BYTE[stride * std::min(rows, target.h)]);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        {
            struct Unmap {
                ID3D11DeviceContext* context;
                ID3D11Texture2D* texture;
                ~Unmap() { context->Unmap(texture, 0); }
            } unmap{gpu.context.Get(), staging.Get()};
            page.Close(); // Readback has synchronized with the render.
            for (UINT top = 0; top < target.h; top += rows) {
                const UINT count = std::min(rows, target.h - top);
                for (UINT y = 0; y < count; ++y) {
                    const auto* src = static_cast<const BYTE*>(mapped.pData) + (top + y) * mapped.RowPitch;
                    auto* dst = strip.get() + y * stride;
                    for (UINT x = 0; x < target.w; ++x)
                        std::copy_n(src + x * 4, 3, dst + x * 3);
                }
                check(frame->WritePixels(count, stride, count * stride, strip.get()));
            }
        }
        staging.Reset(); // Don't retain the readback through JPEG finalization.
    });
}

PdfDocument openPdf(IStream* source) {
    BYTE header[5];
    readExact(source, header, sizeof(header));
    require(!std::memcmp(header, "%PDF-", sizeof(header)));
    seek(source);

    // The adapter can clone independent cursors, never reopen the file.
    return PdfDocument::LoadFromStreamAsync(randomAccess(source)).get();
}

Result rasterize(const PdfDocument& doc, RenderDevice& gpu, UINT pageNumber, bool thumbnail,
    IWICImagingFactory* wic, IStream* output) {
    const UINT pageCount = doc.PageCount();
    require(pageNumber > 0 && pageNumber <= pageCount && pageCount <= INT_MAX);
    const auto page = doc.GetPage(pageNumber - 1);
    const auto logical = page.Size(); // DIPs, already accounting for page rotation.
    require(logical.Width > 0 && logical.Height > 0);
    if (logical.Width > maxSourceSide || logical.Height > maxSourceSide) throw Limit::Pixels;
    const Size full{static_cast<UINT>(std::ceil(logical.Width)), static_cast<UINT>(std::ceil(logical.Height))};
    Size target = bounded(full, true); // Validate logical size even for tiny derivatives.
    if (thumbnail) {
        const double ratio = std::min({1., 176. / full.w, 208. / full.h});
        target = {std::max(1u, UINT(full.w * ratio)), std::max(1u, UINT(full.h * ratio))};
    }
    renderPage(gpu, page, target, wic, output);
    return {full, target, "jpg", pageCount};
}
}

Result renderPdf(IWICImagingFactory* wic, IStream* source, IStream* output, UINT pageNumber) try {
    const auto doc = openPdf(source);
    RenderDevice gpu;
    return rasterize(doc, gpu, pageNumber, false, wic, output);
} catch (const winrt::hresult_error& error) {
    throw static_cast<HRESULT>(error.code());
}

// The host can revoke even a synchronous RenderPageToSurface by terminating this
// dedicated process. Input is strictly numeric, never an asset name or source path.
void servePdf(IWICImagingFactory* wic, IStream* source, const wchar_t* output) try {
    const auto doc = openPdf(source);
    RenderDevice gpu;
    char line[32];
    for (unsigned i = 0; i < 64 && std::fgets(line, sizeof(line), stdin); ++i) {
        const char* command = line;
        // .NET Framework may write a UTF-8 preamble when redirecting stdin.
        if (i == 0 && std::strncmp(command, "\xef\xbb\xbf", 3) == 0) command += 3;
        require(command[0] == 'P' || command[0] == 'T');
        UINT number = 0;
        const char* p = command + 1;
        for (; *p >= '0' && *p <= '9'; ++p) {
            const UINT digit = *p - '0';
            require(number <= (INT_MAX - digit) / 10);
            number = number * 10 + digit;
        }
        require(number && (*p == '\n' || std::strcmp(p, "\r\n") == 0));
        ComPtr<IStream> bytes;
        check(CreateStreamOnHGlobal(nullptr, TRUE, &bytes));
        const auto r = rasterize(doc, gpu, number, command[0] == 'T', wic, bytes.Get());
        publish(bytes.Get(), output);
        STATSTG stat{};
        check(bytes->Stat(&stat, STATFLAG_NONAME));
        std::printf("{\"width\":%u,\"height\":%u,\"imageWidth\":%u,\"imageHeight\":%u,"
            "\"format\":\"%s\",\"pageCount\":%u,\"page\":%u,\"imageBytes\":%llu}\n",
            r.full.w, r.full.h, r.output.w, r.output.h, r.format, r.pageCount, number, stat.cbSize.QuadPart);
        require(!std::fflush(stdout));
    }
} catch (const winrt::hresult_error& error) {
    throw static_cast<HRESULT>(error.code());
}

const char* extractPdfText(IStream* source, const wchar_t* output, UINT requested) {
    char header[5];
    readExact(source, header, sizeof(header));
    require(!std::memcmp(header, "%PDF-", sizeof(header)));
    seek(source);
    UINT pages = 0;
    if (requested) {
        Apartment apartment;
        ComPtr<IStream> copy;
        check(source->Clone(&copy));
        using namespace winrt::Windows::Data::Pdf;
        pages = PdfDocument::LoadFromStreamAsync(randomAccess(copy.Get())).get().PageCount();
        require(requested <= pages && pages <= 20000);
    }

    // Use the system's Reader Search Handler, never a registry-selected
    // third-party filter. It gets the same read-only, budgeted stream as raster.
    const auto systemPdf = LoadLibraryExW(L"Windows.Data.Pdf.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    checkWin(systemPdf != nullptr);
    // The one-shot worker owns this module until exit.
    const auto address = GetProcAddress(systemPdf, "DllGetClassObject");
    checkWin(address != nullptr);
    decltype(&DllGetClassObject) factoryFor;
    static_assert(sizeof(factoryFor) == sizeof(address));
    std::memcpy(&factoryFor, &address, sizeof(address));
    constexpr GUID readerSearch{0x6c337b26, 0x3e38, 0x4f98, {0x81, 0x3b, 0xfb, 0xa1, 0x8b, 0xab, 0x64, 0xf5}};
    ComPtr<IClassFactory> factory;
    check(factoryFor(readerSearch, IID_PPV_ARGS(&factory)));
    ComPtr<IFilter> filter;
    check(factory->CreateInstance(nullptr, IID_PPV_ARGS(&filter)));
    ComPtr<IInitializeWithStream> initialize;
    if (SUCCEEDED(filter.As(&initialize))) check(initialize->Initialize(source, STGM_READ));
    else {
        ComPtr<IPersistStream> persist;
        check(filter.As(&persist));
        check(persist->Load(source));
    }
    constexpr FULLPROPSPEC contents{{0xb725f130, 0x47ef, 0x101a, {0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac}},
        {PRSPEC_PROPID, {19}}}; // System.Search.Contents / PID_STG_CONTENTS.
    ULONG flags = 0;
    check(filter->Init(IFILTER_INIT_CANON_PARAGRAPHS | IFILTER_INIT_CANON_SPACES |
        IFILTER_INIT_HARD_LINE_BREAKS, 1, &contents, &flags));
    constexpr size_t limit = 16000;
    constexpr size_t probeLimit = limit + 1;
    std::wstring text;
    bool ended = false;
    UINT page = 0;
    for (UINT i = 0; i < (requested ? pages + 128 : 2048) && (requested || text.size() < probeLimit); ++i) {
        STAT_CHUNK chunk{};
        const auto status = filter->GetChunk(&chunk);
        if (status == FILTER_E_END_OF_CHUNKS) { ended = true; break; }
        check(status);
        if (!(chunk.flags & CHUNK_TEXT) || !IsEqualGUID(chunk.attribute.guidPropSet, contents.guidPropSet) ||
            chunk.attribute.psProperty.ulKind != PRSPEC_PROPID || chunk.attribute.psProperty.propid != 19) continue;
        // The Windows Reader filter emits one contents chunk per page, including
        // empty chunks for blank pages. Refuse a different layout rather than
        // returning another page's text if the installed filter changes.
        if (requested && ++page != requested) continue;
        if (!text.empty() && chunk.breakType != CHUNK_NO_BREAK) text += L'\n';
        while (text.size() < probeLimit) {
            wchar_t buffer[1024];
            // Some filters need space for a terminator even when probing
            // for just one extra character. Cap our copy, not their buffer.
            ULONG count = static_cast<ULONG>(std::size(buffer));
            const auto result = filter->GetText(&count, buffer);
            if (result == FILTER_E_NO_MORE_TEXT) break;
            check(result);
            require(count <= std::size(buffer));
            for (ULONG j = 0; j < count && text.size() < probeLimit; ++j) {
                auto c = buffer[j];
                if (c == L'\r' || c == 0x2028 || c == 0x2029) c = L'\n';
                if (c >= L' ' || c == L'\n' || c == L'\t') text += c;
            }
            if (!count || result == FILTER_S_LAST_TEXT) break;
        }
    }
    if (requested && (!ended || page != pages)) return "failed";
    const bool truncated = text.size() > limit || !ended;
    if (text.size() > limit) text.resize(limit);
    if (!text.empty() && text.back() >= 0xd800 && text.back() <= 0xdbff) text.pop_back();
    if (text.find_first_not_of(L" \n\t") == std::wstring::npos) return ended ? "empty" : "failed";
    const auto length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    checkWin(length > 0);
    std::string utf8(length, '\0');
    checkWin(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), utf8.data(), length, nullptr, nullptr) == length);
    ComPtr<IStream> bytes;
    check(CreateStreamOnHGlobal(nullptr, TRUE, &bytes));
    check(bytes->Write(utf8.data(), static_cast<ULONG>(utf8.size()), nullptr));
    publish(bytes.Get(), output);
    return truncated ? "truncated" : "ok";
}
}
