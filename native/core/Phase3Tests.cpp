#include "Phase3Models.h"
#include "OfficeParser.h"

#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
using namespace fp;
void require(bool condition, const char* description) {
    if (!condition) throw std::runtime_error(description);
}
void contains(std::wstring_view text, std::wstring_view piece, const char* description) {
    require(text.find(piece) != text.npos, description);
}
struct Scratch {
    Scratch() {
        GUID guid{};
        wchar_t label[40]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, label, ARRAYSIZE(label)), "test GUID");
        root = fs::temp_directory_path() / (std::wstring(L"FlashPeek-Phase3-") + label);
        require(fs::create_directory(root), "create scratch");
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    fs::path root;
};
void put(const fs::path& path, std::string_view bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file.close();
    require(file.good(), "write fixture");
}
std::string get(const fs::path& path) {
    const std::ifstream::openmode mode = std::ios::binary;
    std::ifstream file(path, mode);
    require(file.good(), "read fixture");
    return {std::istreambuf_iterator<char>(file), {}};
}
template<class T> T exportFrom(HMODULE dll, const char* name) {
    const auto raw = GetProcAddress(dll, name);
    require(raw != nullptr, name);
    T result{};
    static_assert(sizeof(result) == sizeof(raw));
    std::memcpy(&result, &raw, sizeof(raw));
    return result;
}
struct Module {
    HMODULE dll = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    ~Module() { if (dll) FreeLibrary(dll); }
};
struct SqliteFixture;
struct Database {
    SqliteFixture* db = nullptr;
    int (*close)(SqliteFixture*);
    ~Database() { if (db) close(db); }
};
void sqliteTest(const fs::path& root) {
    const auto path = root / L"store 50% #.sqlite";
    {
        const Module module;
        require(module.dll != nullptr, "load system SQLite");
        auto open = exportFrom<int (*)(const void*, SqliteFixture**)>(module.dll, "sqlite3_open16");
        auto exec = exportFrom<int (*)(SqliteFixture*, const char*, void*, void*, void*)>(module.dll, "sqlite3_exec");
        Database writer{nullptr, exportFrom<int (*)(SqliteFixture*)>(module.dll, "sqlite3_close_v2")};
        require(open(path.c_str(), &writer.db) == 0, "create SQLite fixture");
        require(exec(writer.db, "CREATE TABLE alpha(label TEXT, count INTEGER, absent TEXT, bytes BLOB);"
            "INSERT INTO alpha VALUES('snow',42,NULL,x'01020304');"
            "INSERT INTO alpha VALUES(printf('%0100000d',1),0,NULL,zeroblob(1000000));"
            "CREATE TABLE \"t\"\"wo\"(key INT,c2,c3,c4,c5,c6,c7,c8,c9,c10,c11,c12,c13,c14,c15,c16,c17);"
            "WITH RECURSIVE nums(v) AS (SELECT 1 UNION ALL SELECT v+1 FROM nums WHERE v<201)"
            "INSERT INTO \"t\"\"wo\"(key) SELECT v FROM nums;"
            "CREATE VIEW not_a_table AS SELECT * FROM alpha;", nullptr, nullptr, nullptr) == 0, "populate SQLite fixture");
        // If this system build includes FTS, neither the virtual table nor its
        // automatically generated backing/shadow tables should be exposed.
        exec(writer.db, "CREATE VIRTUAL TABLE search USING fts5(line);", nullptr, nullptr, nullptr);
    }
    const auto before = get(path);
    const auto first = readSqlitePreview(path.native());
    if (!first.noticeCode.empty()) std::wcerr << L"SQLite returned " << first.noticeCode << L'\n';
    require(first.noticeCode.empty() && first.tables == std::vector<std::wstring>{L"alpha", L"t\"wo"} &&
        first.table && first.table->rows.size() == 2 && first.table->columns.size() == 4, "SQLite ordinary tables and rows");
    const auto& row = first.table->rows[0];
    require(first.table->columns[1].name == L"count" && first.table->columns[1].type == L"INTEGER" &&
        row[0].kind == SqliteCellKind::Text && row[0].text == L"snow" && row[1].text == L"42" &&
        row[2].kind == SqliteCellKind::Null && row[3].kind == SqliteCellKind::Blob && row[3].blobBytes == 4 &&
        first.table->rows[1][0].text.size() == 96 && first.table->rows[1][0].text.back() == L'\u2026',
        "SQLite declared types, text, integers, NULL, BLOB byte size and clipping");
    const auto next = readSqlitePreview(path.native(), 1);
    require(next.catalogReused && first.table->rows[1][3].blobBytes == 1000000, "reuse catalog and bound BLOB");
    std::atomic_bool stop{true};
    require(!readSqlitePreview(path.native(), 1, &stop).table, "cancel SQLite");
    require(next.table && next.table->columns.size() == 16 && next.table->rows.size() == 200 &&
        next.table->columnsLimited && next.table->rowsLimited, "SQLite requested table and independent bounds");
    require(get(path) == before && !fs::exists(path.native() + L"-journal") && !fs::exists(path.native() + L"-wal") &&
        !fs::exists(path.native() + L"-shm"), "SQLite never modifies source or creates sidecars");
    const auto fake = root / L"not-a-db.db";
    put(fake, "This is not SQLite.");
    require(readSqlitePreview(fake.native()).noticeCode == L"unsupported-type", "SQLite magic rejection");
    fs::last_write_time(path, fs::last_write_time(path) + std::chrono::seconds(10));
    const auto changed = readSqlitePreview(path.native(), 1);
    require(changed.table && !changed.catalogReused, "invalidate catalog on file change");
    put(path.native() + L"-wal", "");
    require(readSqlitePreview(path.native()).noticeCode == L"sqlite-unavailable", "SQLite refuses an unreconciled WAL");
}

