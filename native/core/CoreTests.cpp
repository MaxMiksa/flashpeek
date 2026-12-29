#include "IpcChannel.h"

#include <array>
#include <chrono>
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
constexpr size_t limit = 160 * 1024;

void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

class Scratch {
public:
    Scratch() {
        wchar_t guid[40]{};
        GUID id{};
        require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, guid, ARRAYSIZE(guid)) != 0, "temporary GUID");
        root = fs::temp_directory_path() / (std::wstring(L"FlashPeek-CoreTests-") + guid);
        require(fs::create_directory(root), "temporary directory");
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    fs::path root;
};

void put(const fs::path& path, std::string_view bytes) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    require(stream.good(), "fixture write");
}

std::string contents(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    require(stream.good(), "fixture read");
    return {std::istreambuf_iterator<char>(stream), {}};
}

PreviewDocument inspect(const fs::path& path, bool readOnly = false) {
    return inspectFile(path.native(), readOnly, false);
}

void checkEncodings(const fs::path& root) {
    const auto text = root / L"encoding.txt";
    put(text, "snow \xe9\x9b\xaa\n");
    auto doc = inspect(text);
    require(doc.kind == PreviewKind::Text && doc.textBody == L"snow \u96ea\n" && doc.encoding == "utf-8" &&
        doc.editable && doc.identity.valid && doc.identity.size == 9, "UTF-8 and identity");
    put(text, "\xef\xbb\xbfsnow \xe9\x9b\xaa\r\n");
    doc = inspect(text);
    require(doc.textBody == L"snow \u96ea\n" && doc.hasUtf8Bom && doc.lineEnding == LineEnding::CrLf, "UTF-8 BOM and CRLF");
    const char utf16le[] = "\xff\xfe\xea\x96\r\0\n\0";
    put(text, {utf16le, sizeof(utf16le) - 1});
    doc = inspect(text);
    require(doc.textBody == L"\u96ea\n" && doc.encoding == "utf-16le" && !doc.hasUtf8Bom, "UTF-16LE");
    const char utf16be[] = "\xfe\xff\x96\xea\0\r\0\n";
    put(text, {utf16be, sizeof(utf16be) - 1});
    doc = inspect(text);
    require(doc.textBody == L"\u96ea\n" && doc.encoding == "utf-16be", "UTF-16BE");
    put(text, "\xd6\xd0\xce\xc4");
    doc = inspect(text);
    require(doc.textBody == L"\u4e2d\u6587" && doc.encoding == "gbk", "GBK fallback");
    put(text, std::string_view("binary\0data\x01", 12));
    doc = inspect(text);
    require(doc.kind == PreviewKind::Status && doc.noticeKind == NoticeKind::Failed &&
        doc.noticeCode == L"invalid-text" && !doc.editable && doc.textBody.empty(), "binary rejection");
    put(text, "\xef\xbb\xbf\xf0\x9f");
    require(inspect(text).noticeCode == L"invalid-text", "incomplete UTF-8 at EOF");
    put(text, "\xc2\x85");
    require(inspect(text).noticeCode == L"invalid-text", "UTF-8 control is not reinterpreted as GBK");
    put(text, "");
    doc = inspect(text);
    require(doc.kind == PreviewKind::Text && doc.textBody.empty() && doc.editable, "empty text");
}

void checkPaging(const fs::path& root) {
    const auto path = root / L"paging.log";
    const std::string glyph = "\xf0\x9f\x98\x80";
    const std::string first = std::string(limit - 1, 'a');
    const std::string second = glyph + std::string(limit - 5, 'b');
    const std::string data = first + second + "\r\n" +
        std::string(500 * 1024 - first.size() - second.size() - 2, 'c');
    put(path, data);
    auto doc = inspect(path);
    require(doc.kind == PreviewKind::Text && doc.truncated && !doc.editable && doc.textPaging &&
        doc.textPaging->totalBytes == data.size() && doc.textPaging->chunkStart == 0 &&
        doc.textPaging->chunkEnd == limit - 1 && !doc.textPaging->hasPrevious && doc.textPaging->hasNext &&
        doc.textBody == std::wstring(limit - 1, L'a'), "bounded head before split UTF-8");
    require(loadTextChunk(doc, TextChunkAction::Next) && doc.textPaging->chunkStart == limit - 1 &&
        doc.textPaging->chunkEnd == first.size() + second.size() && doc.textBody.starts_with(L"\U0001f600") &&
        doc.textBody.back() == L'b', "next page keeps UTF-8 and CRLF intact");
    require(loadTextChunk(doc, TextChunkAction::Next) && doc.textBody.starts_with(L"\nc"), "CRLF on following page");
    require(loadTextChunk(doc, TextChunkAction::Prev) && doc.textPaging->chunkEnd == first.size() + second.size() &&
        doc.textBody.back() == L'b', "previous page");
    require(loadTextChunk(doc, TextChunkAction::Tail) && doc.textPaging->chunkEnd == data.size() &&
        doc.textPaging->hasPrevious && !doc.textPaging->hasNext && doc.textBody.back() == L'c', "tail page");
    require(!loadTextChunk(doc, TextChunkAction::Next), "no next page after tail");
    require(loadTextChunk(doc, TextChunkAction::Head) && doc.textPaging->chunkEnd == limit - 1 &&
        !doc.textPaging->hasPrevious, "head reset");
    put(path, data + "!");
    require(!loadTextChunk(doc, TextChunkAction::Next), "paging rejects changed source");

    std::string gbk;
    gbk.reserve(data.size());
    for (size_t i = 0; i < data.size() / 2; ++i) gbk += "\xd6\xd0";
    put(path, gbk);
    doc = inspect(path);
    require(doc.encoding == "gbk" && loadTextChunk(doc, TextChunkAction::Tail) &&
        doc.textBody == std::wstring(limit / 2, L'\u4e2d'), "GBK tail without an ASCII alignment marker");
}

