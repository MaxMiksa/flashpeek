#include "MarkdownParser.h"
#include "../worker/WorkerClient.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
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

    const auto html = parseMarkdownDocument(
        L"<p align=\"center\"><a href=\"local\"><img src=\"assets/hero.png\" alt=\"Decorative title\"></a></p>\n\n"
        L"<p align='center'>\n"
        L"<a href='https://example.test/?a>b'><IMG alt=\"Windows 11\" src=\"https://img.shields.io/badge/os-win\" /></a>\n"
        L"<img src=assets/badges/license.svg alt=MIT/>\n"
        L"<img class='compact badge' src='data:image/svg+xml,stub' alt='简体中文 &amp; more'>\n"
        L"<img src='https://img.shields.io.example.test/badge/x' alt='Not a badge'>\n</p>\n\n"
        L"<P><strong>Press <code>Space</code> now.</strong><BR />\n"
        L"<a href='docs/quickstart.md'>Docs</a>&nbsp;&amp;&mdash; <code>&lt;path&gt; $x_2$</code></P>\n\n"
        L"<!-- hidden note -->\n\n# <strong>Heading</strong>\n");
    require(html.blocks.size() == 3 && html.blocks[0].kind == Kind::Paragraph &&
        html.blocks[0].text == L"![Windows 11](badge) ![MIT](badge) ![简体中文 & more](badge)",
        "README badge alt labels only; no hero, tracking links, or remote image destinations");
    require(html.blocks[1].text == L"**Press** `Space` **now.**\nDocs\u00a0&\u2014 `<path> $x_2$`",
        "HTML strong, code, breaks, paragraph and anchor wrappers, and entities");
    require(html.outline.size() == 1 && html.outline[0].blockIndex == 2 &&
        html.outline[0].text == L"**Heading**", "skipped decorative paragraphs do not shift the outline incorrectly");

    const auto literal = parseMarkdownDocument(
        L"```html\n<p><strong>&amp;</strong><br></p>\n```\n\n"
        L"`<strong>&amp;</strong>` &lt;img&gt; &amp;lt; \\&nbsp; <code>one`two</code>\n\n"
        L"<script>alert(1)</script> <stronger>inert</stronger> <img alt='unterminated>\n\n"
        L"<strong>one<br>two</strong><p>third</p><p>fourth</p>\n");
    require(literal.blocks.size() == 4 && literal.blocks[0].kind == Kind::CodeBlock &&
        literal.blocks[0].text == L"<p><strong>&amp;</strong><br></p>\n" &&
        literal.blocks[1].text == L"`<strong>&amp;</strong>` <img> &lt; &nbsp; ``one`two``",
        "fenced and backtick code remain literal, HTML code picks a safe delimiter, and entities decode only once");
    require(literal.blocks[2].text == L"<script>alert(1)</script> <stronger>inert</stronger> <img alt='unterminated>" &&
        literal.blocks[3].text == L"**one**\n**two**\nthird\nfourth",
        "unsupported and malformed tags remain inert; strong and paragraphs handle line boundaries");

    const auto htmlTable = parseMarkdownDocument(
        L"| <strong>Format</strong> | Example |\n| --- | --- |\n"
        L"| &nbsp;CLI | <code>flashpeek</code><code>&lt;path&gt;</code><br/>Preview |\n");
    require(htmlTable.blocks.size() == 1 && htmlTable.blocks[0].kind == Kind::Table &&
        htmlTable.blocks[0].tableHeaders.size() == 2 && htmlTable.blocks[0].tableRows.size() == 1 &&
        htmlTable.blocks[0].tableRows[0].size() == 2 &&
        htmlTable.blocks[0].tableHeaders[0] == L"**Format**" && htmlTable.blocks[0].tableRows[0][0] == L"\u00a0CLI" &&
        htmlTable.blocks[0].tableRows[0][1] == L"`flashpeek` `<path>`\nPreview", "HTML inline styles work in table cells");
}

