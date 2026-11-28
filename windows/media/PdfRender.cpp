#include "MediaSupport.h"
#include <d3d11.h>
#include <shcore.h>
#include <windows.data.pdf.interop.h>
#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <cstring>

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

std::unique_ptr<BYTE[]> renderPage(const PdfPage& page, Size target) {
    // Render into an explicitly sized software surface. RenderToStreamAsync
    // takes DIPs and can create a larger bitmap under Windows display scaling.
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
    ComPtr<IDXGIDevice> dxgi;
    check(device.As(&dxgi));
    ComPtr<IPdfRendererNative> renderer;
    check(PdfCreateRenderer(dxgi.Get(), &renderer));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = target.w;
    desc.Height = target.h;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> texture;
    check(device->CreateTexture2D(&desc, nullptr, &texture));
    ComPtr<IDXGISurface> surface;
    check(texture.As(&surface));
    PDF_RENDER_PARAMS params = PdfRenderParams(sc_PdfRenderParamsDefaultSrcRect, target.w, target.h);
    check(renderer->RenderPageToSurface(page.as<::IUnknown>().get(), surface.Get(), POINT{}, &params));

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    check(device->CreateTexture2D(&desc, nullptr, &staging));
    context->CopyResource(staging.Get(), texture.Get());
    auto pixels = std::make_unique<BYTE[]>(target.w * target.h * 3);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    for (UINT y = 0; y < target.h; ++y) {
        const auto* src = static_cast<const BYTE*>(mapped.pData) + y * mapped.RowPitch;
        auto* dst = pixels.get() + y * target.w * 3;
        for (UINT x = 0; x < target.w; ++x)
            std::copy_n(src + x * 4, 3, dst + x * 3);
    }
    context->Unmap(staging.Get(), 0);
    return pixels;
}
}

PdfRaster renderPdf(IStream* source, UINT pageNumber) try {
    BYTE header[5];
    readExact(source, header, sizeof(header));
    require(!std::memcmp(header, "%PDF-", sizeof(header)));
    seek(source);

    Apartment apartment;
    // The adapter can clone independent cursors, never reopen the file.
    const auto doc = PdfDocument::LoadFromStreamAsync(randomAccess(source)).get();
    const UINT pageCount = doc.PageCount();
    require(pageNumber > 0 && pageNumber <= pageCount && pageCount <= INT_MAX);
    const auto page = doc.GetPage(pageNumber - 1);
    const auto logical = page.Size(); // DIPs, already accounting for page rotation.
    require(logical.Width > 0 && logical.Height > 0);
    if (logical.Width > maxSourceSide || logical.Height > maxSourceSide) throw Limit::Pixels;
    const Size full{static_cast<UINT>(std::ceil(logical.Width)), static_cast<UINT>(std::ceil(logical.Height))};
    const Size target = bounded(full, true);
    auto pixels = renderPage(page, target);
    page.Close();
    return {full, target, std::move(pixels), pageCount};
} catch (const winrt::hresult_error& error) {
    throw static_cast<HRESULT>(error.code());
}
}