void checkSaving(const fs::path& root) {
    const auto path = root / L"edit.json";
    put(path, "\xef\xbb\xbf{\r\n}\r\n");
    auto doc = inspect(path);
    require(doc.editable && doc.manualSave, "writable config uses manual save");
    auto outcome = saveTextDocument(doc, L"{\n  \"hello\": true\n}\n");
    if (outcome != SaveOutcome::Saved) {
        std::cerr << "Save outcome: " << static_cast<int>(outcome) << " (Win32 " << GetLastError() << ")\n";
    }
    require(outcome == SaveOutcome::Saved &&
        contents(path) == "\xef\xbb\xbf{\r\n  \"hello\": true\r\n}\r\n", "atomic save preserves UTF-8 BOM and CRLF");
    require(doc.identity.valid && doc.identity.size == contents(path).size(), "save updates identity");
    require(saveTextDocument(doc, L"{}\n") == SaveOutcome::Saved &&
        contents(path) == "\xef\xbb\xbf{}\r\n", "repeat save via updated snapshot");
    require(saveTextDocument(doc, std::wstring(limit, L'\n')) == SaveOutcome::Limit, "serialized byte limit");
    const auto lastWrite = fs::last_write_time(path);
    put(path, "outside");
    fs::last_write_time(path, lastWrite + std::chrono::seconds(10));
    require(saveTextDocument(doc, L"must not overwrite\n") == SaveOutcome::Conflict &&
        contents(path) == "outside", "same-size external modification conflict");
    doc = inspect(path, true);
    require(!doc.editable && saveTextDocument(doc, L"cannot save") == SaveOutcome::Invalid, "explicit read-only");

    const auto plain = root / L"plain.txt";
    put(plain, "old");
    doc = inspect(plain);
    std::wstring draft = L"snapshot";
    auto snapshot = textSaveSnapshot(doc, draft);
    draft += L" edited";
    require(saveTextDocument(snapshot, snapshot.textBody) == SaveOutcome::Saved &&
        contents(plain) == "snapshot" && draft == L"snapshot edited" && doc.textBody == L"old",
        "save snapshot isolated from later edits");
    require(saveTextDocument(doc, draft) == SaveOutcome::Conflict, "stale snapshot cannot overwrite replacement");
    doc = inspect(plain);
    require(saveTextDocument(doc, L"new\n") == SaveOutcome::Saved && contents(plain) == "new\n", "plain UTF-8 LF save");
}

void checkSyntax(const fs::path& root) {
    std::vector<SyntaxSpan> spans;
    const std::wstring cpp = L"return int(0x2a) + \"x\\\"y\"; // comment\n/* block */";
    tokenizeSyntax(cpp, L"cpp", spans);
    const std::array<std::pair<std::wstring_view, TokenKind>, 6> expected{{
        {L"return", TokenKind::Keyword}, {L"int", TokenKind::Type}, {L"0x2a", TokenKind::Number},
        {L"\"x\\\"y\"", TokenKind::String}, {L"// comment", TokenKind::Comment}, {L"/* block */", TokenKind::Comment}}};
    require(spans.size() == expected.size(), "syntax span count");
    for (size_t i = 0; i < spans.size(); ++i) {
        const auto& s = spans[i];
        require(std::wstring_view(cpp).substr(s.start, s.length) == expected[i].first &&
            s.kind == expected[i].second, "syntax offsets and token kinds");
    }
    tokenizeSyntax(L"SELECT 'it''s' -- SQL", L"sql", spans);
    require(spans.size() == 3 && spans[0].kind == TokenKind::Keyword && spans[1].length == 7 &&
        spans[2].kind == TokenKind::Comment, "SQL syntax");
    tokenizeSyntax(L"def f(): # Python", L"py", spans);
    require(spans.size() == 2 && spans.back().kind == TokenKind::Comment, "hash comments");
    const auto path = root / L"syntax.py";
    put(path, "return 123\n");
    auto doc = inspect(path);
    require(doc.lineNumbers && doc.syntaxSpans.size() == 2, "inspection highlights code");
    put(path, std::string(1500, '\n') + "return 123\n");
    require(inspect(path).syntaxSpans.empty(), "long documents skip syntax");
}

