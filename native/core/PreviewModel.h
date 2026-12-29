#pragma once
#include <cstdint>
#include "CancelToken.h"
#include <string>
#include <string_view>
#include <vector>
#include <optional>
#include <memory>
#include <windows.h>

namespace fp {

enum class PreviewKind : uint8_t {
    None = 0,
    Text,
    Image,
    Status,
    // Reserved for Phase 2/3 native viewers
    Markdown,
    Pdf,
    Video,
    Audio,
    Folder,
    Archive,
    Office,
    Sqlite,
    Notebook,
    Graphviz,
    Table,
};

enum class NoticeKind : uint8_t {
    None = 0,
    Unsupported,
    Limit,
    Failed,
};

enum class TokenKind : uint8_t {
    Plain = 0,
    Keyword,
    String,
    Comment,
    Number,
    Type,
};

struct SyntaxSpan {
    uint32_t start = 0;   // UTF-16 code unit offset in body
    uint32_t length = 0;  // UTF-16 code unit length
    TokenKind kind = TokenKind::Plain;
};

struct TextPagingInfo {
    uint64_t totalBytes = 0;
    uint64_t chunkStart = 0;
    uint64_t chunkEnd = 0;
    bool hasPrevious = false;
    bool hasNext = false;
};

enum class LineEnding : uint8_t {
    Lf = 0,
    CrLf,
};

struct FileIdentity {
    uint64_t size = 0;
    uint64_t lastWriteTime = 0;
    uint32_t volumeSerial = 0;
    uint64_t fileIndex = 0;
    bool valid = false;
};

struct PreviewDocument {
    PreviewKind kind = PreviewKind::None;
    std::wstring sourcePath;
    std::wstring displayName;
    std::wstring extension;     // lowercase without dot
    uint64_t fileSize = 0;
    bool zh = false;
    bool openable = true;
    bool locatable = true;
    bool readOnly = false;
    std::wstring readOnlyReason; // e.g. L"directory-link"
    FileIdentity identity;

    // Text / Code / Log payload
    std::wstring textBody;      // normalized LF for rendering/editing
    std::string encoding;       // e.g. "utf-8", "utf-8-bom", "utf-16le", "gbk"
    LineEnding lineEnding = LineEnding::Lf;
    bool hasUtf8Bom = false;
    bool truncated = false;
    bool editable = false;
    bool manualSave = false;
    bool lineNumbers = false;
    std::optional<TextPagingInfo> textPaging;
    std::vector<SyntaxSpan> syntaxSpans;

    // Image metadata (direct WIC load from sourcePath on UI/worker)
    uint32_t imageWidth = 0;
    uint32_t imageHeight = 0;

    // PDF metadata (Phase 2 zero-copy worker)
    uint32_t pdfPage = 0;
    uint32_t pdfPageCount = 0;

    // Media metadata (Phase 2 DXVA2/MF)
    uint64_t mediaDurationMs = 0;
    uint32_t mediaWidth = 0;
    uint32_t mediaHeight = 0;
    bool mediaHasAudio = false;
    bool mediaHasVideo = false;

    // Status notice
    NoticeKind noticeKind = NoticeKind::None;
    std::wstring noticeCode;    // e.g. L"cloud-only", L"too-large", L"unsupported", L"invalid-text"
    std::wstring noticeDetail;