void richMarkdown(const wchar_t* readmePath) {
    using Kind = MarkdownBlockKind;
    const auto doc = parseMarkdownDocument(
        L"# $\\alpha^2$ and $5.00\n"
        L"$$ \\sum_{i=0} x_i \\leq \\infty $$\n"
        L"$$\n\\sqrt{x} \\times \\beta \\neq \\pi\nf \\to g \\pm \\int t \\cdot t \\geq 0\n$$\n"
        L"Text $x_2 \\rightarrow \\frac{1}{2}$, $5 and $10, $ spaced $, "
        L"\x60$\\beta$\x60, \\$escaped\\$.\n\n"
        L"\x60\x60\x60mermaid\nflowchart LR\nA[Start] -->|continue| B{Ready?} --> C[Finish]\n\x60\x60\x60\n"
        L"~~~mermaid\nsequenceDiagram\nparticipant A as Alice\nactor B as Bob\nA->>B: Ping\nB-->>A: Pong\n~~~\n");
    require(doc.blocks.size() == 6 && doc.blocks[0].text == L"α² and $5.00" &&
        doc.outline.front().text == doc.blocks[0].text, "inline math and currency in heading/outline");
    require(doc.blocks[1].kind == Kind::Math && doc.blocks[1].text == L"∑ᵢ₌₀ xᵢ ≤ ∞" &&
        doc.blocks[2].kind == Kind::Math && doc.blocks[2].text == L"√{x} × β ≠ π\nf → g ± ∫ t · t ≥ 0",
        "single-line and multiline display math");
    require(doc.blocks[3].text ==
        L"Text x₂ → \\frac{1}{2}, $5 and $10, $ spaced $, \x60$\\beta$\x60, \\$escaped\\$.",
        "inline math, TeX fallback, currency, whitespace, code and escape handling");
    require(doc.blocks[4].mermaid && doc.blocks[5].mermaid, "fenced Mermaid blocks have a diagram model");
    const auto& flow = *doc.blocks[4].mermaid;
    require(doc.blocks[4].kind == Kind::Mermaid && flow.kind == MermaidKind::Flowchart && flow.direction == L"LR" &&
        flow.nodes.size() == 3 && flow.nodes[1].label == L"Ready?" && flow.edges.size() == 2 &&
        flow.edges[0].from == 0 && flow.edges[0].to == 1 && flow.edges[0].label == L"continue" && !flow.partial,
        "Mermaid flowchart nodes and directed links");
    const auto& seq = *doc.blocks[5].mermaid;
    require(seq.kind == MermaidKind::Sequence && seq.nodes.size() == 2 && seq.nodes[0].label == L"Alice" &&
        seq.edges.size() == 2 && seq.edges[1].from == 1 && seq.edges[1].label == L"Pong" &&
        seq.edges[1].connector == L"-->>" && !seq.partial && doc.blocks[5].text.find(L"participant A") != std::wstring::npos,
        "Mermaid participants, ordered messages and inert source");
    require(parseMermaidDiagram(L"stateDiagram-v2\n[*] --> Idle").edges.size() == 1 &&
        parseMermaidDiagram(L"classDiagram\nA <|-- B").edges.size() == 1 &&
        parseMermaidDiagram(L"erDiagram\nA ||--o{ B : owns").edges.size() == 1 &&
        parseMermaidDiagram(L"pie title Sales\n\"A\": 12.5").nodes[0].value == L"12.5" &&
        parseMermaidDiagram(L"notADiagram\nclick A \"https://example.test\"").partial,
        "state, class, ER, pie and unsupported diagram fallback");
    const auto oneLine = parseMermaidDiagram(L"graph TD; A --> B; B -- done --> C");
    require(!oneLine.partial && oneLine.edges.size() == 2 && oneLine.edges.back().label == L"done",
        "semicolon-separated Mermaid links and text connector");
    std::wstring many = L"graph TD\n";
    for (int i = 0; i < 130; ++i) many += L"N" + std::to_wstring(i) + L"\n";
    const auto bounded = parseMermaidDiagram(many);
    require(bounded.partial && bounded.nodes.size() == 128, "Mermaid node cap");
    require(parseMarkdownDocument(L"$$\nunclosed").blocks[0].kind == Kind::Paragraph, "unclosed math retains prose");

    if (!readmePath) return;
    std::ifstream file(fs::path(readmePath), std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    require(!bytes.empty() && bytes.size() < 1024 * 1024, "read real README benchmark fixture");
    const auto count = static_cast<int>(bytes.size());
    const auto units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), count, nullptr, 0);
    require(units > 0, "README UTF-8");
    std::wstring readme(static_cast<size_t>(units), L'\0');
    require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), count, readme.data(), units) == units,
        "decode README benchmark fixture");
    const auto realReadme = parseMarkdownDocument(readme);
    require(realReadme.blocks.size() >= 2 && realReadme.blocks[0].text.find(L"![简体中文](badge)") != std::wstring::npos &&
        realReadme.blocks[1].text.find(L"`flashpeek <path>`") != std::wstring::npos,
        "real README opens with an offline badge strip, followed by properly styled introductory prose");
    std::array<double, 31> ms{};
    for (auto& sample : ms) {
        const auto start = std::chrono::steady_clock::now();
        const auto parsed = parseMarkdownDocument(readme);
        sample = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        require(!parsed.blocks.empty() && !parsed.outline.empty(), "real README produces blocks and outline");
    }
    std::sort(ms.begin(), ms.end());
    std::cout << "README.md Markdown median: " << ms[ms.size() / 2] << " ms (31 parses)\n";
    require(ms[ms.size() / 2] < 2.0, "median README Markdown parse under 2 ms");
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
    const auto first = scanFolderOverview(root.native(), 3, 2000);
    require(first.statisticsPending && first.totalBytes == 5 && first.files == 2, "shallow listing");
    std::atomic_bool cancel{true};
    require(scanFolderOverview(root.native(), 3, 2000, true, &cancel).truncated, "cancel folder totals");
    const auto doc = scanFolderOverview(root.native(), 3, 2000, true);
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

    const auto gzip = [](std::string_view data) {
        std::string body("\x1f\x8b\x08\x1e", 4); // extra, name, comment and header checksum
        appendLE(body, 42, 4);
        body.append("\0\xff", 2);
        appendLE(body, 2, 2);
        body.append("hi");
        body.append("original.txt\0comment\0", 21);
        appendLE(body, crc32(body) & 0xffff, 2);
        body += char{1}; // final stored DEFLATE block
        appendLE(body, data.size(), 2);
        appendLE(body, data.size() ^ 0xffff, 2);
        body += data;
        appendLE(body, crc32(data), 4);
        appendLE(body, data.size(), 4);
        return body;
    };
    const auto gz = root / L"file.gz";
    const auto gzBytes = gzip("member payload");
    put(gz, gzBytes);
    const auto member = scanArchiveOverview(gz.native());
    require(inspectFile(gz.native(), false, false).kind == PreviewKind::Archive &&
        !member.truncated && member.kind == L"gz" && member.entries.size() == 1 &&
        member.entries[0].name == L"original.txt" && member.entries[0].modifiedUnixMs == 42000 &&
        member.totalBytes == 14 && member.packedBytes == gzBytes.size(), "gzip original name, mtime and ISIZE");

    std::string multi;
    for (unsigned i = 0; i < 48; ++i) multi += tar().substr(0, 1024);
    const auto packedTar = gzip(multi + std::string(1024, 0));
    for (const auto* name : {L"file.tgz", L"file.TAR.GZ"}) {
        const auto path = root / name;
        put(path, packedTar);
        std::atomic_bool stopped{true};
        require(scanArchiveOverview(path.native(), 500, &stopped).entries.empty(), "cancel TGZ listing");
        const auto listing = scanArchiveOverview(path.native());
        require(inspectFile(path.native(), false, false).kind == PreviewKind::Archive &&
            !listing.truncated && listing.entries.size() == 48 && listing.entries.back().name == L"dir/abc" &&
            listing.totalBytes == 144 && listing.packedBytes == packedTar.size(), "gzip wrapped tar listing");
        auto bad = packedTar;
        bad[bad.size() - 8] ^= 1;
        put(path, bad);
        const auto rejected = scanArchiveOverview(path.native());
        require(rejected.notice == ArchiveNotice::Invalid && rejected.entries.empty(), "CRC before publishing TGZ entries");
    }
    for (const auto [ext, magic] : {std::pair{L".bz2", std::string_view("BZh9", 4)},
                                   std::pair{L".xz", std::string_view("\xfd" "7zXZ\0", 6)}}) {
        const auto path = root / (std::wstring(L"single") + ext);
        put(path, magic);
        const auto packed = scanArchiveOverview(path.native());
        require(inspectFile(path.native(), false, false).kind == PreviewKind::Archive &&
            packed.notice == ArchiveNotice::None && !packed.truncated &&
            packed.entries.size() == 1 && packed.entries[0].name == L"single" &&
            packed.packedBytes == magic.size(), "bzip2 and xz metadata");
        put(path, "incorrect signature");
        require(scanArchiveOverview(path.native()).notice == ArchiveNotice::Invalid, "compressed magic checked");
    }

    const auto routes = [&](PreviewKind kind, std::initializer_list<const wchar_t*> extensions) {
        for (const auto* extension : extensions) {
            const auto path = root / (std::wstring(L"routing.") + extension);
            put(path, "routing-only fixture");
            const auto preview = inspectFile(path.native(), false, false);
            require(preview.kind == kind && preview.identity.valid && !preview.editable, "format routing");
        }
    };
    routes(PreviewKind::Image, {L"heic", L"HEIF", L"avif"});
    routes(PreviewKind::Office, {L"doc", L"xls", L"ppt", L"docx", L"xlsx", L"pptx"});
    routes(PreviewKind::Video, {L"mp4", L"m4v", L"mov", L"webm", L"mkv", L"avi", L"wmv"});
    routes(PreviewKind::Audio, {L"mp3", L"wav", L"m4a", L"flac", L"ogg", L"aac", L"wma"});
}