void checkFileKinds(const fs::path& root) {
    const auto offline = root / L"offline.txt";
    put(offline, "cloud fixture");
    require(SetFileAttributesW(offline.c_str(), FILE_ATTRIBUTE_OFFLINE) != FALSE, "set offline attribute");
    const HANDLE locked = CreateFileW(offline.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    require(locked != INVALID_HANDLE_VALUE, "exclusive fixture handle");
    const auto cloud = inspect(offline);
    CloseHandle(locked);
    require(cloud.kind == PreviewKind::Status && cloud.noticeKind == NoticeKind::Limit &&
        cloud.noticeCode == L"cloud-only" && !cloud.identity.valid && !cloud.openable, "cloud reported before file open");
    require(inspectFile(LR"(\\.\PhysicalDrive0)", false, false).noticeCode == L"file-unavailable", "device path rejected");
    require(inspect(root / L"NUL.txt").noticeCode == L"file-unavailable", "DOS device alias rejected");

    const auto card = root / L"sample.torrent";
    put(card, "d4:infod6:lengthi10e4:name8:demo.txtee");
    const auto data = inspect(card);
    require(data.kind == PreviewKind::Text && !data.editable && data.textBody.find(L"demo.txt") != std::wstring::npos,
            "read-only torrent metadata");
    put(card, "d4:infod4:name99999:shortee");
    require(inspect(card).kind == PreviewKind::Status, "invalid bencode length");
    const auto rich = root / L"sample.rtf";
    put(rich, "{\\rtf1\\ansi Hello\\par World}");
    require(inspect(rich).textBody == L"Hello\nWorld" && !inspect(rich).editable, "plain RTF preview");
    const auto unknown = root / L"asset.binary";
    put(unknown, "data");
    const auto unsupported = inspect(unknown);
    require(unsupported.kind == PreviewKind::Status && unsupported.noticeKind == NoticeKind::Unsupported &&
        unsupported.noticeCode == L"unsupported" && unsupported.identity.valid, "unsupported status");
    const auto image = root / L"asset.webp";
    put(image, "");
    require(inspect(image).kind == PreviewKind::Image, "image handoff");
    fs::resize_file(image, 32ull * 1024 * 1024 + 1);
    const auto tooLarge = inspect(image);
    require(tooLarge.noticeKind == NoticeKind::Limit && tooLarge.noticeCode == L"too-large", "image byte limit");

    const auto target = root / L"target";
    const auto link = root / L"directory-link";
    fs::create_directory(target);
    put(target / L"linked.txt", "linked file");
    if (CreateSymbolicLinkW(link.c_str(), target.c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY |
        SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) ||
        CreateSymbolicLinkW(link.c_str(), target.c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY)) {
        const auto linked = inspect(link / L"linked.txt");
        require(linked.kind == PreviewKind::Text && linked.readOnly && !linked.editable &&
            linked.readOnlyReason == L"directory-link", "ancestor symlink is read-only");
    }
}

void checkNeighbors(const fs::path& root) {
    const auto directory = root / L"neighbors";
    fs::create_directory(directory);
    for (auto name : {L"file1.txt", L"file2.txt", L"file3.txt", L"file10.txt"}) put(directory / name, "");
    require(SetFileAttributesW((directory / L"file3.txt").c_str(), FILE_ATTRIBUTE_HIDDEN) != FALSE, "hide fixture");
    fs::create_directory(directory / L"file4.txt");
    std::wstring next;
    const auto file = directory / L"file2.txt";
    require(findDirectoryNeighbor(file.native(), 1, next) && next == (directory / L"file10.txt").native(),
        "natural sort skips hidden files and directories");
    require(findDirectoryNeighbor(file.native(), -1, next) && next == (directory / L"file1.txt").native(), "previous file");
    require(!findDirectoryNeighbor(next, -1, next), "no wrap at directory edge");
    fs::remove(directory / L"file10.txt");
    put(directory / L"file5.txt", "");
    require(findDirectoryNeighbor(file.native(), 1, next) && next == (directory / L"file5.txt").native(),
        "invalidate stale directory index");
    clearDirectoryIndex();
}

void checkPipe(const fs::path& root) {
    const std::wstring executable = (root / L"FlashPeek.exe").native();
    const std::wstring variant = root.native() + L"/./flashpeek.EXE";
    const auto name = buildCliPipeName(executable);
    require(name.starts_with(LR"(\\.\pipe\FlashPeek.Native.v1.S-1-)") &&
        name == buildCliPipeName(variant) && name != buildCliPipeName(executable + L".other"), "per-user normalized pipe name");
    const std::wstring requestPath = (root / L"\u6587\u4ef6.txt").native();
    const HWND window = GetDesktopWindow();
    const DWORD callerThread = GetCurrentThreadId();
    CliPipeServer server;
    std::atomic_bool slow = false, entered = false;
    const auto handler = [&](const CliRequest& req) -> CliResponse {
        require(GetCurrentThreadId() != callerThread, "background callback");
        if (slow) {
            entered = true;
            while (slow) Sleep(1);
        }
        if (req.close) {
            require(req.path.empty() && !req.wait && !req.newWindow && !req.readOnly && !req.benchTrace &&
                req.foregroundHwnd == nullptr, "close request");
            return {};
        }
        require(req.path == requestPath && req.wait && req.newWindow && req.readOnly && req.benchTrace &&
            req.foregroundHwnd == window, "request fields");
        return {17, std::string(96000, 'x'), std::string("a\0b", 3), {12.5, 34.0, 56.25, 78.0, 181.75}};
    };
    require(server.start(executable, handler), "server start");
    CliPipeServer duplicate;
    require(!duplicate.start(variant, handler), "exclusive listener");
    CliRequest request{requestPath, true, true, true, false, true, window};
    CliResponse response;
    require(sendCliPipeRequest(variant, request, response, 3000), "pipe roundtrip");
    require(response.exitCode == 17 && response.stdoutText == std::string(96000, 'x') &&
        response.stderrText == std::string("a\0b", 3) && response.timings.inspectUs == 12.5 &&
        response.timings.decodeUs == 34.0 && response.timings.layoutUs == 56.25 &&
        response.timings.paintUs == 78.0 && response.timings.totalReadyUs == 181.75, "response fields");
    request = {};
    request.close = true;
    require(sendCliPipeRequest(executable, request, response, 3000) && response.exitCode == 0 &&
        response.stdoutText.empty() && response.stderrText.empty(), "second connection");
    slow = true;
    bool replied = false;
    std::thread client([&] { replied = sendCliPipeRequest(executable, request, response, 3000); });
    for (int i = 0; i < 1000 && !entered; ++i) Sleep(1);
    const bool listening = entered && WaitNamedPipeW(name.c_str(), 500);
    slow = false;
    client.join();
    require(listening && replied, "accept next connection during a slow handler");
    // Stop must cancel a pending accept/read instead of waiting for a client.
    HANDLE idle = INVALID_HANDLE_VALUE;
    if (WaitNamedPipeW(name.c_str(), 1000))
        idle = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    require(idle != INVALID_HANDLE_VALUE, "idle connection");
    const uint64_t beforeStop = GetTickCount64();
    server.stop();
    CloseHandle(idle);
    require(GetTickCount64() - beforeStop < 2000, "server stop cancels pending I/O");
    require(!sendCliPipeRequest(executable, request, response, 50), "stopped pipe is unavailable");
}

} // namespace

int main() {
    try {
        const Scratch scratch;
        struct Test { const char* name; void (*run)(const fs::path&); };
        constexpr Test tests[] = {
            {"text encodings and binary rejection", checkEncodings},
            {"bounded text paging", checkPaging},
            {"atomic saving and conflicts", checkSaving},
            {"syntax highlighting", checkSyntax},
            {"local file kinds and cloud rejection", checkFileKinds},
            {"Explorer-like directory neighbors", checkNeighbors},
            {"named pipe roundtrip and shutdown", checkPipe},
        };
        for (const auto& test : tests) {
            try {
                test.run(scratch.root);
                std::cout << "[PASS] " << test.name << '\n';
            } catch (const std::exception& error) {
                std::cerr << "[FAIL] " << test.name << ": " << error.what() << '\n';
                return 1;
            }
        }
        std::cout << std::size(tests) << '/' << std::size(tests) << " core test groups passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "CoreTests setup failed: " << error.what() << '\n';
        return 1;
    }
}