constexpr std::string_view notebookJson = R"json({"nbformat":4,"nbformat_minor":5,
  "metadata":{"language_info":{"name":"python"},"widgets":{"text/html":"<script>ignored</script>"}},
  "cells":[{"cell_type":"markdown","source":["# Hello\n","snow \u96ea \ud83d\ude00"]},
  {"cell_type":"code","execution_count":3,"source":"print('hi')","outputs":[
  {"output_type":"stream","name":"stdout","text":["hi\n"]},
  {"output_type":"display_data","data":{"text/html":"<script>ignored</script>","text/plain":["42"]}},
  {"output_type":"error","ename":"ValueError","evalue":"bad","traceback":["ignored"]},
  {"output_type":"display_data","data":{"application/javascript":"ignored"}}]}]})json";
void notebookTest(const fs::path& root) {
    const auto path = root / L"test.ipynb";
    put(path, notebookJson);
    std::atomic_bool stopped{true};
    require(readNotebook(path.native(), &stopped).noticeCode == L"cancelled", "cancel Notebook");
    const auto book = readNotebook(path.native());
    require(book.noticeCode.empty() && book.language == L"python" && book.cells.size() == 2 && book.skipped &&
        book.cells[0].kind == NotebookCellKind::Markdown && book.cells[0].source == L"# Hello\nsnow \u96ea \U0001f600" &&
        book.cells[1].kind == NotebookCellKind::Code && book.cells[1].executionCount == 3, "Notebook v4 cells");
    const auto& output = book.cells[1].outputs;
    require(output.size() == 3 && output[0].kind == NotebookOutputKind::Stdout && output[0].text == L"hi\n" &&
        output[1].kind == NotebookOutputKind::Text && output[1].text == L"42" &&
        output[2].kind == NotebookOutputKind::Error && output[2].text == L"ValueError: bad", "Notebook safe outputs");
    require(parseNotebook(R"({"nbformat":3,"cells":[]})").noticeCode == L"invalid-notebook" &&
        parseNotebook(R"({"nbformat":4,"cells":[})").noticeCode == L"invalid-notebook" &&
        parseNotebook(R"({"nbformat":40e-1,"cells":[]})").noticeCode.empty() &&
        parseNotebook(std::string(4 * 1024 * 1024 + 1, ' ')).noticeCode == L"notebook-limit" &&
        parseNotebook(std::string(65, '[')).noticeCode == L"notebook-limit", "Notebook format, byte, and depth limits");
    std::string many = R"({"nbformat":4,"cells":[)";
    for (unsigned cell = 0; cell < 201; ++cell) {
        if (cell) many += ',';
        many += R"({"cell_type":"code","source":"x","outputs":[)";
        for (unsigned line = 0; line < 17; ++line) {
            if (line) many += ',';
            many += R"({"output_type":"stream","name":"stdout","text":"x"})";
        }
        many += "]}";
    }
    const auto capped = parseNotebook(many + "]}");
    size_t seen = 0;
    for (const auto& cell : capped.cells) seen += cell.outputs.size();
    require(parseNotebook(many + R"(,{"x":1,"x":2}]})").noticeCode == L"invalid-notebook",
        "validate skipped notebook cells");
    require(capped.totalCells == 201 && capped.truncated && capped.cells.size() == 200 && capped.cells[0].outputs.size() == 16 &&
        seen == 192, "Notebook cell and output limits");
}

void graphvizTest(const fs::path& root) {
    const auto path = root / L"example.dot";
    put(path, R"dot(strict digraph sample {
       graph [label="Plain"];
       a:port -> "b" -> c;
       a -> b [URL="https://inert.example"];
       d; /* node */ c -> d; // edge
    })dot");
    const auto graph = readGraphviz(path.native());
    require(graph.status == GraphvizStatus::Summary && graph.directed && graph.strict &&
        graph.nodes == 4 && graph.edges == 3, "strict DOT summary, ports and chains");
    require(parseGraphviz("graph { x -- y; y -- x; }").edges == 2 &&
        parseGraphviz("digraph { subgraph cluster { x; } }").status == GraphvizStatus::SourceOnly &&
        parseGraphviz("digraph { x[label=<<b>hi</b>>] }").status == GraphvizStatus::SourceOnly,
        "DOT undirected graph and inert fallback");
    std::string nodes = "digraph { ";
    for (size_t n = 0; n < 257; ++n) nodes += "v" + std::to_string(n) + ";";
    const auto limited = parseGraphviz(nodes + "}");
    require(limited.status == GraphvizStatus::Limit && !limited.nodes && !limited.source.empty() &&
        parseGraphviz(std::string(1501, '\n')).status == GraphvizStatus::Limit &&
        parseGraphviz(std::string(65537, 'x')).source.size() <= 4096, "DOT node, line and byte limits");
}