std::string sevenArchive(std::string_view packed, std::string_view next) {
    std::string start;
    appendLE(start, packed.size(), 8);
    appendLE(start, next.size(), 8);
    appendLE(start, crc32(next), 4);
    std::string file("\x37\x7a\xbc\xaf\x27\x1c\0\x04", 8);
    appendLE(file, crc32(start), 4);
    file += start;
    file += packed;
    file += next;
    return file;
}
std::string sevenPlain() {
    // One Copy coder and one solid folder with two substreams (3 + 2 bytes).
    std::string next{1, 4, 6, 0, 1, 9, 5, 0, 7, 11, 1, 0, 1, 1, 0, 12, 5, 0, 8, 13, 2, 9, 3, 0, 0,
        5, 4, 14, 1, static_cast<char>(0x90), 15, 1, 0x40};
    std::string names(1, '\0');
    for (const std::wstring_view name : {L"Dir", L"Dir/雪.txt", L"B.txt", L"empty.bin"}) {
        for (const auto c : name) appendLE(names, c, 2);
        appendLE(names, 0, 2);
    }
    next += char{17};
    next += static_cast<char>(names.size());
    next += names;
    next.append({20, 34, 1, 0});
    for (int i = 0; i < 4; ++i) appendLE(next, 116444736010000000ull, 8);
    next.append(2, '\0');
    return sevenArchive("abcde", next);
}
std::string sevenEncoded(bool encrypted) {
    std::string next{23, 6, 0, 1, 9, 8, 0, 7, 11, 1, 0, 1};
    if (encrypted) next.append({4, 6, static_cast<char>(0xf1), 6, 7});
    else next.append({0x21, 0x21, 1, 0x18}); // LZMA2 coder ID and properties.
    next.append({12, 16, 0, 0});
    return sevenArchive("12345678", next);
}