    // Navigation context
    int selectionPosition = 0;  // 1-based if > 0
    int selectionCount = 0;
    bool canNavigatePrev = false;
    bool canNavigateNext = false;
};

// Phase 2 structured preview models (Markdown, Folder/Archive, CSV/TSV, Worker zero-copy frame)
struct MarkdownHeading {
    int level = 1;            // 1..6
    int blockIndex = 0;
    std::wstring text;
};

enum class MarkdownBlockKind : uint8_t {
    Paragraph = 0,
    Heading,
    CodeBlock,
    BlockQuote,
    ListItem,
    Table,
    ThematicBreak,
    Math,
    Mermaid,
};

struct MermaidDiagram;
struct MarkdownBlock {
    MarkdownBlockKind kind = MarkdownBlockKind::Paragraph;
    int level = 0;            // heading level or list indent
    bool ordered = false;
    bool taskChecked = false;
    bool isTask = false;
    int listNumber = 0;
    std::wstring lang;        // for CodeBlock
    std::wstring text;
    std::vector<std::wstring> tableHeaders;
    std::vector<std::vector<std::wstring>> tableRows;
    // Present for Mermaid blocks. text retains the original fenced source.
    std::shared_ptr<const MermaidDiagram> mermaid;
};

struct MarkdownDocument {
    std::vector<MarkdownBlock> blocks;
    std::vector<MarkdownHeading> outline;
    bool truncated = false;
    float slideRatio = 0; // Width/height of a static presentation page; zero for prose.
};

struct OverviewEntry {
    std::wstring name;
    bool isDirectory = false;
    bool isEncrypted = false;
    uint64_t size = 0;
    uint64_t packedSize = 0;
    int64_t modifiedUnixMs = 0;
};

enum class ArchiveNotice { None, Invalid, Limit, EncodedHeader, EncryptedHeader, UnsupportedHeader };
struct OverviewDocument {
    std::wstring kind;        // L"folder", L"zip", L"rar", L"7z", L"tar", L"iso"
    uint64_t files = 0;
    uint64_t folders = 0;
    uint64_t totalBytes = 0;
    uint64_t packedBytes = 0;
    bool truncated = false;
    bool timedOut = false;
    bool listLimited = false;
    std::vector<OverviewEntry> entries;
    ArchiveNotice notice = ArchiveNotice::None;
    uint64_t headerPackedBytes = 0; // 7z next header, or packed metadata stream for encoded headers
    bool joliet = false;
    bool statisticsPending = false;
};
// Archive entry names are inert display paths, not safe filesystem destinations.
using ArchiveListing = OverviewDocument;

struct DelimitedTable {
    std::vector<std::wstring> headers;
    std::vector<std::vector<std::wstring>> rows;
    bool truncated = false;
};

// Zero-copy shared-memory BGRA frame header (used between FlashPeekWorker.exe and FlashPeek.exe)
struct SharedBitmapHeader {
    uint32_t magic = 0x4650424Du; // 'FPBM'
    uint32_t version = 1;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t pageCount = 0;
    uint32_t pageIndex = 0;
    uint32_t status = 0; // 0 = ok, non-zero = error
    uint32_t dataBytes = 0;
    uint32_t reserved = 0;
};

// Phase 2 parsers (implemented in native/core/)
MarkdownDocument parseMarkdownDocument(const std::wstring& body);
DelimitedTable parseDelimitedTable(const std::wstring& body, wchar_t delimiter);
OverviewDocument scanFolderOverview(const std::wstring& folderPath, uint32_t maxEntries = 500, uint32_t timeoutMs = 400,
    bool recursive = false, CancelToken cancel = nullptr);
OverviewDocument scanArchiveOverview(const std::wstring& archivePath, uint32_t maxEntries = 500, CancelToken cancel = nullptr);

struct StageTimings {
    double inspectUs = 0.0;
    double decodeUs = 0.0;
    double layoutUs = 0.0;
    double paintUs = 0.0;
    double totalReadyUs = 0.0;
};

enum class SaveOutcome : uint8_t {
    Saved = 0,
    Conflict,
    Limit,
    Invalid,
    Error,
};

enum class TextChunkAction : uint8_t {
    Head = 0,
    Tail,
    Next,
    Prev,
};

// Core inspection & text services (implemented in native/core/FileInspector.cpp)
bool canOpenLocalHtml(const std::wstring& input);
PreviewDocument inspectFile(const std::wstring& path, bool readOnly, bool zh);
bool loadTextChunk(PreviewDocument& doc, TextChunkAction action);
// Copy only the write authority, encoding policy and immutable draft, never the old body or syntax.
PreviewDocument textSaveSnapshot(const PreviewDocument& doc, std::wstring_view draft);
SaveOutcome saveTextDocument(PreviewDocument& doc, const std::wstring& newBodyLf);
void tokenizeSyntax(const std::wstring& body, const std::wstring& ext, std::vector<SyntaxSpan>& out);
bool isSystemDarkTheme();
bool isSystemReducedMotion();
bool isChineseLocale();

// Native Explorer/Desktop selection (implemented in native/core/ShellSelection.cpp)
struct ExplorerSelectionSnapshot {
    std::vector<std::wstring> paths;
    int focusedIndex = -1;
};
struct ExplorerViewHint;
bool captureExplorerSelection(HWND rootWindow, HWND viewWindow, ExplorerSelectionSnapshot& out,
                              std::shared_ptr<ExplorerViewHint>* hint = nullptr);
void clearDirectoryIndex() noexcept;
bool findDirectoryNeighbor(const std::wstring& currentPath, int direction, std::wstring& outNextPath);

// Zero-copy NamedPipe CLI IPC (implemented in native/core/IpcChannel.cpp)
struct CliRequest {
    std::wstring path;
    bool wait = false;
    bool newWindow = false;
    bool readOnly = false;
    bool close = false;
    bool benchTrace = false;
    HWND foregroundHwnd = nullptr;
};

struct CliResponse {
    int exitCode = 0;
    std::string stdoutText;
    std::string stderrText;
    StageTimings timings;
};

std::wstring buildCliPipeName(const std::wstring& exePath);
bool sendCliPipeRequest(const std::wstring& exePath, const CliRequest& req, CliResponse& resp, uint32_t timeoutMs = 150);

} // namespace fp
