#include "PreviewModel.h"

#include <algorithm>
#include <limits>
#include <string_view>
#include <utility>

namespace fp {
namespace {
using View = std::wstring_view;
constexpr size_t maxColumns = 64;
constexpr size_t maxTableCells = 32000; // Per document, including header cells.

bool space(wchar_t c) { return c == L' ' || c == L'\t'; }
View ltrim(View s) {
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    return s;
}
View rtrim(View s) {
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}
View trim(View s) { return rtrim(ltrim(s)); }

struct Indent { size_t chars; size_t columns; };
Indent indent(View s) {
    Indent value{};
    while (value.chars < s.size() && space(s[value.chars])) {
        value.columns += s[value.chars++] == L'\t' ? 4 - value.columns % 4 : 1;
    }
    return value;
}

size_t run(View s, wchar_t marker) {
    size_t n = 0;
    while (n < s.size() && s[n] == marker) ++n;
    return n;
}

bool rule(View s) {
    const auto marker = s.front();
    if (marker != L'-' && marker != L'*' && marker != L'_') return false;
    size_t n = 0;
    for (const auto c : s) {
        if (c == marker) ++n;
        else if (!space(c)) return false;
    }
    return n >= 3;
}

struct ListMarker { size_t length = 0; int number = 0; bool ordered = false; };
ListMarker listMarker(View s) {
    if (s.front() == L'-' || s.front() == L'+' || s.front() == L'*')
        return s.size() == 1 || space(s[1]) ? ListMarker{1, 0, false} : ListMarker{};
    int value = 0;
    size_t n = 0;
    while (n < s.size() && n < 9 && s[n] >= L'0' && s[n] <= L'9')
        value = value * 10 + (s[n++] - L'0');
    return n && n < s.size() && (s[n] == L'.' || s[n] == L')') &&
        (n + 1 == s.size() || space(s[n + 1])) ? ListMarker{n + 1, value, true} : ListMarker{};
}

// Split only on unescaped pipes. Omit the optional pipes at either edge.
// Count the whole row but keep at most the visible columns.
struct PipeRow {
    std::vector<View> cells;
    size_t count = 0;
    bool hasPipe = false;
    bool delimiter = true;
};
PipeRow pipeRow(View s) {
    PipeRow row;
    s = trim(s);
    auto add = [&](View cell) {
        cell = trim(cell);
        if (row.cells.size() < maxColumns) row.cells.push_back(cell);
        ++row.count;
        if (cell.starts_with(L':')) cell.remove_prefix(1);
        if (cell.ends_with(L':')) cell.remove_suffix(1);
        row.delimiter &= !cell.empty() && run(cell, L'-') == cell.size();
    };
    bool escaped = false;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'|' && !escaped) {
            row.hasPipe = true;
            if (i) add(s.substr(start, i - start));
            start = i + 1;
        }
        escaped = s[i] == L'\\' && !escaped;
    }
    if (start < s.size()) add(s.substr(start));
    return row;
}

std::vector<std::wstring> tableCells(const PipeRow& row, size_t width) {
    std::vector<std::wstring> cells(width);
    for (size_t i = 0; i < std::min(width, row.cells.size()); ++i) {
        const auto s = row.cells[i];
        for (size_t n = 0; n < s.size(); ++n) {
            if (s[n] == L'\\' && n + 1 < s.size()) {
                if (s[n + 1] == L'|') ++n;
                else if (s[n + 1] == L'\\') cells[i] += s[n++];
            }
            cells[i] += s[n];
        }
    }
    return cells;
}

void appendSoft(std::wstring& text, View part) {
    if (!text.empty() && !part.empty()) text += L' ';
    text.append(part);
}

// Hard breaks delimit paragraph lines, unlike the soft breaks we collapse.
bool hardBreak(View raw, View text) {
    if (raw.ends_with(L"  ")) return true;
    if (!raw.ends_with(L'\\')) return false;
    size_t slashes = 0;
    while (slashes < text.size() && text[text.size() - 1 - slashes] == L'\\') ++slashes;
    return slashes % 2 != 0;
}
} // namespace

