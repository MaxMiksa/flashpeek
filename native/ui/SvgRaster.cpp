#include "ImageRenderer.h"
#include "RichSupport.h"
#include "../worker/SvgEngine.h"

namespace fp::ui {
using namespace fp::svg_engine;
HRESULT ImageRenderer::loadSvg(PreviewDocument& doc, CancelToken cancel) {
    constexpr uint64_t limit = 2 * 1024 * 1024;
    releasePixels();
    if (!doc.identity.size || doc.identity.size > limit) return WINCODEC_ERR_BADIMAGE;
    const auto input = LocalInput::open(doc.sourcePath, doc.identity);
    if (!input) return HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
    // Complex documents can leave tens of MiB of private D2D allocations
    // alive after releasing the DOM. Keep that lifetime in a bounded job.
#ifdef FP_CODECS
    if (!(cancel && cancel->load())) {
        auto result = WorkerClient::requestSvg(input.path, target_.width, target_.height);
        if (cancel && cancel->load()) return E_ABORT;
        if (result) {
            const auto& frame = result.frame.header();
            pixels_ = static_cast<uint32_t*>(VirtualAlloc(nullptr, frame.dataBytes,
                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
            if (!pixels_) return E_OUTOFMEMORY;
            std::memcpy(pixels_, result.frame.pixels().data(), frame.dataBytes);
            width_ = frame.width;
            height_ = frame.height;
            doc.imageWidth = intrinsicWidth_ = frame.pageIndex;
            doc.imageHeight = intrinsicHeight_ = frame.pageCount;
            identity_ = doc.identity;
            decodedTarget_ = target_;
            scanAlpha();
            return S_OK;
        }
        if (result.status != WorkerStatus::LaunchFailed) return WINCODEC_ERR_BADIMAGE;
    }
    if (cancel && cancel->load()) return E_ABORT;
#endif
    std::vector<uint8_t> raw(static_cast<size_t>(doc.identity.size));
    DWORD got = 0;
    if (!ReadFile(input.pin.get(), raw.data(), static_cast<DWORD>(raw.size()), &got, nullptr) || got != raw.size())
        return HRESULT_FROM_WIN32(ERROR_READ_FAULT);
    auto svg = sanitizeSvg(std::move(raw), cancel);
    if (cancel && cancel->load()) return E_ABORT;
    if (!svg.width || !svg.height) return WINCODEC_ERR_BADIMAGE;
    const auto size = bounded(svg.width, svg.height);
    width_ = static_cast<UINT>(size.cx);
    height_ = static_cast<UINT>(size.cy);
    pixels_ = static_cast<uint32_t*>(VirtualAlloc(nullptr, size_t{width_} * height_ * 4,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!pixels_) return E_OUTOFMEMORY;
    ComPtr<IStream> markup;
    markup.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(svg.xml.data()),
        static_cast<UINT>(svg.xml.size() * sizeof(wchar_t))));
    std::wstring().swap(svg.xml);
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
