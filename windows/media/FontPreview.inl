struct FontInfo {
    std::wstring family, name;
    UINT weight = 0;
    const char* style = nullptr;
    bool hasCjk = false;
};

std::wstring fontName(IDWriteLocalizedStrings* names) {
    UINT32 index = 0, chosen = 0, length = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(names->FindLocaleName(L"en-us", &index, &exists)) && exists) chosen = index;
    check(names->GetStringLength(chosen, &length));
    require(length > 0 && length <= 256);
    std::wstring result(length + 1, 0);
    check(names->GetString(chosen, result.data(), length + 1));
    result.resize(length);
    for (auto& c : result) if (c < 32 || c == 0x7f) c = L' ';
    return result;
}

void jsonString(std::wstring_view value) {
    std::printf("\"");
    for (wchar_t c : value) {
        if (c == L'\\' || c == L'"') std::putchar('\\');
        if (c < 32 || c > 126) std::printf("\\u%04x", static_cast<unsigned>(c));
        else std::putchar(c);
    }
    std::printf("\"");
}

bool fontRun(IDWriteBitmapRenderTarget* target, IDWriteRenderingParams* params,
    IDWriteFontFace* face, std::wstring_view text, float size, float y, bool requireGlyphs = false) {
    std::vector<UINT32> codepoints(text.begin(), text.end());
    std::vector<UINT16> glyphs(text.size());
    const auto count = static_cast<UINT32>(text.size());
    check(face->GetGlyphIndices(codepoints.data(), count, glyphs.data()));
    if (requireGlyphs && std::find(glyphs.begin(), glyphs.end(), UINT16(0)) != glyphs.end()) return false;
    DWRITE_GLYPH_RUN run{face, size, count, glyphs.data(), nullptr, nullptr, FALSE, 0};
    check(target->DrawGlyphRun(36, y, DWRITE_MEASURING_MODE_NATURAL, &run, params, RGB(32, 37, 45)));
    return true;
}

Result fontPreview(IWICImagingFactory* wic, const wchar_t* path, IStream* output, FontInfo& info) {
    ULONGLONG length = 0;
    File pin(openLocalDisk(path, length)); // The pathname stays bound to this local file.
    if (length > 16ull << 20) throw Limit::Bytes;
    BYTE header[4]{};
    DWORD read = 0;
    require(ReadFile(pin.handle, header, sizeof(header), &read, nullptr) && read == sizeof(header));
    require(bigEndian(header) == 0x00010000 || bigEndian(header) == 0x4f54544f);
    ComPtr<IDWriteFactory> factory;
    check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(factory.GetAddressOf())));
    ComPtr<IDWriteFontFile> input;
    check(factory->CreateFontFileReference(path, nullptr, &input));
    BOOL supported = FALSE;
    DWRITE_FONT_FILE_TYPE type{};
    DWRITE_FONT_FACE_TYPE faceType{};
    UINT32 count = 0;
    check(input->Analyze(&supported, &type, &faceType, &count));
    require(supported && count == 1 && (type == DWRITE_FONT_FILE_TYPE_TRUETYPE || type == DWRITE_FONT_FILE_TYPE_CFF));
    IDWriteFontFile* files[] = {input.Get()};
    ComPtr<IDWriteFontFace> face, fallback;
    check(factory->CreateFontFace(faceType, 1, files, 0, DWRITE_FONT_SIMULATIONS_NONE, &face));
    ComPtr<IDWriteFontFace3> metadata;
    check(face.As(&metadata));
    ComPtr<IDWriteLocalizedStrings> family, style;
    check(metadata->GetFamilyNames(&family));
    check(metadata->GetFaceNames(&style));
    info.family = fontName(family.Get());
    info.name = info.family + L" " + fontName(style.Get());
    info.weight = metadata->GetWeight();
    info.style = metadata->GetStyle() == DWRITE_FONT_STYLE_ITALIC ? "italic" :
        metadata->GetStyle() == DWRITE_FONT_STYLE_OBLIQUE ? "oblique" : "normal";

    constexpr Size size{1080, 480};
    ComPtr<IDWriteGdiInterop> interop;
    check(factory->GetGdiInterop(&interop));
    ComPtr<IDWriteBitmapRenderTarget> canvas;
    check(interop->CreateBitmapRenderTarget(nullptr, size.w, size.h, &canvas));
    check(canvas->SetPixelsPerDip(1));
    HDC dc = canvas->GetMemoryDC();
    require(PatBlt(dc, 0, 0, size.w, size.h, WHITENESS));
    ComPtr<IDWriteRenderingParams> params;
    check(factory->CreateCustomRenderingParams(2.2f, 1.f, 0.f, DWRITE_PIXEL_GEOMETRY_FLAT,
        DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, &params));
    fontRun(canvas.Get(), params.Get(), face.Get(), L"Aa Bb Cc 0123456789", 60, 100);
    fontRun(canvas.Get(), params.Get(), face.Get(), L"The quick brown fox jumps over the lazy dog.", 38, 165);
    fontRun(canvas.Get(), params.Get(), face.Get(), L"ABCDEFGHIJKLMNOPQRSTUVWXYZ  abcdefghijklmnopqrstuvwxyz  !?&%@", 24, 220);
    constexpr auto chinese = L"中文字体预览 · 春风又绿江南岸";
    info.hasCjk = fontRun(canvas.Get(), params.Get(), face.Get(), chinese, 50, 315, true);
    if (!info.hasCjk) {
        ComPtr<IDWriteFontCollection> collection;
        if (SUCCEEDED(factory->GetSystemFontCollection(&collection, FALSE))) {
            for (const auto* candidate : { L"Microsoft YaHei UI", L"Microsoft YaHei", L"SimSun", L"DengXian", L"Microsoft JhengHei" }) {
                UINT32 index = 0;
                BOOL exists = FALSE;
                ComPtr<IDWriteFontFamily> systemFamily;
                ComPtr<IDWriteFont> font;
                if (SUCCEEDED(collection->FindFamilyName(candidate, &index, &exists)) && exists &&
                    SUCCEEDED(collection->GetFontFamily(index, &systemFamily)) &&
                    SUCCEEDED(systemFamily->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                        DWRITE_FONT_STYLE_NORMAL, &font)) && SUCCEEDED(font->CreateFontFace(&fallback))) break;
            }
        }
        if (fallback) fontRun(canvas.Get(), params.Get(), fallback.Get(), chinese, 50, 315);
        fontRun(canvas.Get(), params.Get(), face.Get(), L"CJK sample uses system fallback when available", 20, 425);
    }
    if (info.hasCjk || fallback)
        fontRun(canvas.Get(), params.Get(), info.hasCjk ? face.Get() : fallback.Get(), chinese, 28, 374);
    GdiFlush();
    ComPtr<IWICBitmap> bitmap;
    check(wic->CreateBitmapFromHBITMAP(static_cast<HBITMAP>(GetCurrentObject(dc, OBJ_BITMAP)), nullptr,
        WICBitmapIgnoreAlpha, &bitmap));
    auto raster = imageRaster(wic, bitmap, size, false, Orientation::normal);
    encodePixels(wic, output, size, raster.stride, raster.pixels.data(), false, false);
    return {size, size, "png"};
}