void le(std::string& out, uint64_t n, unsigned width) {
    for (unsigned i = 0; i < width; ++i) out += static_cast<char>((n >> (8 * i)) & 255);
}
uint32_t crc32(std::string_view in) {
    uint32_t c = UINT32_MAX;
    for (const auto v : in) {
        c ^= static_cast<uint8_t>(v);
        for (unsigned bit = 0; bit < 8; ++bit) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
    }
    return ~c;
}
std::string hexBytes(std::string_view hex) {
    const auto nibble = [](char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); };
    std::string out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) out += static_cast<char>((nibble(hex[i]) << 4) | nibble(hex[i + 1]));
    return out;
}
std::string deflateFixed(std::string_view plain) {
    std::string out;
    unsigned pos = 0, value = 0;
    auto bits = [&](unsigned n, unsigned count) {
        for (unsigned i = 0; i < count; ++i) {
            value |= ((n >> i) & 1) << pos;
            if (++pos == 8) { out += static_cast<char>(value); pos = value = 0; }
        }
    };
    const auto code = [&](unsigned n, unsigned count) {
        for (unsigned i = count; i; --i) bits((n >> (i - 1)) & 1, 1);
    };
    bits(3, 3);
    for (const auto c : plain) {
        const auto byte = static_cast<uint8_t>(c);
        if (byte < 144) code(0x30u + byte, 8);
        else code(0x190u + byte - 144, 9);
    }
    code(0, 7);
    if (pos) out += static_cast<char>(value);
    return out;
}
std::string deflateStored(std::string_view plain) {
    std::string out;
    do {
        const auto n = std::min<size_t>(0xffff, plain.size());
        out += n == plain.size() ? '\x01' : '\0';
        le(out, n, 2); le(out, 0xffff ^ n, 2);
        out += plain.substr(0, n);
        plain.remove_prefix(n);
    } while (!plain.empty());
    return out;
}
struct Part { std::string name, xml; std::optional<std::string> compressed; };
std::string zip(const std::vector<Part>& parts) {
    std::string file, directory;
    for (const auto& p : parts) {
        const auto offset = file.size();
        const auto checksum = crc32(p.xml);
        const unsigned method = p.compressed ? 8 : 0;
        const auto& bytes = p.compressed ? *p.compressed : p.xml;
        le(file, 0x04034b50, 4); le(file, 20, 2); le(file, 0x800, 2); le(file, method, 2);
        le(file, 0x00210000, 4); le(file, checksum, 4); le(file, bytes.size(), 4); le(file, p.xml.size(), 4);
        le(file, p.name.size(), 2); le(file, 0, 2); file += p.name; file += bytes;
        le(directory, 0x02014b50, 4); le(directory, 20, 2); le(directory, 20, 2); le(directory, 0x800, 2);
        le(directory, method, 2); le(directory, 0x00210000, 4); le(directory, checksum, 4); le(directory, bytes.size(), 4);
        le(directory, p.xml.size(), 4); le(directory, p.name.size(), 2); le(directory, 0, 12);
        le(directory, offset, 4); directory += p.name;
    }
    const auto offset = file.size();
    file += directory;
    le(file, 0x06054b50, 4); le(file, 0, 4); le(file, parts.size(), 2); le(file, parts.size(), 2);
    le(file, directory.size(), 4); le(file, offset, 4); le(file, 0, 2);
    return file;
}
std::string rels(std::string_view entries) {
    return "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">" +
        std::string(entries) + "</Relationships>";
}
std::string rel(std::string_view id, std::string_view type, std::string_view target) {
    return "<Relationship Id=\"" + std::string(id) + "\" Target=\"" + std::string(target) +
        "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/" + std::string(type) + "\"/>";
}
void setLE(std::string& out, size_t at, uint32_t v, unsigned n = 4) {
    require(at <= out.size() && n <= out.size() - at, "fixture offset bounds");
    for (unsigned i = 0; i < n; ++i) out[at + i] = static_cast<char>((v >> (i * 8)) & 255);
}

using FixtureStream = std::pair<std::string_view, std::string>;
std::string cfb(const std::vector<FixtureStream>& streams) {
    // CFB v3: sector 0 directory, sector 1 FAT, optional regular streams,
    // a MiniFAT sector and the root mini-stream. Stream names are root siblings.
    constexpr auto end = 0xfffffffe;
    require(streams.size() <= 3, "fixture directory capacity");
    std::string out(1536, '\0'), mini, fat(512, '\xff'), miniFat(512, '\xff');
    out.replace(0, 8, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8);
    setLE(out, 24, 0x3e, 2); setLE(out, 26, 3, 2); setLE(out, 28, 0xfffe, 2);
    setLE(out, 30, 9, 2); setLE(out, 32, 6, 2);
    setLE(out, 44, 1); setLE(out, 48, 0); setLE(out, 56, 4096);
    setLE(out, 60, end); setLE(out, 68, end); setLE(out, 76, 1);
    for (size_t i = 80; i < 512; i += 4) setLE(out, i, UINT32_MAX);
    setLE(fat, 0, end); setLE(fat, 4, 0xfffffffd);
    const auto append = [&](std::string_view data, size_t side, std::string& dest, std::string& map) {
        if (data.empty()) return uint32_t{end};
        const auto first = static_cast<uint32_t>(dest.size() / side - (&dest == &out ? 1u : 0u));
        const auto length = (data.size() + side - 1) / side;
        for (size_t i = 0; i < length; ++i)
            setLE(map, (first + i) * 4, i + 1 == length ? end : first + static_cast<uint32_t>(i) + 1);
        dest.append(data);
        dest.append(length * side - data.size(), '\0');
        return first;
    };
    const auto directory = [&](size_t entry, std::string_view name, unsigned type, uint32_t child,
                               uint32_t right, uint32_t start, uint32_t size) {
        const auto at = 512 + entry * 128;
        for (size_t i = 0; i < name.size(); ++i) out[at + i * 2] = name[i];
        setLE(out, at + 64, static_cast<uint32_t>(2 * (name.size() + 1)), 2);
        out[at + 66] = static_cast<char>(type); out[at + 67] = 1;
        setLE(out, at + 68, UINT32_MAX); setLE(out, at + 72, right); setLE(out, at + 76, child);
        setLE(out, at + 116, start); setLE(out, at + 120, size);
    };
    for (size_t i = 0; i < streams.size(); ++i) {
        const auto& [name, bytes] = streams[i];
        const auto start = bytes.size() >= 4096 ? append(bytes, 512, out, fat) : append(bytes, 64, mini, miniFat);
        const auto right = i + 1 < streams.size() ? static_cast<uint32_t>(i + 2) : UINT32_MAX;
        directory(i + 1, name, 2, UINT32_MAX, right, start, static_cast<uint32_t>(bytes.size()));
    }
    auto rootStart = uint32_t{end};
    if (!mini.empty()) {
        const auto miniFatStart = append(miniFat, 512, out, fat);
        setLE(out, 60, miniFatStart); setLE(out, 64, 1);
        rootStart = append(mini, 512, out, fat);
    }
    directory(0, "Root Entry", 5, streams.empty() ? UINT32_MAX : 1, UINT32_MAX,
        rootStart, static_cast<uint32_t>(mini.size()));
    out.replace(1024, 512, fat);
    return out;
}