constexpr uint32_t isoFixtureSector = 2048;
void isoPair(std::string& bytes, size_t offset, unsigned value, unsigned length) {
    for (unsigned i = 0; i < length; ++i) {
        const auto c = static_cast<char>(value >> (8 * i));
        bytes[offset + i] = c;
        bytes[offset + 2 * length - i - 1] = c;
    }
}
size_t isoRecord(std::string& bytes, size_t offset, uint32_t sector, uint32_t size, std::string_view name, bool dir) {
    const auto length = 33 + name.size() + (name.size() % 2 == 0 ? 1 : 0);
    bytes[offset] = static_cast<char>(length);
    isoPair(bytes, offset + 2, sector, 4);
    isoPair(bytes, offset + 10, size, 4);
    bytes.replace(offset + 18, 7, "\x46\x01\x01\0\x0f\0\x01", 7); // 1970-01-01 00:15 UTC+15min.
    bytes[offset + 25] = dir ? 2 : 0;
    isoPair(bytes, offset + 28, 1, 2);
    bytes[offset + 32] = static_cast<char>(name.size());
    bytes.replace(offset + 33, name.size(), name);
    return offset + length;
}
std::string jolietName(std::wstring_view name) {
    std::string bytes;
    for (auto c : name) {
        bytes += static_cast<char>(c >> 8);
        bytes += static_cast<char>(c & 255);
    }
    return bytes;
}
std::string isoFixture(bool joliet, bool cycle = false, bool outOfBounds = false, unsigned many = 0) {
    constexpr auto sector = isoFixtureSector;
    const auto blocks = many ? 150u : 26u;
    std::string file(blocks * sector, '\0');
    const auto descriptor = [&](unsigned index, uint8_t type) {
        file[index * sector] = static_cast<char>(type);
        file.replace(index * sector + 1, 6, "CD001\x01", 6);
    };
    const auto volume = [&](unsigned index, uint8_t type, uint32_t root) {
        descriptor(index, type);
        const auto offset = index * sector;
        isoPair(file, offset + 80, blocks, 4);
        isoPair(file, offset + 120, 1, 2);
        isoPair(file, offset + 124, 1, 2);
        isoPair(file, offset + 128, sector, 2);
        if (type == 2) file.replace(offset + 88, 3, "%/E");
        isoRecord(file, offset + 156, root, many ? (blocks - 20) * sector : sector, std::string_view("\0", 1), true);
    };
    volume(16, 1, 20);
    if (joliet) volume(17, 2, 21);
    descriptor(joliet ? 18 : 17, 255);
    const auto special = [&](size_t at, uint32_t self, uint32_t parent) {
        at = isoRecord(file, at, self, sector, std::string_view("\0", 1), true);
        return isoRecord(file, at, parent, sector, std::string_view("\1", 1), true);
    };
    auto at = special(20 * sector, 20, 20);
    if (many) {
        for (unsigned i = 0; i < many; ++i) {
            const auto name = "F" + std::to_string(i) + ".TXT;1";
            if (at % sector + 34 + name.size() > sector) at = (at / sector + 1) * sector;
            at = isoRecord(file, at, 23, 0, name, false);
        }
    } else {
        isoRecord(file, at, outOfBounds ? 999 : 23, 3, "PLAIN.TXT;1", false);
        file.replace(23 * sector, 3, "abc");
        if (joliet) {
            at = special(21 * sector, 21, 21);
            isoRecord(file, at, 22, sector, jolietName(L"资料"), true);
            at = special(22 * sector, 22, 21);
            const auto recordStart = at;
            at = isoRecord(file, at, 23, 3, jolietName(L"雪.txt;1"), false);
            file[recordStart + 23] = 1; // 00:15:01 -> Unix +1 s.
            if (cycle) isoRecord(file, at, 21, sector, jolietName(L"CYCLE"), true);
        }
    }
    return file;
}

