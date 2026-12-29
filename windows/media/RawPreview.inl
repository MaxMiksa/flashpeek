// Included by PreviewMedia.cpp: only the built-in JPEG decoder sees the
// embedded raster. The RAW sensor data never reaches a RAW decoder.
void readAt(Source* source, ULONGLONG at, BYTE* bytes, ULONG length);

Result rawPreview(IWICImagingFactory* wic, Source* source, IStream* output) {
    const auto size = source->Length();
    if (size < 32) throw Limit::Unsupported;
    BYTE header[96]{};
    readAt(source, 0, header, static_cast<ULONG>(std::min<ULONGLONG>(size, sizeof(header))));
    const bool raf = std::memcmp(header, "FUJIFILMCCD-RAW ", 16) == 0;
    const auto magic = bigEndian(header);
    const bool cr3 = bigEndian(header + 4) == 0x66747970 &&
        (bigEndian(header + 8) == 0x63726177 || bigEndian(header + 8) == 0x63727820);
    if (!raf && !cr3 &&
        magic != 0x49492a00 && magic != 0x4d4d002a && magic != 0x4949524f &&
        magic != 0x4d4d4f52 && magic != 0x49495352 && magic != 0x49495500) throw Limit::Unsupported;

    struct Candidate { std::shared_ptr<std::vector<BYTE>> storage; ComPtr<IWICBitmapFrameDecode> frame; Size full, target; };
    std::vector<Candidate> choices;
    UINT attempts = 0;
    auto region = [&](ULONGLONG offset, ULONGLONG length) {
        if (attempts >= 48 || offset >= size || length < 4 || length > size - offset || length > (24ull << 20)) return;
        auto storage = std::make_shared<std::vector<BYTE>>(static_cast<size_t>(length));
        auto& bytes = *storage;
        readAt(source, offset, bytes.data(), static_cast<ULONG>(length));
        for (size_t i = 0; i + 3 < bytes.size() && attempts < 48; ++i) {
            if (bytes[i] != 0xff || bytes[i + 1] != 0xd8 || bytes[i + 2] != 0xff ||
                bytes[i + 3] < 0xc0 || bytes[i + 3] == 0xd9) continue;
            ++attempts;
            try {
                ComPtr<IWICStream> stream;
                check(wic->CreateStream(&stream));
                check(stream->InitializeFromMemory(bytes.data() + i, static_cast<DWORD>(
                    std::min<size_t>(bytes.size() - i, 16u << 20))));
                ComPtr<IWICBitmapDecoder> decoder;
                check(CoCreateInstance(CLSID_WICJpegDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder)));
                check(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand));
                Candidate candidate{};
                candidate.storage = storage; // WIC streams borrow their input until encoding completes.
                check(decoder->GetFrame(0, &candidate.frame));
                check(candidate.frame->GetSize(&candidate.full.w, &candidate.full.h));
                candidate.target = bounded(candidate.full, true);
                choices.push_back(std::move(candidate));
                std::stable_sort(choices.begin(), choices.end(), [](const Candidate& a, const Candidate& b) {
                    return a.full.w * a.full.h > b.full.w * b.full.h;
                });
                if (choices.size() > 6) choices.pop_back();
            } catch (HRESULT) {} catch (Limit) {}
        }
    };
    if (raf) region(bigEndian(header + 84), bigEndian(header + 88));
    if (cr3) {
        static constexpr BYTE preview[] = {0xea,0xf4,0x2b,0x5e,0x1c,0x98,0x4b,0x88,0xb9,0xfb,0xb7,0xdc,0x40,0x6e,0x4d,0x16};
        static constexpr BYTE thumb[] = {0x85,0xc0,0xb6,0x87,0x82,0x0f,0x11,0xe0,0x81,0x11,0xf4,0xce,0x46,0x2b,0x6a,0x48};
        ULONGLONG end = size, budget = 16ull << 20, at = 0;
        bool insideMovie = false;
        for (int i = 0; i < 512 && budget > 0;) {
            if (at == end && insideMovie) { end = size; insideMovie = false; }
            if (at + 8 > end) break;
            ++i;
            BYTE box[16];
            readAt(source, at, box, 8);
            ULONGLONG length = bigEndian(box), prefix = 8;
            const auto type = bigEndian(box + 4);
            if (!length) length = end - at;
            else if (length == 1 && at + 16 <= end) {
                readAt(source, at + 8, box, 8);
                length = (ULONGLONG(bigEndian(box)) << 32) | bigEndian(box + 4);
                prefix = 16;
            }
            if (length < prefix || length > end - at) break;
            if (type == 0x6d6f6f76 && !insideMovie) { // moov
                end = at + length;
                insideMovie = true;
                at += prefix;
                continue;
            }
            if (type == 0x75756964 && length >= prefix + 16 && length - prefix <= budget) { // uuid
                readAt(source, at + prefix, box, sizeof(box));
                if (!std::memcmp(box, preview, sizeof(box)) || !std::memcmp(box, thumb, sizeof(box))) {
                    region(at + prefix + sizeof(box), length - prefix - sizeof(box));
                    budget -= length - prefix;
                }
            }
            at += length;
        }
    }
    // TIFF-based variants can point to a JPEG anywhere in the file. Follow
    // only bounded IFD/SubIFD links; never interpret sensor strips or tiles.
    if (magic == 0x49492a00 || magic == 0x4d4d002a || magic == 0x4949524f ||
        magic == 0x4d4d4f52 || magic == 0x49495352 || magic == 0x49495500) {
        const bool le = header[0] == 'I';
        auto number = [le](const BYTE* b, UINT n) {
            UINT value = 0;
            for (UINT i = 0; i < n; ++i) value = (value << 8) | b[le ? n - 1 - i : i];
            return value;
        };
        std::vector<UINT> dirs{number(header + 4, 4)};
        if (std::memcmp(header + 8, "CR\x02", 3) == 0) dirs.push_back(number(header + 12, 4));
        UINT budget = 16u << 20;
        for (size_t i = 0; i < dirs.size() && i < 16 && budget > 0; ++i) {
            const ULONGLONG at = dirs[i];
            if (at < 8 || at + 2 > size || std::find(dirs.begin(), dirs.begin() + i, at) != dirs.begin() + i) continue;
            BYTE field[12]{};
            readAt(source, at, field, 2);
            const UINT entries = number(field, 2);
            if (entries > 512 || at + 6 + 12ull * entries > size) continue;
            std::vector<BYTE> table(entries * 12 + 4);
            readAt(source, at + 2, table.data(), static_cast<ULONG>(table.size()));
            UINT jpeg = 0, length = 0;
            for (UINT n = 0; n < entries; ++n) {
                const BYTE* row = table.data() + 12 * n;
                const UINT tag = number(row, 2), type = number(row + 2, 2), count = number(row + 4, 4);
                if (type != 3 && type != 4 && type != 13 && type != 7) continue;
                const UINT value = number(row + 8, type == 3 && count == 1 ? 2 : 4);
                if ((tag == 513 || tag == 514) && count == 1) {
                    if (tag == 513) jpeg = value; else length = value;
                } else if ((tag == 330 || tag == 34665) && (type == 4 || type == 13) && count > 0 && count <= 8) {
                    if (count == 1) dirs.push_back(value);
                    else if (ULONGLONG(value) + 4 * count <= size) {
                        BYTE offsets[32];
                        readAt(source, value, offsets, count * 4);
                        for (UINT k = 0; k < count; ++k) dirs.push_back(number(offsets + 4 * k, 4));
                    }
                } else if (tag == 46 && type == 7 && count > 4 && count <= budget) { // Panasonic JpgFromRaw
                    region(value, count);
                    budget -= count;
                }
            }
            if (jpeg && length > 4 && length <= budget) { region(jpeg, length); budget -= length; }
            dirs.push_back(number(table.data() + entries * 12, 4));
        }
    }
    Result result{};
    auto encodeBest = [&](bool explicitOnly) {
        for (auto& candidate : choices) {
            // A camera icon/EXIF thumbnail is not a window-sized preview.
            if (explicitOnly && (std::max(candidate.full.w, candidate.full.h) < 1024 ||
                candidate.full.w * candidate.full.h < 512u * 512u)) continue;
            try {
                ComPtr<IWICBitmapSource> bitmap = candidate.frame;
                if (candidate.full.w != candidate.target.w || candidate.full.h != candidate.target.h) {
                    auto reduced = jpegFast(wic, candidate.frame.Get(), candidate.full, candidate.target);
                    if (reduced) bitmap = reduced;
                }
                result = encodeStill(wic, bitmap, candidate.full, candidate.target, output,
                    jpegOrientation(candidate.frame.Get()), false);
                return true;
            } catch (HRESULT) {
                check(output->SetSize({}));
                seek(output);
            }
        }
        return false;
    };
    if (encodeBest(true)) return result;
    const auto head = std::min<ULONGLONG>(size, 24ull << 20);
    region(0, head);
    if (size > head) {
        const auto tail = std::min<ULONGLONG>(size, 8ull << 20);
        region(size - tail, tail);
    }

    if (encodeBest(false)) return result;
    throw Limit::Unsupported;
}
