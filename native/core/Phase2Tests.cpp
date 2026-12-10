#include "PreviewModel.h"
#include "../worker/WorkerClient.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <objbase.h>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using namespace fp;

void require(bool condition, const char* what) {
    if (!condition) throw std::runtime_error(what);
}
class Scratch {
public:
    Scratch() {
        GUID guid{};
        wchar_t name[40]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, name, ARRAYSIZE(name)), "test GUID");
        root = fs::temp_directory_path() / (std::wstring(L"FlashPeek-Phase2-") + name);
        require(fs::create_directory(root), "test directory");
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    fs::path root;
};
void put(const fs::path& path, std::string_view bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    require(file.good(), "write fixture");
}

void markdown() {
    using Kind = MarkdownBlockKind;
    const auto doc = parseMarkdownDocument(
        L"# Main ##\r\nSoft line\r\ncontinues.\r\n\r\n"
        L"~~~cpp sample\n  int i;  \n~~~\n> a quote\n> spanning lines\n"
        L"- [ ] open\n  2. [X] done\n+ other\n\n"
        L"| one | two |\n| :--- | ---: |\n| a\\|b | y |\nz\n\n"
        L" * * * \n###### Final\n");
    const auto& b = doc.blocks;
    require(!doc.truncated && b.size() == 10 && doc.outline.size() == 2, "Markdown block and outline counts");
    require(b[0].kind == Kind::Heading && doc.outline[0].text == L"Main" &&
        doc.outline[0].blockIndex == 0 && doc.outline[1].blockIndex == 9 && doc.outline[1].level == 6,
        "ATX heading text and indexes");
    require(b[1].text == L"Soft line continues." && b[2].kind == Kind::CodeBlock && b[2].lang == L"cpp" &&
        b[2].text == L"  int i;  \n" && b[3].kind == Kind::BlockQuote &&
        b[3].text == L"a quote spanning lines", "soft breaks, fence and quote");
    require(b[4].kind == Kind::ListItem && !b[4].ordered && b[4].isTask && !b[4].taskChecked && b[4].level == 0 &&
        b[5].ordered && b[5].listNumber == 2 && b[5].level == 1 && b[5].isTask && b[5].taskChecked &&
        b[6].level == 0 && !b[6].isTask, "nesting, order and tasks");
    require(b[7].kind == Kind::Table && b[7].tableHeaders == std::vector<std::wstring>{L"one", L"two"} &&
        b[7].tableRows.size() == 2 && b[7].tableRows[0][0] == L"a|b" && b[7].tableRows[1][1].empty() &&
        b[8].kind == Kind::ThematicBreak, "GFM tables/escaped pipes and thematic rules");
    const auto backticks = parseMarkdownDocument(L"\x60\x60\x60\x60plain\n\x60\x60\x60\nbody\n\x60\x60\x60\x60\n####### not a heading");
    require(backticks.blocks.size() == 2 && backticks.blocks[0].text == L"\x60\x60\x60\nbody\n" &&
        backticks.outline.empty(), "shorter fence and invalid ATX");
    const auto breaks = parseMarkdownDocument(L"soft\nline  \nhard\\\nline");
    require(breaks.blocks.size() == 1 && breaks.blocks[0].text == L"soft line\nhard\nline", "soft vs hard breaks");
    std::wstring header, separator;
    for (int i = 0; i < 65; ++i) { header += L"|h"; separator += L"|-"; }
    const auto wide = parseMarkdownDocument(header + L'\n' + separator);
    require(wide.truncated && wide.blocks.size() == 1 && wide.blocks[0].tableHeaders.size() == 64,
        "Markdown table column cap");
}