void newArchives(const fs::path& root) {
    const auto seven = root / L"catalog.7z";
    const auto iso = root / L"disk.ISO";
    put(seven, sevenPlain());
    const ArchiveListing catalog = scanArchiveOverview(seven.native());
    require(inspectFile(seven.native(), false, false).kind == PreviewKind::Archive &&
        catalog.kind == L"7z" && catalog.notice == ArchiveNotice::None && !catalog.truncated &&
        catalog.files == 3 && catalog.folders == 1 && catalog.totalBytes == 5 && catalog.packedBytes == 5 &&
        catalog.entries.size() == 4 && catalog.entries[0].isDirectory && catalog.entries[1].name == L"Dir/雪.txt" &&
        catalog.entries[1].size == 3 && catalog.entries[1].modifiedUnixMs == 1000 && catalog.entries[2].size == 2 &&
        catalog.entries[3].size == 0 && !catalog.entries[3].isDirectory, "7z files, solid sizes, empty streams and UTF-16");
    const auto limited = scanArchiveOverview(seven.native(), 1);
    require(limited.listLimited && limited.entries.size() == 1 && limited.files == 3, "7z visible-entry cap");
    put(seven, sevenEncoded(false));
    const auto encoded = scanArchiveOverview(seven.native());
    require(encoded.notice == ArchiveNotice::EncodedHeader && encoded.headerPackedBytes == 8 &&
        encoded.entries.empty(), "7z encoded header metadata without decompression");
    put(seven, sevenEncoded(true));
    require(scanArchiveOverview(seven.native()).notice == ArchiveNotice::EncryptedHeader, "7z AES header notice");
    auto broken = sevenPlain();
    broken.back() ^= 1;
    put(seven, broken);
    require(scanArchiveOverview(seven.native()).notice == ArchiveNotice::Invalid, "7z CRC guard");
    put(seven, sevenArchive({}, std::string(8u * 1024 * 1024 + 1, '\0')));
    require(scanArchiveOverview(seven.native()).notice == ArchiveNotice::Limit, "7z 8 MiB NextHeader cap");
    put(seven, sevenArchive({}, std::string({1, 5, 2, 17, 99})));
    require(scanArchiveOverview(seven.native()).notice == ArchiveNotice::Invalid, "7z malformed property length");

    put(iso, isoFixture(false));
    const auto normal = scanArchiveOverview(iso.native());
    require(inspectFile(iso.native(), false, false).kind == PreviewKind::Archive && normal.kind == L"iso" &&
        !normal.joliet && !normal.truncated && normal.entries.size() == 1 && normal.entries[0].name == L"PLAIN.TXT" &&
        normal.entries[0].size == 3, "ISO primary descriptor, extent and version suffix");
    put(iso, isoFixture(true));
    const auto unicode = scanArchiveOverview(iso.native());
    require(unicode.joliet && !unicode.truncated && unicode.folders == 1 && unicode.files == 1 &&
        unicode.entries[0].name == L"资料" && unicode.entries[1].name == L"资料/雪.txt" &&
        unicode.entries[1].modifiedUnixMs == 1000, "Joliet preferred UTF-16BE directory tree and timezone");
    put(iso, isoFixture(true, true));
    require(scanArchiveOverview(iso.native()).notice == ArchiveNotice::Invalid, "ISO directory cycle guard");
    put(iso, isoFixture(false, false, true));
    require(scanArchiveOverview(iso.native()).notice == ArchiveNotice::Invalid, "ISO extent bounds guard");
    put(iso, isoFixture(false, false, false, 5001));
    const auto capped = scanArchiveOverview(iso.native(), 6000);
    require(capped.truncated && capped.notice == ArchiveNotice::Limit && capped.files == 5000 &&
        capped.entries.size() == 5000, "ISO traversal stops at 5,000 entries");
    auto deep = isoFixture(false);
    constexpr auto sector = isoFixtureSector;
    deep.resize(40 * sector, '\0');
    isoPair(deep, 16 * sector + 80, 40, 4);
    std::fill(deep.begin() + 20 * sector, deep.end(), '\0');
    for (uint32_t n = 20; n < 38; ++n) isoRecord(deep, n * sector, n + 1, sector, "SUB", true);
    put(iso, deep);
    const auto depth = scanArchiveOverview(iso.native());
    require(depth.truncated && depth.notice == ArchiveNotice::Limit && depth.folders == 16,
        "ISO traversal never visits entries beyond depth 16");
}

