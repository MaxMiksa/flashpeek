#pragma once

#include "CancelToken.h"
#include <functional>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fp {

enum class SqliteCellKind { Null, Text, Blob };
struct SqliteCell {
    SqliteCellKind kind = SqliteCellKind::Null;
    std::wstring text; // Text and numeric values; never contains BLOB data.
    uint64_t blobBytes = 0;
};
struct SqliteColumn { std::wstring name, type; };
struct SqliteTable {
    std::vector<SqliteColumn> columns;
    std::vector<std::vector<SqliteCell>> rows;
    bool rowsLimited = false, columnsLimited = false;
};
struct SqlitePreview {
    bool catalogReused = false;
    std::wstring noticeCode;
    std::vector<std::wstring> tables;
    bool tablesLimited = false;
    std::optional<SqliteTable> table;
};
// Index is relative to a freshly verified, name-sorted catalog. No SQL/identifier input.
SqlitePreview readSqlitePreview(const std::wstring& path, size_t tableIndex = 0, CancelToken cancel = nullptr);

enum class NotebookCellKind { Markdown, Code };
enum class NotebookOutputKind { Stdout, Stderr, Text, Error };
struct NotebookOutput { NotebookOutputKind kind{}; std::wstring text; };
struct NotebookCell {
    NotebookCellKind kind{};
    std::wstring source;
    std::optional<uint64_t> executionCount;
    std::vector<NotebookOutput> outputs;
};
struct NotebookPreview {
    std::wstring noticeCode, language;
    std::vector<NotebookCell> cells;
    size_t totalCells = 0;
    bool truncated = false, skipped = false;
};
NotebookPreview parseNotebook(std::string_view utf8, CancelToken cancel = nullptr);
NotebookPreview readNotebook(const std::wstring& path, CancelToken cancel = nullptr);

enum class GraphvizStatus { Summary, SourceOnly, Limit, InvalidText };
struct GraphvizPreview {
    GraphvizStatus status = GraphvizStatus::SourceOnly;
    std::wstring source;
    bool directed = false, strict = false;
    size_t nodes = 0, edges = 0;
};
GraphvizPreview parseGraphviz(std::string_view utf8, bool truncated = false);
GraphvizPreview readGraphviz(const std::wstring& path);

enum class OfficeKind { Unknown, Word, Excel, PowerPoint };
struct OfficeSheet {
    std::wstring name;
    // Sparse row positions and blank cells are preserved within the preview bounds.
    std::vector<std::vector<std::wstring>> rows;
    bool truncated = false;
};
struct OfficeSlide { uint32_t number = 0; std::wstring title; };
struct OfficePreview {
    OfficeKind kind = OfficeKind::Unknown;
    std::wstring noticeCode, markdown;
    std::vector<OfficeSheet> sheets;
    std::vector<OfficeSlide> slides;
    bool truncated = false;
};
OfficePreview readOfficePreview(const std::wstring& path, CancelToken cancel = nullptr);

enum class HostRequestStatus { Accepted, Preparing, Cancelled, InvalidPath, InvalidRequest, Limit, Unavailable };
enum class HostContent { Text, Notebook, Image, Media, Overview, Sqlite, Notice };
enum class HostMarker { Presented, Ready, Closed, Open, Locate, Failed, Blocked };
struct HostAsset {
    // Validated staged *basename*, never an original path.
    std::wstring basename;
    uint32_t width = 0, height = 0, imageWidth = 0, imageHeight = 0;
    uint32_t page = 0, pageCount = 0;
    uint64_t durationMs = 0;
    bool video = false, poster = false;
};
struct HostOverviewEntry {
    std::wstring name;
    uint64_t size = 0, packed = 0;
    int64_t modified = 0;
    bool directory = false, encrypted = false;
};
struct HostOverview {
    std::wstring kind;
    uint64_t files = 0, folders = 0, total = 0, bytes = 0, packedBytes = 0, skipped = 0;
    std::optional<double> compression;
    bool truncated = false, timedOut = false, listLimited = false;
    std::vector<HostOverviewEntry> entries;
};
struct HostSessionParts {
    std::wstring kind;
    uint64_t generation = 0;
};
struct HostProtocolRequest {
    HostRequestStatus status = HostRequestStatus::InvalidRequest;
    HostContent content = HostContent::Text;
    std::wstring requestPath, session, name, extension, body, encoding, readOnlyReason;
    uint64_t size = 0;
    bool openable = false, zh = false, truncated = false, officeMarkdown = false;
    bool editable = false, manualSave = false, reloadable = false, sourceChanges = false;
    std::optional<bool> locatable; // Omission retains the legacy Locate-to-Open behavior.
    bool navigatePrevious = false, navigateNext = false, pdfText = false, pdfTextPage = false;
    std::wstring childWindow, noticeKind, noticeCode, noticeDetail;
    HostAsset asset;
    std::optional<NotebookPreview> notebook;
    std::optional<HostOverview> overview;
    std::optional<SqlitePreview> sqlite;
    std::optional<HostSessionParts> sessionParts;
};
// Empty root uses the public per-user request directory. Override only with a trusted local root.
HostRequestStatus probeHostManifest(const std::wstring& path);
HostProtocolRequest readHostProtocolRequest(const std::wstring& path, const std::wstring& trustedRoot = {});
bool writeHostProtocolMarker(const std::wstring& path, HostMarker marker, const std::wstring& trustedRoot = {});

namespace phase3_detail {
// Shared bounded UTF-8 JSON and local input support for the Phase 3 readers.
enum class InputStatus { Ok, Unavailable, Limit, Invalid };
struct Input {
    InputStatus status = InputStatus::Unavailable;
    std::string bytes;
};
Input readLocalInput(const std::wstring& path, size_t maxBytes, bool prefix = false);
std::optional<std::wstring> decodeUtf8(std::string_view bytes);
size_t utf8Size(std::wstring_view text);
std::wstring clipText(std::wstring_view text, size_t units);

struct Json {
    enum class Kind { Null, Boolean, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    std::wstring text; // Decoded string or exact JSON number spelling.
    std::vector<Json> items;
    std::vector<std::wstring> keys; // Parallel to items for objects, sorted at parse time.
    Json* get(std::wstring_view key);
    const Json* get(std::wstring_view key) const;
    std::optional<uint64_t> uintValue() const;
    std::optional<int64_t> intValue() const;
};
using CellVisitor = std::function<void(const Json&)>;
InputStatus parseJson(std::string_view utf8, Json& out, const CellVisitor& visit = {}, CancelToken cancel = nullptr);
} // namespace phase3_detail
} // namespace fp