void delimited() {
    const auto csv = parseDelimitedTable(
        L"\uFEFFhead,\"he,ad\",third\r\n\"line\r\nbreak\",\"a\"\"b\",\r\n,,\r\n", L',');
    require(!csv.truncated && csv.headers == std::vector<std::wstring>{L"head", L"he,ad", L"third"} &&
        csv.rows.size() == 2 && csv.rows[0] == std::vector<std::wstring>{L"line\r\nbreak", L"a\"b", L""} &&
        csv.rows[1] == std::vector<std::wstring>{L"", L"", L""}, "RFC 4180 CSV");
    const auto tsv = parseDelimitedTable(L"a\tb\n\"embedded\ttab\"\tlast\t", L'\t');
    require(tsv.rows.size() == 1 && tsv.rows[0] == std::vector<std::wstring>{L"embedded\ttab", L"last", L""},
        "TSV, final empty field and no terminal newline");
    std::wstring body(64, L',');
    body += L'\n';
    for (int i = 0; i < 499; ++i) body += L"x\n";
    const auto columns = parseDelimitedTable(body, L',');
    const auto rows = parseDelimitedTable(L"head\n" + body.substr(65) + L"extra", L',');
    require(columns.truncated && columns.headers.size() == 64 && columns.rows.size() == 499 &&
        rows.truncated && rows.rows.size() == 499, "independent column and record caps");
    require(!parseDelimitedTable(L"head\n" + body.substr(65), L',').truncated &&
        parseDelimitedTable(L"", L',').headers.empty(), "exact record cap and empty file");
}

void folder(const fs::path& scratch) {
    const auto root = scratch / L"overview";
    const auto external = scratch / L"external";
    fs::create_directories(root / L"Folder2" / L"nested");
    fs::create_directories(root / L"Folder10");
    fs::create_directory(external);
    put(external / L"outside", "must not be counted");
    put(root / L"file10.txt", "xyz");
    put(root / L"file2.txt", "xy");
    put(root / L"Folder2" / L"nested" / L"inside.txt", "1234");
    const bool hasLink = CreateSymbolicLinkW((root / L"Zulu-link").c_str(), external.c_str(),
        SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) != FALSE;
    const auto doc = scanFolderOverview(root.native(), 3, 2000);
    require(doc.kind == L"folder" && !doc.timedOut && !doc.truncated && doc.files == 3 &&
        doc.folders == (hasLink ? 4u : 3u) && doc.totalBytes == 9 && doc.listLimited &&
        doc.entries.size() == 3 && doc.entries[0].name == L"Folder2" && doc.entries[0].size == 4 &&
        doc.entries[1].name == L"Folder10" && doc.entries[2].name == (hasLink ? L"Zulu-link" : L"file2.txt"),
        "bounded naturally sorted folder, subtree totals and no symlink traversal");
    if (hasLink) {
        fs::create_directory(external / L"nested");
        put(external / L"nested" / L"outside", "must not be counted");
        const auto indirect = scanFolderOverview((root / L"Zulu-link" / L"nested").native(), 5, 2000);
        require(indirect.truncated && indirect.entries.empty(), "never enumerate through a symlink ancestor");
    }
    const auto expired = scanFolderOverview(root.native(), 500, 0);
    require(expired.truncated && expired.timedOut && expired.entries.empty(), "folder deadline");
}