void legacyOfficeTest(const fs::path& root) {
    const auto docPath = root / L"legacy.DOC", xlsPath = root / L"legacy.xls", pptPath = root / L"legacy.ppt";
    for (const auto& path : {docPath, xlsPath, pptPath}) {
        put(path, cfb({}));
        require(readOfficePreview(path.native()).noticeCode == L"office-legacy", "valid OLE without expected streams");
        put(path, cfb({{"EncryptionInfo", {}}}));
        require(readOfficePreview(path.native()).noticeCode == L"office-protected", "encrypted Office compound");
        auto bad = cfb({});
        setLE(bad, 30, 31, 2);
        put(path, bad);
        require(readOfficePreview(path.native()).noticeCode == L"invalid-office", "invalid CFB sector shift");
    }

    std::string word(4096, '\0'), table(21, '\0');
    const std::string text = "Hello \x13" "HIDDEN" "\x14" "visible\x15\r";
    setLE(word, 0, 0xa5ec, 2); setLE(word, 2, 0xc1, 2);
    setLE(word, 34, 22, 2); setLE(word, 48, static_cast<uint32_t>(text.size()));
    setLE(word, 124, 34, 2); setLE(word, 394, static_cast<uint32_t>(table.size()));
    word.replace(512, text.size(), text);
    table[0] = 2; setLE(table, 1, 16); setLE(table, 9, static_cast<uint32_t>(text.size()));
    setLE(table, 15, 0x40000400); // compressed text at a byte offset of 512
    put(docPath, cfb({{"WordDocument", word}, {"0Table", table}}));
    const auto doc = readOfficePreview(docPath.native());
    require(doc.noticeCode.empty() && doc.kind == OfficeKind::Word &&
        doc.markdown == L"Hello visible\n\n", "Word FAT, CLX piece table and field results");
    MarkdownDocument direct;
    require(readWordModel(docPath.native(), direct).noticeCode.empty() && direct.blocks.size() == 1 &&
        direct.blocks.front().text == L"Hello visible", "binary Word literal model");
    setLE(word, 10, 0x100, 2);
    put(docPath, cfb({{"WordDocument", word}}));
    require(readOfficePreview(docPath.native()).noticeCode == L"office-protected", "Word FIB encryption flag");

    const auto record = [](std::string& out, uint16_t id, std::string_view contents) {
        le(out, id, 2); le(out, contents.size(), 2); out += contents;
    };
    std::string book, bounds(6, '\0'), sst, cell(6, '\0');
    record(book, 0x809, hexBytes("00060500"));
    const auto position = book.size() + 4;
    bounds.append("\5\0Sheet", 7);
    record(book, 0x85, bounds);
    le(sst, 1, 4); le(sst, 1, 4); le(sst, 4, 2); sst.append("\0" "Te", 3);
    record(book, 0xfc, sst);
    record(book, 0x3c, hexBytes("0173007400"));
    record(book, 0x0a, {});
    setLE(book, position, static_cast<uint32_t>(book.size()));
    record(book, 0x809, hexBytes("00061000"));
    le(cell, 0, 4);
    record(book, 0xfd, cell);
    setLE(cell, 2, 1, 2); setLE(cell, 6, (42u << 2) | 2);
    record(book, 0x27e, cell);
    record(book, 0x0a, {});
    put(xlsPath, cfb({{"Workbook", book}}));
    const auto xls = readOfficePreview(xlsPath.native());
    require(xls.markdown.empty(), "BIFF model only");
    require(xls.noticeCode.empty() && xls.sheets.size() == 1 && xls.sheets[0].name == L"Sheet" &&
        xls.sheets[0].rows == std::vector<std::vector<std::wstring>>{{L"Test", L"42"}},
        "BIFF8 MiniFAT, BOUNDSHEET, SST/CONTINUE wide text and RK value");
    auto loop = cfb({{"Workbook", book}});
    // MiniFAT sector 2, and mini-sector 0 points back to itself.
    setLE(loop, 1536, 0);
    put(xlsPath, loop);
    require(readOfficePreview(xlsPath.native()).noticeCode == L"invalid-office", "CFB MiniFAT cycle rejected");
    book.clear();
    record(book, 0x809, hexBytes("00060500")); record(book, 0x2f, {}); record(book, 0x0a, {});
    put(xlsPath, cfb({{"Workbook", book}}));
    require(readOfficePreview(xlsPath.native()).noticeCode == L"office-protected", "BIFF FILEPASS");

    const auto atom = [](uint16_t id, uint16_t flags, std::string_view data) {
        std::string out;
        le(out, flags, 2); le(out, id, 2); le(out, data.size(), 4); out += data;
        return out;
    };
    std::string ref;
    le(ref, 2, 4);
    std::string deck = atom(1000, 15, atom(4080, 15, atom(1011, 0, ref) + atom(4008, 0, "Body text")));
    const auto slide = deck.size();
    deck += atom(1006, 15, atom(4008, 0, "Slide title"));
    const auto persistOffset = deck.size();
    std::string persist;
    le(persist, (2u << 20) + 1, 4); le(persist, 0, 4); le(persist, slide, 4);
    deck += atom(6002, 0, persist);
    const auto editOffset = deck.size();
    std::string edit(28, '\0'), user(12, '\0');
    setLE(edit, 12, static_cast<uint32_t>(persistOffset)); setLE(edit, 16, 1);
    deck += atom(4085, 0, edit);
    setLE(user, 4, 0xe391c05f); setLE(user, 8, static_cast<uint32_t>(editOffset));
    put(pptPath, cfb({{"PowerPoint Document", deck}, {"Current User", atom(4086, 0, user)}}));
    const auto ppt = readOfficePreview(pptPath.native());
    require(ppt.noticeCode.empty() && ppt.slides.size() == 1 && ppt.slides[0].title == L"Slide title",
        "binary PPT persist directory and slide order");
    contains(ppt.markdown, L"Body text", "binary PPT text atoms");
    setLE(user, 4, 0xf3d1c4df);
    put(pptPath, cfb({{"Current User", atom(4086, 0, user)}}));
    require(readOfficePreview(pptPath.native()).noticeCode == L"office-protected", "binary PPT encryption token");
}