std::string pdf(std::string_view stream = "0 0 1 rg\n0 0 120 80 re f\n", bool flate = false,
    bool encrypted = false) {
    std::string file = "%PDF-1.4\n";
    const std::array<std::string, 4> objects{
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 120 80] /Resources << /Font << "
        "/F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >> /Contents [4 0 R] >>",
        "<< /Length " + std::to_string(stream.size()) + (flate ? " /Filter [/FlateDecode]" : "") +
            " >>\nstream\n" + std::string(stream) + "\nendstream"
    };
    std::string xref = "xref\n0 5\n0000000000 65535 f \n";
    for (size_t i = 0; i < objects.size(); ++i) {
        auto offset = std::to_string(file.size());
        xref += std::string(10 - offset.size(), '0') + offset + " 00000 n \n";
        file += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
    }
    const auto end = std::to_string(file.size());
    return file + xref + "trailer\n<< /Root 1 0 R /Size 5" + (encrypted ? " /Encr#79pt 8 0 R" : "") +
        " >>\nstartxref\n" + end + "\n%%EOF\n";
}

std::string zlibStored(std::string_view plain) {
    require(plain.size() <= UINT16_MAX, "fixture DEFLATE block size");
    std::string result("\x78\x01\x01", 3);
    appendLE(result, plain.size(), 2);
    appendLE(result, plain.size() ^ 0xffff, 2);
    result += plain;
    uint32_t a = 1, b = 0;
    for (auto c : plain) {
        a = (a + static_cast<uint8_t>(c)) % 65521;
        b = (b + a) % 65521;
    }
    const auto adler = (b << 16) | a;
    for (const auto shift : {24, 16, 8, 0}) result += static_cast<char>(adler >> shift);
    return result;
}