void appendLE(std::string& data, uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) data += static_cast<char>((value >> (8 * i)) & 255);
}
uint32_t crc32(std::string_view data) {
    uint32_t crc = UINT32_MAX;
    for (const auto c : data) {
        crc ^= static_cast<uint8_t>(c);
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return ~crc;
}
std::string zip(bool zip64, bool encrypted = false) {
    std::string file, central;
    const auto entry = [&](std::string_view name, std::string_view payload, bool dir) {
        const auto flags = 0x0800u | (encrypted && !dir ? 1u : 0u);
        const auto version = zip64 ? 45u : 20u;
        const auto checksum = crc32(payload);
        const auto local = file.size();
        appendLE(file, 0x04034b50, 4); appendLE(file, version, 2); appendLE(file, flags, 2);
        appendLE(file, 0, 2); appendLE(file, 0x00210000, 4); appendLE(file, checksum, 4);
        appendLE(file, payload.size(), 4); appendLE(file, payload.size(), 4);
        appendLE(file, name.size(), 2); appendLE(file, 0, 2);
        file += name; file += payload;
        appendLE(central, 0x02014b50, 4); appendLE(central, version, 2); appendLE(central, version, 2);
        appendLE(central, flags, 2); appendLE(central, 0, 2); appendLE(central, 0x00210000, 4);
        appendLE(central, checksum, 4); appendLE(central, zip64 ? UINT32_MAX : payload.size(), 4);
        appendLE(central, zip64 ? UINT32_MAX : payload.size(), 4);
        appendLE(central, name.size(), 2); appendLE(central, zip64 ? 28 : 0, 2);
        appendLE(central, 0, 6); appendLE(central, dir ? 0x10 : 0, 4);
        appendLE(central, zip64 ? UINT32_MAX : local, 4); central += name;
        if (zip64) {
            appendLE(central, 1, 2); appendLE(central, 24, 2);
            appendLE(central, payload.size(), 8); appendLE(central, payload.size(), 8); appendLE(central, local, 8);
        }
    };
    entry("folder/", {}, true);
    entry("folder/\xe9\x9b\xaa.txt", "hello", false);
    const auto offset = file.size();
    file += central;
    if (zip64) {
        const auto zip64At = file.size();
        appendLE(file, 0x06064b50, 4); appendLE(file, 44, 8); appendLE(file, 45, 2); appendLE(file, 45, 2);
        appendLE(file, 0, 8); appendLE(file, 2, 8); appendLE(file, 2, 8);
        appendLE(file, central.size(), 8); appendLE(file, offset, 8);
        appendLE(file, 0x07064b50, 4); appendLE(file, 0, 4); appendLE(file, zip64At, 8); appendLE(file, 1, 4);
    }
    appendLE(file, 0x06054b50, 4); appendLE(file, 0, 4);
    appendLE(file, zip64 ? 0xffff : 2, 2); appendLE(file, zip64 ? 0xffff : 2, 2);
    appendLE(file, zip64 ? UINT32_MAX : central.size(), 4); appendLE(file, zip64 ? UINT32_MAX : offset, 4);
    appendLE(file, 0, 2);
    return file;
}
std::string rar4(bool encryptedCatalog = false) {
    std::string result("Rar!\x1a\x07\0", 7);
    const auto block = [&](unsigned type, unsigned flags, std::string_view fields) {
        std::string header;
        appendLE(header, type, 1); appendLE(header, flags, 2); appendLE(header, fields.size() + 7, 2);
        header += fields;
        appendLE(result, crc32(header) & 0xffff, 2); result += header;
    };
    block(0x73, encryptedCatalog ? 0x80 : 0, std::string(6, '\0'));
    if (encryptedCatalog) return result;
    std::string fields;
    appendLE(fields, 3, 4); appendLE(fields, 3, 4); appendLE(fields, 2, 1);
    appendLE(fields, crc32("abc"), 4); appendLE(fields, 0, 4); appendLE(fields, 20, 1);
    appendLE(fields, 0x30, 1); appendLE(fields, 1, 2); appendLE(fields, 0x20, 4);
    fields += 'x';
    block(0x74, 0x8000, fields);
    result += "abc";
    block(0x7b, 0, {});
    return result;
}
std::string rar5() {
    std::string result("Rar!\x1a\x07\x01\0", 8);
    const auto block = [&](std::initializer_list<char> fields) {
        std::string header(1, static_cast<char>(fields.size()));
        header.append(fields.begin(), fields.end());
        appendLE(result, crc32(header), 4);
        result += header;
    };
    block({1, 0, 1});  // archive flags: volume
    block({2, 0x13, 2, 3, 0, 3, 0x20, 0, 0, 1, 'y', 1, 1}); // split member + encryption extra
    result += "abc";
    block({5, 0, 1});  // next volume
    return result;
}
std::string tar() {
    std::string data(2048, '\0');
    data.replace(0, 3, "abc");
    data.replace(124, 11, "00000000003");
    data.replace(136, 11, "00000000001");
    data.replace(148, 8, "        ");
    data[156] = '0';
    data.replace(257, 8, "ustar\0" "00", 8);
    data.replace(345, 3, "dir");
    unsigned sum = 0;
    for (size_t i = 0; i < 512; ++i) sum += static_cast<unsigned char>(data[i]);
    char octal[8]{};
    require(std::snprintf(octal, sizeof(octal), "%06o", sum) == 6, "tar fixture checksum");
    data.replace(148, 7, octal, 7);
    data.replace(512, 3, "abc");
    return data;
}

void archives(const fs::path& root) {
    const auto p = root / L"test.zip";
    put(p, zip(false));
    const auto list = scanArchiveOverview(p.native(), 1);
    require(!list.truncated && list.kind == L"zip" && list.files == 1 && list.folders == 1 &&
        list.totalBytes == 5 && list.packedBytes == 5 && list.listLimited &&
        list.entries.size() == 1 && list.entries[0].name == L"folder/" && list.entries[0].isDirectory,
        "real ZIP central directory, packed/unpacked totals and row limit");
    put(p, zip(true, true));
    const auto extended = scanArchiveOverview(p.native());
    require(!extended.truncated && extended.totalBytes == 5 && extended.entries.size() == 2 &&
        extended.entries[1].name == L"folder/\u96ea.txt" && extended.entries[1].isEncrypted, "ZIP64/UTF-8/encryption");
    auto malformed = zip(false);
    malformed.pop_back();
    put(p, malformed);
    require(scanArchiveOverview(p.native()).truncated, "truncated ZIP rejected");
    const auto rar = root / L"test.rar";
    put(rar, rar4());
    const auto old = scanArchiveOverview(rar.native());
    require(!old.truncated && old.files == 1 && old.totalBytes == 3 && old.packedBytes == 3 &&
        old.entries[0].name == L"x", "RAR4 metadata");
    put(rar, rar4(true));
    const auto locked = scanArchiveOverview(rar.native());
    require(locked.truncated && locked.entries.empty() && !locked.timedOut, "RAR4 encrypted catalog");
    put(rar, rar5());
    const auto modern = scanArchiveOverview(rar.native());
    require(modern.truncated && modern.files == 1 && modern.entries[0].isEncrypted, "RAR5 encrypted split volume");
    const auto t = root / L"test.tar";
    put(t, tar());
    const auto unix = scanArchiveOverview(t.native());
    require(!unix.truncated && unix.kind == L"tar" && unix.totalBytes == 3 &&
        unix.entries[0].name == L"dir/abc" && unix.entries[0].modifiedUnixMs == 1000, "POSIX ustar");
}
std::string pdf() {
    std::string file = "%PDF-1.4\n";
    const std::string_view stream = "0 0 1 rg\n0 0 120 80 re f\n";
    const std::array<std::string, 4> objects{
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 120 80] /Resources << >> /Contents 4 0 R >>",
        "<< /Length " + std::to_string(stream.size()) + " >>\nstream\n" + std::string(stream) + "endstream"
    };
    std::string xref = "xref\n0 5\n0000000000 65535 f \n";
    for (size_t i = 0; i < objects.size(); ++i) {
        auto offset = std::to_string(file.size());
        xref += std::string(10 - offset.size(), '0') + offset + " 00000 n \n";
        file += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
    }
    const auto end = std::to_string(file.size());
    return file + xref + "trailer\n<< /Root 1 0 R /Size 5 >>\nstartxref\n" + end + "\n%%EOF\n";
}