void officeTest(const fs::path& root) {
    const std::string doc =
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body><w:p><w:p"
        "Pr><w:pStyle w:val=\"Heading1\"/></w:pPr><w:r><w:t>Word &amp; &lt;text&gt;</w:t></w:r></w:p><w:p><w:pP"
        "r><w:numPr><w:ilvl w:val=\"1\"/><w:numId w:val=\"2\"/></w:numPr></w:pPr><w:r><w:t>Item</w:t></w:r></w:p>"
        "<w:tbl><w:tr><w:tc><w:p><w:r><w:t>Column A</w:t></w:r></w:p></w:tc><w:tc><w:p><w:r><w:t>Column B</w:"
        "t></w:r></w:p></w:tc></w:tr><w:tr><w:tc><w:p><w:r><w:t>Cell | two</w:t></w:r></w:p></w:tc><w:tc><w:p"
        "><w:r><w:t>Value</w:t></w:r></w:p></w:tc></w:tr></w:tbl><w:p><w:r><w:t>abcabcabcabcabcabcabcabcabcab"
        "cabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabc"
        "abcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabca"
        "bcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcab"
        "cabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabc"
        "abcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabcabca"
        "bcabcabcabc</w:t></w:r></w:p></w:body></w:document>";
    // Raw zlib DEFLATE of the exact XML above, exercising dynamic trees and backreferences.
    const auto dynamic = hexBytes(
        "ed944d4bc4301086ff4ae8a14767dd8387b45b502fee4d10f49c26b15b9824259d6e76c11f6f37fd50b445bc2f0c33f9"
        "78df3c1308c903574e76465b622783b6e561971c881a0ed0ca8336a2bd718db6fddebbf346503ff51504e755e39dd46d"
        "5bdbca206c379b3b30a2b64991075e3a75bed426a6671fcb0b9d51b3c08f0277c99316aa77de2650e4306b62a2e2ad3f"
        "9da5c234194b9132d2274a2bca2e428a723f987e226c6786418d479c481111f7f66a5adb8ed8d1f0ab813d69b348a312"
        "631974726e60f43d3aec8c65f70b5e98f4abae877517ccc835b046641f8c82fb1ffa5560a7ffe4c27cf1ef5e51ca6b5c"
        "6331969fd4f02dc0d797537c02");
    const auto package = root / L"sample.odt";
    put(package, zip({{"content.xml", "<body><p>Hello <span>world</span></p></body>", {}}}));
    auto paragraphs = readPackageText(package.native(), false, nullptr);
    require(paragraphs.blocks.size() == 1 && paragraphs.blocks[0].text == L"Hello world", "package literal text");
    put(package, zip({{"content.xml", "<!DOCTYPE body><body><p>abc</p></body>", {}}}));
    require(readPackageText(package.native(), false, nullptr).blocks.empty(), "package DTD rejected");
    put(package, zip({{"content.xml", "<table><table-row><table-cell><p>A</p></table-cell>"
        "<table-cell><p>B</p></table-cell></table-row></table>", {}}}));
    const auto grid = readPackageText(package.native(), false, nullptr);
    require(grid.blocks.size() == 1 && grid.blocks.front().tableHeaders.size() == 2, "ODF table");
    const auto wordPath = root / L"word.docx";
    const auto wordBytes = zip({{"word/document.xml", doc, dynamic}, {"_rels/.rels",
        rels(rel("rId", "officeDocument", "word/document.xml")), {}}});
    put(wordPath, wordBytes);
    const auto word = readOfficePreview(wordPath.native());
    if (!word.noticeCode.empty()) std::wcerr << L"Word returned " << word.noticeCode << L'\n';
    require(word.noticeCode.empty() && word.kind == OfficeKind::Word && !word.truncated, "Word dynamic DEFLATE");
    MarkdownDocument direct;
    require(readWordModel(wordPath.native(), direct).noticeCode.empty() && direct.outline.size() == 1 &&
        direct.outline.front().text == L"Word & <text>" && direct.blocks.size() >= 3 &&
        direct.blocks[1].kind == MarkdownBlockKind::ListItem &&
        direct.blocks[2].tableRows.at(0).at(0) == L"Cell | two", "direct Word blocks preserve literal text");
    const std::atomic_bool cancelled{true};
    require(!readWordModel(wordPath.native(), direct, &cancelled).noticeCode.empty() &&
        direct.blocks.empty(), "cancelled Word cannot publish old blocks");
    contains(word.markdown, L"# Word \\& \\<text\\>", "Word heading + escaping");
    contains(word.markdown, L"   - Item\n", "Word nested list");
    contains(word.markdown, L"| Column A | Column B |", "Word table header");
    contains(word.markdown, L"| Cell \\| two | Value |", "Word table cells");

    const auto workbook = R"(<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><sheets><sheet name="Cached results" sheetId="1" r:id="data"/></sheets></workbook>)";
    const auto strings = R"(<sst xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><si><r><t>Shared</t></r><r><t> text</t></r></si></sst>)";
    const auto worksheet = R"(<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><sheetData><row r="1"><c r="A1" t="s"><v>0</v></c><c r="C1"><f>2+2</f><v>4</v></c><c r="D1" t="inlineStr"><is><t>inline</t></is></c></row><row r="3"><c r="A3" t="b"><v>1</v></c></row><row r="121"><c r="A121"><v>9</v></c></row></sheetData></worksheet>)";
    const auto xlsx = root / L"book.xlsx";
    put(xlsx, zip({{"xl/workbook.xml", workbook, {}}, {"xl/sharedStrings.xml", strings, deflateFixed(strings)},
        {"xl/worksheets/sheet9.xml", worksheet, deflateStored(worksheet)},
        {"xl/_rels/workbook.xml.rels", rels(rel("data", "worksheet", "worksheets/sheet9.xml")), {}}}));
    const auto excel = readOfficePreview(xlsx.native());
    require(excel.markdown.empty(), "Excel model only");
    std::atomic_bool cancel{true};
    require(readOfficePreview(xlsx.native(), &cancel).noticeCode == L"timeout", "cancel xlsx");
    require(excel.noticeCode.empty() && excel.kind == OfficeKind::Excel && excel.sheets.size() == 1 &&
        excel.sheets[0].name == L"Cached results" && excel.sheets[0].truncated &&
        excel.sheets[0].rows[0] == std::vector<std::wstring>{L"Shared text", L"", L"4", L"inline"} &&
        excel.sheets[0].rows[1].empty() && excel.sheets[0].rows[2][0] == L"TRUE", "Excel named sheet, rich strings, cached cells");

    auto twin = std::string(workbook);
    twin.insert(twin.find("</sheets>"), R"(<sheet name="Next" sheetId="2" r:id="second"/>)");
    put(xlsx, zip({{"xl/workbook.xml", twin, {}}, {"xl/sharedStrings.xml", strings, {}},
        {"xl/worksheets/sheet9.xml", worksheet, {}}, {"xl/worksheets/sheet2.xml", worksheet, {}},
        {"xl/_rels/workbook.xml.rels", rels(rel("data", "worksheet", "worksheets/sheet9.xml") +
            rel("second", "worksheet", "worksheets/sheet2.xml")), {}}}));
    for (size_t tab = 0; tab < 2; ++tab) {
        const auto one = readOfficeTab(xlsx.native(), tab, nullptr);
        require(one.sheets.size() == 2 && one.sheets[1].name == L"Next" &&
            one.sheets[tab].rows == excel.sheets[0].rows && one.sheets[1-tab].rows.empty(), "xlsx on demand");
    }
    std::string large = R"(<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><sheetData>)";
    for (size_t i = 1; i <= 65000; ++i) {
        const auto n = std::to_string(i);
        large += "<row r=\"" + n + "\"><c r=\"A" + n + "\" t=\"inlineStr\"><is><t>station " + n +
            "</t></is></c></row>";
    }
    large += "</sheetData></worksheet>";
    require(large.size() > 4u * 1024 * 1024, "large workbook fixture exceeds old part and XML node limits");
    put(xlsx, zip({{"xl/workbook.xml", workbook, {}}, {"xl/worksheets/sheet9.xml", large, deflateStored(large)},
        {"xl/_rels/workbook.xml.rels", rels(rel("data", "worksheet", "worksheets/sheet9.xml")), {}}}));
    const auto early = readOfficePreview(xlsx.native());
    require(early.noticeCode.empty() && early.truncated && early.sheets.size() == 1 &&
        early.sheets[0].truncated && early.sheets[0].rows.size() == 120 &&
        early.sheets[0].rows[0][0] == L"station 1" && early.sheets[0].rows.back()[0] == L"station 120",
        "large XLSX returns the first 120 rows instead of an Office limit notice");

    const auto presentation = R"(<p:presentation xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"><p:sldIdLst><p:sldId id="256" r:id="second"/><p:sldId id="257" r:id="first"/></p:sldIdLst></p:presentation>)";
    const auto slide = [](std::string_view title, std::string_view text) {
        return R"(<p:sld xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main" xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main"><p:cSld><p:spTree><p:sp><p:nvSpPr><p:nvPr><p:ph type="title"/></p:nvPr></p:nvSpPr><p:txBody><a:p><a:r><a:t>)" +
            std::string(title) + "</a:t></a:r></a:p></p:txBody></p:sp><p:sp><p:txBody><a:p><a:r><a:t>" +
            std::string(text) + "</a:t></a:r></a:p></p:txBody></p:sp></p:spTree></p:cSld></p:sld>";
    };
    const auto pptx = root / L"deck.pptx";
    const auto first = slide("Physical one", "Later body");
    const auto second = slide("Presented first", "Here is the body");
    put(pptx, zip({{"ppt/presentation.xml", presentation, {}}, {"ppt/slides/slide1.xml", first, {}},
        {"ppt/slides/slide2.xml", second, deflateFixed(second)},
        {"ppt/_rels/presentation.xml.rels", rels(rel("first", "slide", "slides/slide1.xml") +
            rel("second", "slide", "slides/slide2.xml")), {}}}));
    MarkdownDocument pages;
    const auto staticDeck = readWordModel(pptx.native(), pages);
    require(staticDeck.noticeCode.empty() && pages.slideRatio > 1 && pages.outline.size() == 2 &&
            pages.blocks.size() >= 2 && pages.blocks[1].text == L"Here is the body", "literal slide pages");
    const auto deck = readOfficePreview(pptx.native());
    require(readOfficePreview(pptx.native(), &cancel).noticeCode == L"timeout", "cancel pptx");
    require(deck.noticeCode.empty() && deck.kind == OfficeKind::PowerPoint && deck.slides.size() == 2 &&
        deck.slides[0].number == 1 && deck.slides[0].title == L"Presented first" &&
        deck.slides[1].title == L"Physical one", "PowerPoint presentation order and slide titles");
    contains(deck.markdown, L"Here is the body", "PowerPoint body text");

    const std::string block(8192, 'x');
    std::string wordLarge = R"(<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body>)";
    std::string slideLarge = R"(<p:sld xmlns:p="http://schemas.openxmlformats.org/presentationml/2006/main" xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main"><p:sp><p:txBody>)";
    for (size_t i = 0; i < 530; ++i) {
        wordLarge += "<w:p><w:r><w:t>" + block + "</w:t></w:r></w:p>";
        slideLarge += "<a:p><a:r><a:t>" + block + "</a:t></a:r></a:p>";
    }
    wordLarge += "</w:body></w:document>";
    slideLarge += "</p:txBody></p:sp></p:sld>";
    put(wordPath, zip({{"word/document.xml", wordLarge, deflateStored(wordLarge)}}));
    put(pptx, zip({{"ppt/slides/slide1.xml", slideLarge, deflateStored(slideLarge)}}));
    for (const auto& path : {wordPath, pptx}) {
        const auto bounded = readOfficePreview(path.native());
        require(bounded.noticeCode.empty() && bounded.truncated && bounded.markdown.size() > 150u * 1024 &&
            bounded.markdown.size() <= 160u * 1024, "large DOCX and PPTX return partial Markdown");
    }

    put(wordPath, cfb({}));
    require(readOfficePreview(wordPath.native()).noticeCode == L"office-legacy", "OLE2 legacy detection");
    put(wordPath, cfb({{"EncryptedPackage", {}}}));
    require(readOfficePreview(wordPath.native()).noticeCode == L"office-protected", "OLE2 encryption directory detection");
    put(wordPath, zip({{"word/document.xml", "<!DOCTYPE d [<!ENTITY x SYSTEM 'file:///C:/forbidden'>]>" + doc, {}}}));
    require(readOfficePreview(wordPath.native()).noticeCode == L"invalid-office", "XML DTD denied");
    auto corrupt = wordBytes;
    corrupt[30 + std::string_view("word/document.xml").size()] ^= 1;
    put(wordPath, corrupt);
    require(readOfficePreview(wordPath.native()).noticeCode == L"invalid-office", "corrupt DEFLATE/CRC rejected");
}

