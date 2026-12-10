#include "Phase3Models.h"

#include <algorithm>

namespace fp {
namespace {
using namespace phase3_detail;
using Kind = Json::Kind;
constexpr size_t maxBytes = 4 * 1024 * 1024;
constexpr uint64_t safeInteger = 9007199254740991ULL;

std::wstring_view text(const Json* node) {
    return node && node->kind == Kind::String ? std::wstring_view(node->text) : std::wstring_view{};
}

class NotebookReader {
public:
    explicit NotebookReader(NotebookPreview& model) : book_(model) {}
    std::wstring collect(const Json* field, size_t limit = 8192) {
        if (!field || (field->kind != Kind::String && field->kind != Kind::Array)) return {};
        if (field->kind == Kind::Array &&
            std::any_of(field->items.begin(), field->items.end(), [](const auto& v) { return v.kind != Kind::String; }))
            return {};
        limit = std::min(limit, remainingText_);
        size_t lines = 1;
        bool prevCr = false, clipped = false;
        std::wstring out;
        auto consume = [&](std::wstring_view part) {
            for (const auto ch : part) {
                if (ch == L'\r') ++lines;
                else if (ch == L'\n' && !prevCr) ++lines;
                prevCr = ch == L'\r';
                if (lines > 128 || out.size() == limit) { clipped = true; break; }
                // Saved stream text is inert, including escape/control sequences.
                out += ch;
            }
        };
        if (field->kind == Kind::String) consume(field->text);
        else for (const auto& part : field->items) {
            consume(part.text);
            if (clipped) break;
        }
        if (clipped) {
            book_.truncated = true;
            if (limit) {
                if (out.size() == limit) out.pop_back();
                if (!out.empty() && out.back() >= 0xd800 && out.back() <= 0xdbff) out.pop_back();
                out += L'\u2026';
            }
        }
        remainingText_ -= out.size();
        return out;
    }
    std::optional<NotebookOutput> output(const Json& item) {
        const auto type = text(item.get(L"output_type"));
        if (type == L"stream") {
            const auto name = text(item.get(L"name"));
            if (name != L"stdout" && name != L"stderr") return {};
            return NotebookOutput{name == L"stderr" ? NotebookOutputKind::Stderr : NotebookOutputKind::Stdout,
                collect(item.get(L"text"))};
        }
        if (type == L"error") {
            auto name = collect(item.get(L"ename"), 128);
            auto value = collect(item.get(L"evalue"), 1024);
            if (!value.empty()) {
                if (!name.empty() && remainingText_ >= 2) { name += L": "; remainingText_ -= 2; }
                name += value;
            }
            return NotebookOutput{NotebookOutputKind::Error, std::move(name)};
        }
        if (type == L"execute_result" || type == L"display_data") {
            const auto* data = item.get(L"data");
            const auto* plain = data ? data->get(L"text/plain") : nullptr;
            if (plain) return NotebookOutput{NotebookOutputKind::Text, collect(plain)};
        }
        // Do not decode images, HTML, JavaScript, widget state, or tracebacks.
        return {};
    }
private:
    NotebookPreview& book_;
    size_t remainingText_ = 128 * 1024;
};

NotebookPreview notice(const wchar_t* code) {
    NotebookPreview out;
    out.noticeCode = code;
    return out;
}
} // namespace

NotebookPreview parseNotebook(std::string_view utf8) {
    if (utf8.size() > maxBytes) return notice(L"notebook-limit");
    Json root;
    const auto status = parseJson(utf8, root);
    if (status == InputStatus::Limit) return notice(L"notebook-limit");
    const auto* version = root.get(L"nbformat");
    const auto* cells = root.get(L"cells");
    if (status != InputStatus::Ok || !version || version->uintValue() != 4 ||
        !cells || cells->kind != Kind::Array) return notice(L"invalid-notebook");
    NotebookPreview book;
    if (const auto* metadata = root.get(L"metadata")) {
        auto language = std::wstring_view{};
        if (const auto* info = metadata->get(L"language_info")) language = text(info->get(L"name"));
        if (language.empty()) if (const auto* kernel = metadata->get(L"kernelspec")) language = text(kernel->get(L"language"));
        book.language = clipText(language, 48);
        std::erase_if(book.language, [](const auto c) {
            return c < 0x20 || (c >= 0x7f && c <= 0x9f) || (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069);
        });
    }
    book.totalCells = cells->items.size();
    const auto cellsToRead = std::min<size_t>(200, book.totalCells);
    book.truncated = book.totalCells > cellsToRead;
    NotebookReader reader(book);
    size_t remainingOutputs = 192;
    for (size_t i = 0; i < cellsToRead; ++i) {
        const auto& cell = cells->items[i];
        const auto type = text(cell.get(L"cell_type"));
        if (type != L"markdown" && type != L"code") { book.skipped = true; continue; }
        auto& next = book.cells.emplace_back();
        next.kind = type == L"code" ? NotebookCellKind::Code : NotebookCellKind::Markdown;
        next.source = reader.collect(cell.get(L"source"));
        if (next.kind == NotebookCellKind::Markdown) continue;
        if (const auto* count = cell.get(L"execution_count")) {
            if (const auto n = count->uintValue(); n && *n <= safeInteger) next.executionCount = n;
        }
        const auto* outputs = cell.get(L"outputs");
        if (!outputs || outputs->kind != Kind::Array) continue;
        const auto n = std::min({outputs->items.size(), size_t{16}, remainingOutputs});
        remainingOutputs -= n;
        book.truncated |= n < outputs->items.size();
        for (size_t j = 0; j < n; ++j) {
            if (auto item = reader.output(outputs->items[j])) next.outputs.push_back(std::move(*item));
            else book.skipped = true;
        }
    }
    return book;
}

NotebookPreview readNotebook(const std::wstring& path) {
    const auto data = readLocalInput(path, maxBytes);
    if (data.status == InputStatus::Limit) return notice(L"notebook-limit");
    if (data.status != InputStatus::Ok) return notice(L"file-unavailable");
    return parseNotebook(data.bytes);
}
} // namespace fp