std::string video() {
    // One-second baseline H.264 MP4, 96x48: blue over red, then green.
    // Embedded so the test requires neither FFmpeg nor downloaded media.
    constexpr std::string_view base64 =
        "AAAAIGZ0eXBpc29tAAACAGlzb21pc28yYXZjMW1wNDEAAAMWbW9vdgAAAGxtdmhkAAAAAAAAAAAAAAAAAAAD6AAAA+gA"
        "AQAAAQAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
        "AAAAAAAAAAAAAgAAAkF0cmFrAAAAXHRraGQAAAADAAAAAAAAAAAAAAABAAAAAAAAA+gAAAAAAAAAAAAAAAAAAAAAAAEA"
        "AAAAAAAAAAAAAAAAAAABAAAAAAAAAAAAAAAAAABAAAAAAGAAAAAwAAAAAAAkZWR0cwAAABxlbHN0AAAAAAAAAAEAAAPo"
        "AAAAAAABAAAAAAG5bWRpYQAAACBtZGhkAAAAAAAAAAAAAAAAAABAAAAAQABVxAAAAAAALWhkbHIAAAAAAAAAAHZpZGUA"
        "AAAAAAAAAAAAAABWaWRlb0hhbmRsZXIAAAABZG1pbmYAAAAUdm1oZAAAAAEAAAAAAAAAAAAAACRkaW5mAAAAHGRyZWYA"
        "AAAAAAAAAQAAAAx1cmwgAAAAAQAAASRzdGJsAAAAuHN0c2QAAAAAAAAAAQAAAKhhdmMxAAAAAAAAAAEAAAAAAAAAAAAA"
        "AAAAAAAAAGAAMABIAAAASAAAAAAAAAABFUxhdmM2Mi4xMS4xMDAgbGlieDI2NAAAAAAAAAAAAAAAGP//AAAALmF2Y0MB"
        "QsAK/+EAFmdCwArcZ7ARAAADAAEAAAMABA8SJ4ABAAVozg8sgAAAABBwYXNwAAAAAQAAAAEAAAAUYnRydAAAAAAAAANg"
        "AAAAAAAAABhzdHRzAAAAAAAAAAEAAAACAAAgAAAAABxzdHNjAAAAAAAAAAEAAAABAAAAAgAAAAEAAAAcc3RzegAAAAAA"
        "AAAAAAAAAgAAAEYAAAAmAAAAFHN0Y28AAAAAAAAAAQAAA0YAAABhdWR0YQAAAFltZXRhAAAAAAAAACFoZGxyAAAAAAAA"
        "AABtZGlyYXBwbAAAAAAAAAAAAAAAACxpbHN0AAAAJKl0b28AAAAcZGF0YQAAAAEAAAAATGF2ZjYyLjMuMTAwAAAACGZy"
        "ZWUAAAB0bWRhdAAAAEJliIQEvEYoAAzExwABfWjgACJDJycnJyc0FAOAAIDIABMEAAEGQAAQSUIAAIKYAAgbJra2traz"
        "QUxwMcBpaWlpaXAAAAAiZYiCAX8RigADKLHAAE4eOAAKQ8nJycnJ1111111111114A==";
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string bytes;
    unsigned value = 0, bits = 0;
    for (const auto c : base64) {
        if (c == '=') break;
        value = (value << 6) | static_cast<unsigned>(alphabet.find(c));
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes += static_cast<char>((value >> bits) & 255);
        }
    }
    return bytes;
}