MarkdownDocument parseMarkdownDocument(const std::wstring& body) {
    MarkdownDocument doc;
    size_t pos = !body.empty() && body.front() == L'\uFEFF' ? 1 : 0;
    size_t fenceSize = 0, fenceIndent = 0, tableBudget = maxTableCells;
    wchar_t fence = 0;
    bool join = false, paragraphHardBreak = false, paragraphBackslash = false;
    View singleParagraph;
    std::vector<size_t> listIndents;
    size_t listContentIndent = 0;
    bool tableActive = false;
    size_t tableWidth = 0;
    for (; pos < body.size();) {
        const auto start = pos;
        while (pos < body.size() && body[pos] != L'\r' && body[pos] != L'\n') ++pos;
        View raw(body.data() + start, pos - start);
        const bool newline = pos < body.size();
        if (newline && body[pos++] == L'\r' && pos < body.size() && body[pos] == L'\n') ++pos;
        const auto leading = indent(raw);
        const auto line = rtrim(raw.substr(leading.chars));
        const bool shallow = leading.columns <= 3;
        if (fenceSize) {
            const auto count = run(line, fence);
            if (shallow && count >= fenceSize && count == line.size()) {
                fenceSize = 0;
            } else {
                // Remove at most the opening fence's indentation.
                size_t remove = 0;
                while (remove < fenceIndent && remove < raw.size() && raw[remove] == L' ') ++remove;
                auto& code = doc.blocks.back().text;
                code.append(raw.substr(remove));
                if (newline) code += L'\n';
            }
            continue;
        }
        if (line.empty()) {
            join = tableActive = false;
            singleParagraph = {};
            continue;
        }

        MarkdownBlock block;
        const auto marker = line.front();
        const auto count = (marker == L'#' || marker == L'`' || marker == L'~') ? run(line, marker) : 0;
        auto after = line.substr(count);
        if (shallow && marker == L'#' && count <= 6 && (after.empty() || space(after.front()))) {
            const auto end = after.find_last_not_of(L'#');
            if (end == View::npos || (end + 1 < after.size() && space(after[end]))) after = after.substr(0, end + 1);
            block.kind = MarkdownBlockKind::Heading;
            block.level = static_cast<int>(count);
            block.text = trim(after);
            if (doc.blocks.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
                doc.truncated = true;
                break;
            }
            doc.outline.push_back({block.level, static_cast<int>(doc.blocks.size()), block.text});
        } else if (shallow && (marker == L'`' || marker == L'~') && count >= 3 &&
            (marker != L'`' || after.find(L'`') == View::npos)) {
            fence = marker;
            fenceSize = count;
            fenceIndent = leading.columns;
            block.kind = MarkdownBlockKind::CodeBlock;
            after = trim(after);
            block.lang = after.substr(0, after.find_first_of(L" \t"));
        } else if (shallow && marker == L'>') {
            block.kind = MarkdownBlockKind::BlockQuote;
            const auto contents = trim(line.substr(1));
            if (join && doc.blocks.back().kind == block.kind) {
                appendSoft(doc.blocks.back().text, contents);
                continue;
            }
            block.text = contents;
        } else {
            // Prefer a table separator over a thematic break when it can close a
            // one-line header (including a one-column header with an edge pipe).
            if (!singleParagraph.empty() && shallow && (marker == L'|' || marker == L':' || marker == L'-')) {
                const auto sep = pipeRow(line);
                if (sep.delimiter && sep.count) {
                    const auto header = pipeRow(singleParagraph);
                    if (header.count == sep.count && (sep.hasPipe || header.hasPipe)) {
                        auto& table = doc.blocks.back();
                        table.kind = MarkdownBlockKind::Table;
                        table.text.clear();
                        tableWidth = std::min(header.count, maxColumns);
                        doc.truncated |= header.count > maxColumns;
                        if (tableWidth <= tableBudget) {
                            table.tableHeaders = tableCells(header, tableWidth);
                            tableBudget -= tableWidth;
                        } else {
                            doc.truncated = true;
                        }
                        tableActive = true;
                        join = false;
                        singleParagraph = {};
                        continue;
                    }
                }
            }
            const bool thematic = shallow && rule(line);
            const auto list = listMarker(line);
            const bool continuingText = tableActive ||
                (join && doc.blocks.back().kind == MarkdownBlockKind::Paragraph);
            if (thematic) {
                block.kind = MarkdownBlockKind::ThematicBreak;
            } else if (list.length && (shallow || !listIndents.empty()) &&
                (!continuingText || ((!list.ordered || list.number == 1) && !ltrim(line.substr(list.length)).empty()))) {
                block.kind = MarkdownBlockKind::ListItem;
                while (!listIndents.empty() && leading.columns < listIndents.back()) listIndents.pop_back();
                if (listIndents.empty() || leading.columns > listIndents.back()) listIndents.push_back(leading.columns);
                block.level = static_cast<int>(std::min(listIndents.size() - 1,
                    static_cast<size_t>((std::numeric_limits<int>::max)())));
                block.ordered = list.ordered;
                block.listNumber = list.number;
                auto contents = ltrim(line.substr(list.length));
                listContentIndent = leading.columns + list.length + std::max<size_t>(1, line.size() - list.length - contents.size());
                if (contents.size() >= 3 && contents[0] == L'[' && contents[2] == L']' &&
                    (contents[1] == L' ' || contents[1] == L'x' || contents[1] == L'X') &&
                    (contents.size() == 3 || space(contents[3]))) {
                    block.isTask = true;
                    block.taskChecked = contents[1] != L' ';
                    contents = ltrim(contents.substr(3));
                }
                block.text = contents;
            } else {
                if (tableActive && shallow) {
                    const auto row = pipeRow(line);
                    auto& table = doc.blocks.back();
                    if (!table.tableHeaders.empty() && tableWidth <= tableBudget) {
                        table.tableRows.push_back(tableCells(row, tableWidth));
                        tableBudget -= tableWidth;
                    } else {
                        doc.truncated = true;
                    }
                    continue;
                }
                if (join) {
                    auto& prev = doc.blocks.back();
                    if (prev.kind == MarkdownBlockKind::Paragraph) {
                        if (paragraphHardBreak) {
                            if (paragraphBackslash) prev.text.pop_back();
                            prev.text += L'\n';
                            prev.text.append(line);
                        } else {
                            appendSoft(prev.text, line);
                        }
                        paragraphHardBreak = hardBreak(raw, line);
                        paragraphBackslash = raw.ends_with(L'\\');
                        singleParagraph = {};
                        continue;
                    }
                    if ((prev.kind == MarkdownBlockKind::BlockQuote && !prev.text.empty()) ||
                        (prev.kind == MarkdownBlockKind::ListItem && leading.columns >= listContentIndent)) {
                        appendSoft(prev.text, line);
                        continue;
                    }
                }
                block.text = line;
            }
        }
        if (block.kind != MarkdownBlockKind::ListItem) listIndents.clear();
        singleParagraph = block.kind == MarkdownBlockKind::Paragraph && shallow ? line : View{};
        paragraphHardBreak = block.kind == MarkdownBlockKind::Paragraph && hardBreak(raw, line);
        paragraphBackslash = raw.ends_with(L'\\');
        tableActive = false;
        join = true;
        doc.blocks.push_back(std::move(block));
    }
    return doc;
}

} // namespace fp