std::span<const uint8_t> pdfBytes(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}
void pageText(const fs::path& scratch) {
    const auto commands = R"(BT /F1 12 Tf 10 60 Td (Hello \(PDF\)) Tj 0 -14 Td [(world) -180 <FEFF96EA>] TJ ET)";
    const auto plain = pdf(commands);
    const auto text = parsePdfPageText(pdfBytes(plain), 1);
    require(text.status == PdfTextStatus::Ok && text.pageCount == 1 && text.text == L"Hello (PDF)\nworld 雪",
        "plain PDF literal escapes, TJ spacing and UTF-16 text");
    auto zlib = zlibStored(commands);
    const auto compressed = pdf(zlib, true);
    require(parsePdfPageText(pdfBytes(compressed), 1).text == text.text, "FlateDecode PDF content");
    zlib.back() ^= 1;
    require(parsePdfPageText(pdfBytes(pdf(zlib, true)), 1).status == PdfTextStatus::Invalid, "invalid PDF Adler-32");
    require(parsePdfPageText(pdfBytes(plain), 2).status == PdfTextStatus::Invalid &&
        parsePdfPageText(pdfBytes(pdf()), 1).status == PdfTextStatus::NoText &&
        parsePdfPageText(pdfBytes(pdf(commands, false, true)), 1).status == PdfTextStatus::Unsupported,
        "PDF page bounds, blank text layer and encrypted fallback");
    const auto path = scratch / L"text with spaces 雪.pdf";
    put(path, compressed);
    const auto worker = WorkerClient::requestPdfPageText(path.native(), 1, 10000);
    require(worker && worker.frame.pdfTextStatus() == PdfTextStatus::Ok && worker.frame.header().pageIndex == 1 &&
        worker.frame.header().pageCount == 1 && worker.frame.text() == text.text &&
        worker.frame.pixels().empty(), "worker PDF UTF-16 mapping and page metadata");
    require(WorkerClient::requestPdfPageText(path.native(), 0).status == WorkerStatus::InvalidRequest,
        "invalid worker PDF text page");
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
    WorkerCancellation cancellation;
    cancellation.cancel();
    const auto cancelled = WorkerClient::renderPdfPage(source.native(), 1, 1024, 1024, 10000, cancellation.event);
    require(cancelled.status == WorkerStatus::Cancelled && cancelled.frame.pixels().empty(), "terminate worker job");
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
    const auto thumb = WorkerClient::requestPdfThumbnail(source.native(), 1, 80, 45, 10000);
    require(thumb && thumb.frame.header().pageIndex == 1 && thumb.frame.header().pageCount == 1 &&
        thumb.frame.header().width == 67 && thumb.frame.header().height == 45 &&
        thumb.frame.pixels().size() == 67 * 45 * 4, "bounded PDF thumbnail mapping and page metadata");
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
    const auto stepped = WorkerClient::requestVideoFrame(clip.native(), 500, 16, 16, 10000);
    require(static_cast<bool>(stepped), "seek to a timestamp using the restricted video worker");
    const auto& timing = stepped.frame.videoFrameInfo();
    const auto next = stepped.frame.pixels();
    require(timing.timestampMs == 500 && timing.timestamp100ns == 5000000 && timing.video.durationMs == 1000 &&
        timing.fpsNumerator == 2 && timing.fpsDenominator == 1 && timing.frameStepMs == 500 &&
        timing.frameStep100ns == 5000000 && next[blue + 1] > 80 && next[blue] < 60 && next[blue + 2] < 60,
        "frame-stepping timestamp, FPS, sample duration and BGRA are from the second frame");
    const auto finalFrame = WorkerClient::requestVideoFrame(clip.native(), 900, 16, 16, 10000);
    require(finalFrame && finalFrame.frame.videoFrameInfo().timestampMs == 500, "seek near EOF returns the last frame");
    require(WorkerClient::requestVideoFrame(clip.native(), UINT64_MAX, 16, 16).status == WorkerStatus::InvalidRequest,
        "timestamp overflow rejected before launch");
}
} // namespace

int wmain(int argc, wchar_t** argv) try {
    const Scratch temp;
    markdown();
    richMarkdown(argc > 1 ? argv[1] : nullptr);
    delimited();
    folder(temp.root);
    archives(temp.root);
    newArchives(temp.root);
    worker(temp.root);
    pageText(temp.root);
    std::cout << "Phase2Tests: 8/8 suites passed (Markdown, math/Mermaid, CSV/TSV, folder, archives, ISO/7z, PDF/video worker, PDF text).\n";
    for (int i = 2; i < argc; ++i) {
        const auto archive = scanArchiveOverview(argv[i]);
        require(archive.notice == ArchiveNotice::None && !archive.truncated && !archive.entries.empty(),
            "archive smoke file listing");
        std::wcout << L"Archive smoke passed: " << fs::path(argv[i]).filename().native() << L'\n';
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << "Phase2Tests: " << e.what() << '\n';
    return 1;
}