void worker(const fs::path& scratch) {
    const auto source = scratch / L"sample with spaces \u96ea.pdf";
    put(source, pdf());
    const auto originalDesktop = GetThreadDesktop(GetCurrentThreadId());
    const auto page = WorkerClient::renderPdfPage(source.native(), 1, 60, 60, 10000);
    if (!page) std::cerr << "PDF worker status " << static_cast<int>(page.status) << ", code 0x"
        << std::hex << page.nativeError << std::dec << '\n';
    require(static_cast<bool>(page), "restricted PDF worker renders to the named mapping");
    require(GetThreadDesktop(GetCurrentThreadId()) == originalDesktop, "worker does not switch the caller's desktop");
    const auto& h = page.frame.header();
    const auto pixels = page.frame.pixels();
    const auto center = (h.height / 2) * h.stride + (h.width / 2) * 4;
    require(h.pageCount == 1 && h.pageIndex == 1 && h.width == 60 && h.height == 40 &&
        pixels.size() == 60 * 40 * 4 && pixels[center] > 240 && pixels[center + 2] < 15 &&
        pixels[center + 3] == 255, "top-down BGRA PDF and page metadata");
    require(WorkerClient::renderPdfPage(source.native(), 2, 60, 60, 10000).status == WorkerStatus::DecodeFailed,
        "PDF page bounds enforced by worker");
    require(WorkerClient::renderPdfPage(source.native(), 1, 0, 60).status == WorkerStatus::InvalidRequest,
        "invalid mapping size rejected");
    const auto clip = scratch / L"cover test.mp4";
    put(clip, video());
    auto cover = WorkerClient::extractVideoCover(clip.native(), 16, 16, 10000);
    if (!cover) std::cerr << "Video worker status " << static_cast<int>(cover.status) << ", code 0x"
        << std::hex << cover.nativeError << std::dec << '\n';
    require(static_cast<bool>(cover), "restricted MF worker renders to the named mapping");
    auto frame = std::move(cover.frame);
    const auto& v = frame.header();
    const auto& info = frame.videoInfo();
    const auto bgra = frame.pixels();
    const auto blue = 2 * v.stride + 16, red = 6 * v.stride + 16;
    require(v.width == 16 && v.height == 8 && info.width == 96 && info.height == 48 && info.durationMs == 1000 &&
        bgra[blue] > 200 && bgra[blue + 2] < 50 && bgra[red + 2] > 200 && bgra[red] < 50 &&
        bgra[red + 3] == 255 && cover.frame.pixels().empty(), "video scaling, orientation, duration and frame ownership");
}
} // namespace

int wmain() try {
    const Scratch temp;
    markdown();
    delimited();
    folder(temp.root);
    archives(temp.root);
    worker(temp.root);
    std::cout << "Phase2Tests: 5/5 suites passed (Markdown, CSV/TSV, folder, archives, PDF/video worker).\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << "Phase2Tests: " << e.what() << '\n';
    return 1;
}
