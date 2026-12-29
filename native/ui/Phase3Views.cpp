#include "Phase3Views.h"
#include <algorithm>
#include <iterator>

namespace fp::ui {
bool isHostRequest(std::wstring_view path) noexcept {
    constexpr std::wstring_view ext = L".previewreq";
    return path.size() >= ext.size() &&
        CompareStringOrdinal(path.data() + path.size() - ext.size(), static_cast<int>(ext.size()),
            ext.data(), static_cast<int>(ext.size()), TRUE) == CSTR_EQUAL;
}

void setPhase3Notice(PreviewDocument& doc, std::wstring code) {
    doc.kind = PreviewKind::Status;
    doc.noticeKind = code.ends_with(L"-limit") || code == L"timeout" ? NoticeKind::Limit :
        code == L"unsupported" || code == L"office-legacy" ? NoticeKind::Unsupported : NoticeKind::Failed;
    doc.noticeCode = std::move(code);
}

MarkdownDocument notebookMarkdown(NotebookPreview book, bool zh) {
    MarkdownDocument result;
    result.truncated = book.truncated || book.skipped;
    auto heading = [&](int level, std::wstring label) {
        result.outline.push_back({level, static_cast<int>(result.blocks.size()), label});
        MarkdownBlock block{};
        block.kind = MarkdownBlockKind::Heading;
        block.level = level;
        block.text = std::move(label);
        result.blocks.push_back(std::move(block));
    };
    auto code = [&](std::wstring text, std::wstring label) {
        MarkdownBlock block{};
        block.kind = MarkdownBlockKind::CodeBlock;
        block.lang = std::move(label);
        block.text = std::move(text);
        result.blocks.push_back(std::move(block));
    };
    heading(1, (zh ? L"Jupyter 笔记本 · " : L"Jupyter Notebook · ") + std::to_wstring(book.totalCells) +
        (zh ? L" 个单元格" : L" cells"));
    size_t index = 0;
    for (auto& cell : book.cells) {
        auto title = (zh ? L"单元格 " : L"Cell ") + std::to_wstring(++index);
        if (cell.executionCount) title += L" · In [" + std::to_wstring(*cell.executionCount) + L"]";
        heading(2, std::move(title));
        if (cell.kind == NotebookCellKind::Markdown) {
            auto part = parseMarkdownDocument(cell.source);
            for (auto& block : part.blocks) if (block.kind == MarkdownBlockKind::Heading)
                block.level = std::clamp(block.level + 2, 3, 6);
            result.blocks.insert(result.blocks.end(), std::make_move_iterator(part.blocks.begin()),
                std::make_move_iterator(part.blocks.end()));
            result.truncated |= part.truncated;
        } else {
            code(std::move(cell.source), book.language);
            for (auto& output : cell.outputs) {
                const auto label = output.kind == NotebookOutputKind::Stdout ? L"stdout" :
                    output.kind == NotebookOutputKind::Stderr ? L"stderr" :
                    output.kind == NotebookOutputKind::Error ? (zh ? L"错误" : L"Error") : (zh ? L"输出" : L"Output");
                code(std::move(output.text), label);
            }
        }
    }
    return result;
}

GraphvizPreview stagedGraph(std::wstring_view body, bool truncated) {
    if (body.empty()) return parseGraphviz({}, truncated);
    const auto length = static_cast<int>(body.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, body.data(), length, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {GraphvizStatus::InvalidText, {}};
    std::string utf8(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, body.data(), length, utf8.data(), bytes, nullptr, nullptr);
    return parseGraphviz(utf8, truncated);
}

std::wstring graphSummary(const GraphvizPreview& graph, bool zh) {
    if (graph.status == GraphvizStatus::Limit) return zh ? L"Graphviz · 只读 · 源码节选" : L"Graphviz · Read-only · Source excerpt";
    if (graph.status != GraphvizStatus::Summary) return zh ? L"Graphviz · 只读 · 仅源码" : L"Graphviz · Read-only · Source only";
    return std::wstring(graph.directed ? (zh ? L"有向图" : L"Directed graph") : (zh ? L"无向图" : L"Undirected graph")) +
        L" · " + std::to_wstring(graph.nodes) + (zh ? L" 个节点 · " : L" nodes · ") +
        std::to_wstring(graph.edges) + (zh ? L" 条边 · 只读" : L" edges · Read-only");
}

PreviewDocument hostDocument(HostProtocolRequest& request) {
    PreviewDocument doc{};
    doc.displayName = std::move(request.name);
    doc.fileSize = request.size;
    doc.zh = request.zh;
    doc.openable = request.openable;
    doc.locatable = request.locatable.value_or(request.openable);
    doc.readOnly = true;
    doc.truncated = request.truncated;
    doc.extension = std::move(request.extension);
    auto suffix = doc.displayName;
    const auto dot = suffix.find_last_of(L'.');
    suffix = dot == suffix.npos ? L"" : suffix.substr(dot + 1);
    for (auto& c : suffix) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
    switch (request.content) {
    case HostContent::Text:
        doc.textBody = std::move(request.body);
        if (doc.textBody.find(L'\r') != doc.textBody.npos) {
            size_t written = 0;
            for (size_t i = 0; i < doc.textBody.size(); ++i) {
                const auto ch = doc.textBody[i];
                if (ch == L'\r' && i + 1 < doc.textBody.size() && doc.textBody[i + 1] == L'\n') continue;
                doc.textBody[written++] = ch == L'\r' ? L'\n' : ch;
            }
            doc.textBody.resize(written);
        }
        if (suffix == L"dot" || suffix == L"gv") doc.kind = PreviewKind::Graphviz;
        else if (request.officeMarkdown) doc.kind = PreviewKind::Office;
        else if (doc.extension == L"md" || doc.extension == L"markdown" || suffix == L"md" || suffix == L"markdown")
            doc.kind = PreviewKind::Markdown;
        else if (doc.extension == L"csv" || doc.extension == L"tsv" || suffix == L"csv" || suffix == L"tsv") {
            doc.kind = PreviewKind::Table;
            if (doc.extension != L"csv" && doc.extension != L"tsv") doc.extension = suffix;
        }
        else {
            doc.kind = PreviewKind::Text;
            doc.lineNumbers = !doc.extension.empty() && doc.extension != L"txt";
            if (doc.lineNumbers) tokenizeSyntax(doc.textBody, doc.extension, doc.syntaxSpans);
        }
        break;
    case HostContent::Notebook: doc.kind = PreviewKind::Notebook; break;
    case HostContent::Image: doc.kind = PreviewKind::Image; break;
    case HostContent::Media: doc.kind = request.asset.video ? PreviewKind::Video : PreviewKind::Audio; break;
    case HostContent::Overview: doc.kind = request.overview->kind == L"folder" ? PreviewKind::Folder : PreviewKind::Archive; break;
    case HostContent::Sqlite: doc.kind = PreviewKind::Sqlite; break;
    case HostContent::Notice:
        doc.kind = PreviewKind::Status;
        doc.noticeKind = request.noticeKind == L"limit" ? NoticeKind::Limit :
            request.noticeKind == L"failed" ? NoticeKind::Failed : NoticeKind::Unsupported;
        doc.noticeCode = std::move(request.noticeCode);
        doc.noticeDetail = std::move(request.noticeDetail);
        break;
    }
    return doc;
}

OverviewDocument hostOverview(HostOverview data) {
    OverviewDocument overview{std::move(data.kind), data.files, data.folders, data.bytes, data.packedBytes,
        data.truncated, data.timedOut, data.listLimited, {}};
    overview.entries.reserve(data.entries.size());
    for (auto& entry : data.entries) overview.entries.push_back({std::move(entry.name), entry.directory,
        entry.encrypted, entry.size, entry.packed, entry.modified});
    return overview;
}

bool StagedInput::open(const HostProtocolRequest& request, PreviewDocument& doc) {
    // Core has already authorized the canonical request and basename. Re-pin each
    // component and the asset itself before handing a textual path to a decoder.
    const auto session = request.requestPath.substr(0, request.requestPath.find_last_of(L'\\'));
    const bool image = request.content == HostContent::Image;
    const auto directory = image ? session.substr(0, session.find_last_of(L'\\')) : session;
    const auto path = directory + L'\\' + request.asset.basename;
    if (!path.starts_with(L"\\\\?\\") || path.size() < 8 || request.asset.basename.empty()) return false;
    const auto pin = [&](const std::wstring& name, bool folder, BY_HANDLE_FILE_INFORMATION& info) {
        const HANDLE handle = CreateFileW(name.c_str(), folder ? FILE_READ_ATTRIBUTES : GENERIC_READ,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL |
            (folder ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        std::unique_ptr<void, LocalInput::Close> guard(handle);
        constexpr DWORD bad = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
            FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
        if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle, &info) ||
            (info.dwFileAttributes & bad) || ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != folder)
            return false;
        pins.push_back(std::move(guard));
        return true;
    };
    BY_HANDLE_FILE_INFORMATION info{};
    for (size_t end = 7;;) {
        if (!pin(directory.substr(0, end), true, info)) return false;
        if (end == directory.size()) break;
        end = directory.find(L'\\', end == 7 ? end : end + 1);
        if (end == directory.npos) end = directory.size();
    }
    if (!pin(path, false, info) || info.nNumberOfLinks != 1) return false;
    const auto pair = [](DWORD hi, DWORD lo) { return (uint64_t{hi} << 32) | lo; };
    const uint64_t size = pair(info.nFileSizeHigh, info.nFileSizeLow);
    if (!size || (image ? size > 32 * 1024 * 1024 : size != request.size)) return false;
    doc.sourcePath = path.substr(4);
    doc.identity = {size, pair(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime),
        info.dwVolumeSerialNumber, pair(info.nFileIndexHigh, info.nFileIndexLow), true};
    return true;
}
} // namespace fp::ui