void hostTest(const fs::path& root) {
    const auto requests = root / L"requests";
    constexpr auto uuid = L"99a38af0-526f-409e-9aac-eedb96b08fed";
    const auto requestDir = requests / uuid;
    fs::create_directories(requestDir);
    const auto file = requestDir / L"request.previewreq";
    const auto envelope = "\xef\xbb\xbf" R"({"name":"Hello.md","size":7,"body":"# Hello","openable":true,"locatable":true,
       "ext":"md","zh":false,"truncated":false,"editable":true,"reloadable":true,"sourceChanges":true,
       "childWindow":"markdown","navigable":{"previous":false,"next":true}})";
    put(file, envelope);
    const auto req = readHostProtocolRequest(file.native(), requests.native());
    require(req.status == HostRequestStatus::Accepted && req.content == HostContent::Text && req.session == uuid &&
        req.name == L"Hello.md" && req.body == L"# Hello" && req.size == 7 && req.openable &&
        req.locatable == true && req.editable && req.reloadable && req.sourceChanges && req.navigateNext,
        "host parses v1 request and capabilities");
    require(!writeHostProtocolMarker(file.native(), HostMarker::Ready, (root / L"not-the-root").native()),
        "host rejects a path outside its pinned root");
    require(writeHostProtocolMarker(file.native(), HostMarker::Presented, requests.native()) &&
        fs::is_regular_file(requestDir / L"presented") && get(requestDir / L"presented").empty(), "presented marker");
    put(requestDir / L"ready", "old");
    require(writeHostProtocolMarker(file.native(), HostMarker::Ready, requests.native()) &&
        get(requestDir / L"ready") == "dismiss-v1" &&
        writeHostProtocolMarker(file.native(), HostMarker::Closed, requests.native()) &&
        fs::is_regular_file(requestDir / L"closed") && get(requestDir / L"closed").empty(), "atomic ready replacement + closed");
    for (const auto marker : {HostMarker::Open, HostMarker::Locate, HostMarker::Failed, HostMarker::Blocked})
        require(writeHostProtocolMarker(file.native(), marker, requests.native()), "other v1 lifecycle markers");
    for (const auto& entry : fs::directory_iterator(requestDir))
        require(entry.path().extension() != L".tmp", "marker temporary file removed by rename");
    require(get(file) == envelope, "host input never modified");
    put(file, R"({"name":"x","size":1,"image":"../outside.png","width":1,"height":1})");
    require(readHostProtocolRequest(file.native(), requests.native()).status == HostRequestStatus::InvalidRequest,
        "staged image paths cannot escape");
    const auto image = "image-" + std::string(64, 'a') + ".png";
    put(file, "{\"name\":\"preview.pdf\",\"size\":256,\"image\":\"" + image +
        "\",\"width\":1,\"height\":1,\"page\":1.0,\"pageCount\":2,\"pdfText\":true}");
    require(readHostProtocolRequest(file.native(), requests.native()).status == HostRequestStatus::InvalidRequest,
        "missing staged image is not accepted");
    put(requests / image, hexBytes("89504e470d0a1a0a0000000d4948445200000001000000010804000000b51c0c02"
        "0000000b4944415478da6364f80f00010501012718e3660000000049454e44ae426082"));
    const auto imageRequest = readHostProtocolRequest(file.native(), requests.native());
    require(imageRequest.status == HostRequestStatus::Accepted && imageRequest.content == HostContent::Image &&
        imageRequest.asset.page == 1 && imageRequest.asset.pageCount == 2 && imageRequest.pdfText,
        "staged image in namespace root and PDF metadata");
    put(file, R"({"name":"x","size":1,"body":"x","body":"other"})");
    require(readHostProtocolRequest(file.native(), requests.native()).status == HostRequestStatus::InvalidRequest,
        "duplicate JSON fields rejected");
    put(file, std::string(1024 * 1024 + 1, ' '));
    require(readHostProtocolRequest(file.native(), requests.native()).status == HostRequestStatus::Limit, "request byte limit");
    put(file, "");
    put(requestDir / L"preparing", "");
    require(readHostProtocolRequest(file.native(), requests.native()).status == HostRequestStatus::Preparing, "preparing request");
    put(requestDir / L"cancelled", "");
    require(readHostProtocolRequest(file.native(), requests.native()).status == HostRequestStatus::Cancelled, "cancelled request");
    fs::remove(requestDir / L"cancelled");
    put(file, R"({"name":"n.ipynb","size":)" + std::to_string(notebookJson.size()) + R"(,"notebook":true})");
    put(requestDir / L"notebook.json", notebookJson);
    const auto staged = readHostProtocolRequest(file.native(), requests.native());
    require(staged.status == HostRequestStatus::Accepted && staged.notebook && staged.notebook->cells.size() == 2,
        "host staged Notebook payload");
    const auto alias = requests / L"e00663df-beac-4ef5-8698-150381a142a0";
    if (CreateSymbolicLinkW(alias.c_str(), requestDir.c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY |
        SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        const auto redirected = alias / L"request.previewreq";
        require(readHostProtocolRequest(redirected.native(), requests.native()).status == HostRequestStatus::InvalidPath &&
            !writeHostProtocolMarker(redirected.native(), HostMarker::Ready, requests.native()), "symlink request scope rejected");
    }
}
} // namespace

int wmain(int argc, wchar_t** argv) try {
    const Scratch scratch;
    sqliteTest(scratch.root);
    notebookTest(scratch.root);
    graphvizTest(scratch.root);
    officeTest(scratch.root);
    legacyOfficeTest(scratch.root);
    hostTest(scratch.root);
    std::cout << "Phase3Tests: 6/6 suites passed (SQLite, Notebook, Graphviz, OOXML, legacy Office, Host Protocol v1).\n";
    // Optional real-file smoke test; the normal suite uses self-contained fixtures.
    for (int i = 1; i < argc; ++i) {
        const auto result = readOfficePreview(argv[i]);
        require(result.noticeCode.empty() && (!result.markdown.empty() || !result.sheets.empty()), "Office smoke file preview");
        if (result.kind == OfficeKind::Excel)
            require(!result.sheets.empty() && !result.sheets.front().rows.empty(), "Excel smoke file cells");
        std::wcout << L"Office smoke passed: " << fs::path(argv[i]).filename().native() << L'\n';
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "Phase3Tests: " << error.what() << '\n';
    return 1;
}
