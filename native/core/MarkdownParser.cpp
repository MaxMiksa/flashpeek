#include "MarkdownParser.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace fp {
namespace {
using View = std::wstring_view;
constexpr size_t maxColumns = 64;
constexpr size_t maxTableCells = 32000; // Per document, including header cells.
constexpr size_t richSourceLimit = 64 * 1024;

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

bool asciiLetter(wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'); }
bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool white(wchar_t c) { return space(c) || c == L'\n' || c == L'\r'; }
bool idChar(wchar_t c) { return asciiLetter(c) || digit(c) || c == L'_' || c >= 0x80; }

bool asciiEqual(View a, View b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const auto c = a[i];
        if ((c >= L'A' && c <= L'Z' ? c + (L'a' - L'A') : c) != b[i]) return false;
    }
    return true;
}

bool htmlSpace(wchar_t c) { return white(c) || c == L'\f'; }
bool displaySpace(wchar_t c) { return htmlSpace(c) || c == L'\u00a0'; }

// A fixed allowlist for common README markup, not a general HTML parser. No
// URLs, attributes, or executable content are handed to a browser or loader.
enum class HtmlKind { None, Container, Wrapper, Strong, Code, Break, Image, Source };
struct HtmlTag {
    HtmlKind kind = HtmlKind::None;
    size_t length = 0;
    bool closing = false, selfClosing = false;
    View alt, src, classes;
};

HtmlTag htmlTag(View text) {
    text = text.substr(0, 4096); // Bound work on malformed tags and attribute values.
    if (text.size() < 3 || text.front() != L'<') return {};
    HtmlTag tag;
    tag.closing = text[1] == L'/';
    const size_t start = tag.closing ? 2 : 1;
    size_t i = start;
    while (i < text.size() && asciiLetter(text[i])) ++i;
    const auto name = text.substr(start, i - start);
    if (asciiEqual(name, L"p") || asciiEqual(name, L"details") || asciiEqual(name, L"summary") ||
        asciiEqual(name, L"picture")) tag.kind = HtmlKind::Container;
    else if (asciiEqual(name, L"a") || asciiEqual(name, L"sub")) tag.kind = HtmlKind::Wrapper;
    else if (asciiEqual(name, L"strong")) tag.kind = HtmlKind::Strong;
    else if (asciiEqual(name, L"code")) tag.kind = HtmlKind::Code;
    else if (asciiEqual(name, L"br")) tag.kind = HtmlKind::Break;
    else if (asciiEqual(name, L"img")) tag.kind = HtmlKind::Image;
    else if (asciiEqual(name, L"source")) tag.kind = HtmlKind::Source;
    else return {};
    const auto attrChar = [](wchar_t c) { return asciiLetter(c) || digit(c) || c == L'-' || c == L'_' || c == L':'; };
    while (i < text.size()) {
        if (text[i] == L'>') { tag.length = i + 1; return tag; }
        if (!tag.closing && text.substr(i).starts_with(L"/>")) {
            tag.length = i + 2;
            tag.selfClosing = true;
            return tag;
        }
        if (!htmlSpace(text[i])) return {};
        do { ++i; } while (i < text.size() && htmlSpace(text[i]));
        if (i == text.size()) return {};
        if (text[i] == L'>' || (!tag.closing && text.substr(i).starts_with(L"/>"))) continue;
        if (tag.closing) return {};
        const size_t keyStart = i;
        while (i < text.size() && attrChar(text[i])) ++i;
        if (i == keyStart) return {};
        const auto key = text.substr(keyStart, i - keyStart);
        size_t equals = i;
        while (equals < text.size() && htmlSpace(text[equals])) ++equals;
        if (equals == text.size() || text[equals] != L'=') continue; // Boolean attribute.
        i = equals + 1;
        while (i < text.size() && htmlSpace(text[i])) ++i;
        if (i == text.size()) return {};
        View value;
        if (text[i] == L'\'' || text[i] == L'"') {
            const auto end = text.find(text[i], i + 1);
            if (end == text.npos) return {};
            value = text.substr(i + 1, end - i - 1);
            i = end + 1;
        } else {
            const auto valueStart = i;
            while (i < text.size() && !htmlSpace(text[i]) && text[i] != L'>' &&
                !text.substr(i).starts_with(L"/>")) {
                if (text[i] == L'<' || text[i] == L'\'' || text[i] == L'"' || text[i] == L'`') return {};
                ++i;
            }
            if (i == valueStart) return {};
            value = text.substr(valueStart, i - valueStart);
        }
        if (tag.kind == HtmlKind::Image) {
            if (asciiEqual(key, L"alt") && tag.alt.empty()) tag.alt = value;
            else if (asciiEqual(key, L"src") && tag.src.empty()) tag.src = value;
            else if (asciiEqual(key, L"class") && tag.classes.empty()) tag.classes = value;
        }
    }
    return {};
}

constexpr std::pair<View, wchar_t> htmlEntities[] = {
    {L"&nbsp;", L'\u00a0'}, {L"&amp;", L'&'}, {L"&mdash;", L'\u2014'}, {L"&ndash;", L'\u2013'},
    {L"&lt;", L'<'}, {L"&gt;", L'>'}, {L"&quot;", L'"'}, {L"&apos;", L'\''}, {L"&#39;", L'\''},
};

std::pair<size_t, wchar_t> htmlEntity(View text) {
    for (const auto& [name, value] : htmlEntities) if (text.starts_with(name)) return {name.size(), value};
    return {};
}

std::wstring decodeHtmlText(View text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        if (text[i] == L'&') {
            const auto [length, value] = htmlEntity(text.substr(i));
            if (length) { out += value; i += length; continue; }
        }
        out += text[i++];
    }
    return out;
}

bool isBadge(const HtmlTag& tag) {
    if (trim(tag.alt).empty()) return false;
    // An explicit badge class also allows local and self-contained badges.
    auto classes = trim(tag.classes);
    while (!classes.empty()) {
        const auto n = classes.find_first_of(L" \t\r\n\f");
        if (asciiEqual(classes.substr(0, n), L"badge")) return true;
        if (n == classes.npos) break;
        classes.remove_prefix(n + 1);
    }
    auto src = trim(tag.src);
    const auto colon = src.find(L':');
    if (src.starts_with(L"//") || colon != src.npos) {
        if (src.starts_with(L"//")) src.remove_prefix(2);
        else if ((asciiEqual(src.substr(0, colon), L"https") || asciiEqual(src.substr(0, colon), L"http")) &&
                 src.substr(colon + 1).starts_with(L"//")) src.remove_prefix(colon + 3);
        else return false;
        const auto host = src.substr(0, src.find_first_of(L"/?#"));
        return asciiEqual(host, L"img.shields.io") || asciiEqual(host, L"shields.io");
    }
    // Local badge assets commonly live under badges/ or are named foo-badge.svg.
    src = src.substr(0, src.find_first_of(L"?#"));
    while (!src.empty()) {
        const auto n = src.find_first_of(L"/._-");
        const auto part = src.substr(0, n);
        if (asciiEqual(part, L"badge") || asciiEqual(part, L"badges")) return true;
        if (n == src.npos) break;
        src.remove_prefix(n + 1);
    }
    return false;
}

size_t markdownCodeEnd(View text, size_t start, size_t count) {
    for (size_t i = text.find(L'`', start + count); i != text.npos; i = text.find(L'`', i)) {
        const auto length = run(text.substr(i), L'`');
        i += length;
        if (length == count) return i;
    }
    return text.npos;
}

std::wstring inlineCodeMarkup(View source) {
    const auto code = decodeHtmlText(source);
    if (code.empty()) return {};
    size_t longest = 0;
    std::array<bool, 9> used{};
    for (size_t i = code.find(L'`'); i != code.npos; i = code.find(L'`', i)) {
        const auto count = run(View(code).substr(i), L'`');
        if (count < used.size()) used[count] = true;
        longest = std::max(longest, count);
        i += count;
    }
    const auto next = std::find(used.begin() + 1, used.end(), false);
    const auto delimiter = next == used.end() ? longest + 1 : static_cast<size_t>(next - used.begin());
    const bool pad = code.starts_with(L'`') || code.ends_with(L'`');
    std::wstring marked(delimiter, L'`');
    if (pad) marked += L' ';
    marked += code;
    if (pad) marked += L' ';
    marked.append(delimiter, L'`');
    return marked;
}

// Lower known HTML into the existing renderer's inline Markdown dialect. Scan
// the original text only: decoded entities and badge labels cannot become HTML.
void normalizeInlineHtml(std::wstring& text) {
    if (text.find_first_of(L"<&") == text.npos) return;
    const View input(text);
    std::wstring out;
    out.reserve(input.size());
    size_t strongDepth = 0, strongStart = input.npos;
    bool boundary = false, noCommentEnd = false, noCodeEnd = false;
    const auto closeStrong = [&] {
        if (strongStart == input.npos) return;
        auto end = out.size();
        while (end > strongStart && displaySpace(out[end - 1])) --end;
        out.insert(end, L"**");
        strongStart = input.npos;
    };
    const auto lineBreak = [&](bool explicitBreak) {
        closeStrong();
        while (!out.empty() && htmlSpace(out.back()) && out.back() != L'\n') out.pop_back();
        if (explicitBreak || (!out.empty() && !out.ends_with(L'\n'))) out += L'\n';
        boundary = false;
    };
    const auto append = [&](View part, bool literal = false) {
        if (boundary || out.empty() || out.ends_with(L'\n'))
            while (!part.empty() && htmlSpace(part.front())) part.remove_prefix(1);
        if (part.empty()) return;
        if (boundary) lineBreak(false);
        if (literal) closeStrong();
        else if (strongDepth && strongStart == input.npos) {
            size_t start = 0;
            while (start < part.size() && displaySpace(part[start])) ++start;
            out.append(part.substr(0, start));
            part.remove_prefix(start);
            if (!part.empty()) {
                out += L"**";
                strongStart = out.size();
            }
        }
        out.append(part);
    };
    for (size_t i = 0; i < input.size();) {
        const auto tail = input.substr(i);
        if (tail.front() == L'\\' && tail.size() > 1 && (tail[1] == L'<' || tail[1] == L'&')) {
            append(tail.substr(1, 1));
            i += 2;
            continue;
        }
        if (tail.front() == L'\\' && tail.size() > 1 && (tail[1] == L'`' || tail[1] == L'\\')) {
            append(tail.substr(0, 2));
            i += 2;
            continue;
        }
        if (tail.front() == L'`') {
            const auto length = run(tail, L'`');
            const auto end = markdownCodeEnd(input, i, length);
            if (end != input.npos) { append(input.substr(i, end - i), true); i = end; }
            else { append(tail.substr(0, length)); i += length; }
            continue;
        }
        if (tail.front() == L'<') {
            if (!noCommentEnd && tail.starts_with(L"<!--")) {
                const auto end = input.find(L"-->", i + 4);
                if (end != input.npos) { i = end + 3; continue; }
                noCommentEnd = true;
            }
            const auto tag = htmlTag(tail);
            if (tag.length) {
                i += tag.length;
                switch (tag.kind) {
                case HtmlKind::Container:
                    boundary = true;
                    break;
                case HtmlKind::Strong:
                    if (tag.closing) {
                        if (strongDepth && !--strongDepth) closeStrong();
                    } else if (!tag.selfClosing) ++strongDepth;
                    break;
                case HtmlKind::Break:
                    if (!tag.closing) lineBreak(true);
                    break;
                case HtmlKind::Image:
                    if (!tag.closing && isBadge(tag)) {
                        const auto label = decodeHtmlText(trim(tag.alt));
                        if (!std::all_of(label.begin(), label.end(), displaySpace)) {
                            if (out.ends_with(L"](badge)")) append(L" ");
                            std::wstring badge = L"![";
                            for (const auto c : label) {
                                if (c == L'[' || c == L']' || c == L'\\') badge += L'\\';
                                badge += htmlSpace(c) ? L' ' : c;
                            }
                            badge += L"](badge)";
                            append(badge, true);
                        }
                    }
                    break;
                case HtmlKind::Code:
                    if (!tag.closing && !tag.selfClosing && !noCodeEnd) {
                        for (auto end = input.find(L"</", i);; end = input.find(L"</", end + 2)) {
                            if (end == input.npos) { noCodeEnd = true; break; }
                            const auto closing = htmlTag(input.substr(end));
                            if (closing.kind != HtmlKind::Code) continue;
                            const auto marked = inlineCodeMarkup(input.substr(i, end - i));
                            if (!marked.empty()) {
                                if (out.ends_with(L'`')) append(L" ");
                                append(marked, true);
                            }
                            i = end + closing.length;
                            break;
                        }
                    }
                    break;
                default:
                    break;
                }
                continue;
            }
        } else if (tail.front() == L'&') {
            const auto [length, value] = htmlEntity(tail);
            if (length) { append(View(&value, 1)); i += length; continue; }
        } else if (tail.front() == L'\n') {
            lineBreak(true);
            ++i;
            continue;
        }
        append(tail.substr(0, 1));
        ++i;
    }
    closeStrong();
    while (boundary && !out.empty() && htmlSpace(out.back()) && out.back() != L'\n') out.pop_back();
    text.swap(out);
}

void inlineMath(std::wstring& text) {
    if (text.find(L'$') == text.npos) return;
    size_t open = text.npos, copied = 0, code = 0;
    std::wstring result;
    for (size_t i = 0; i < text.size();) {
        const auto c = text[i];
        if (!code && c == L'\\' && i + 1 < text.size()) { i += 2; continue; }
        if (c == L'\x60') {
            const auto n = run(View(text).substr(i), c);
            if (code == n) code = 0;
            else if (!code) code = n;
            open = text.npos;
            i += n;
            continue;
        }
        if (white(c) && c != L' ' && c != L'\t') open = text.npos;
        if (code || c != L'$') { ++i; continue; }
        const auto n = run(View(text).substr(i), c);
        if (n != 1) { open = text.npos; i += n; continue; }
        const bool closes = i && !white(text[i - 1]) && (i + 1 == text.size() || !digit(text[i + 1]));
        const bool opens = i + 1 < text.size() && !white(text[i + 1]) &&
            (!i || !digit(text[i - 1]));
        if (open != text.npos && closes && i - open > 1 && i - open <= 4096) {
            const auto formula = View(text).substr(open + 1, i - open - 1);
            // Be conservative with dollar amounts. A number may start math, but
            // it needs either a single numeric token or some mathematical syntax.
            const bool wordsAfterNumber = digit(formula.front()) && formula.find_first_of(L" \t") != View::npos &&
                formula.find_first_of(L"+-*/=^_\\<>") == View::npos;
            if (!wordsAfterNumber) {
                result.append(View(text).substr(copied, open - copied));
                result += prettifyMarkdownMath(formula);
                copied = i + 1;
                open = text.npos;
                ++i;
                continue;
            }
        }
        open = opens ? i : text.npos;
        ++i;
    }
    if (copied) {
        result.append(View(text).substr(copied));
        text.swap(result);
    }
}

struct DiagramBuilder {
    MermaidDiagram out;
    std::unordered_map<std::wstring, uint32_t> index;
    std::optional<uint32_t> node(View id, View label = {}, View value = {}) {
        if (id.empty() || id.size() > 96 || label.size() > 256 || value.size() > 32) return std::nullopt;
        const auto found = index.find(std::wstring(id));
        if (found != index.end()) {
            if (!label.empty()) out.nodes[found->second].label = label;
            return found->second;
        }
        if (out.nodes.size() == 128) return std::nullopt;
        const auto i = static_cast<uint32_t>(out.nodes.size());
        index.emplace(id, i);
        out.nodes.push_back({std::wstring(id), std::wstring(label.empty() ? id : label), std::wstring(value)});
        return i;
    }
    bool edge(uint32_t from, uint32_t to, View connector, View label) {
        if (out.edges.size() == 256 || connector.size() > 16 || label.size() > 256) return false;
        out.edges.push_back({from, to, std::wstring(label), std::wstring(connector)});
        return true;
    }
};
View withoutQuotes(View text) {
    text = trim(text);
    if (text.size() >= 2 && text.front() == L'"' && text.back() == L'"') return text.substr(1, text.size() - 2);
    return text;
}
View takeId(View& line, bool state = false) {
    line = ltrim(line);
    size_t n = 0;
    if (state && line.starts_with(L"[*]")) n = 3;
    else while (n < line.size() && idChar(line[n])) ++n;
    const auto id = line.substr(0, n);
    line = ltrim(line.substr(n));
    return id;
}
std::optional<uint32_t> flowNode(DiagramBuilder& builder, View& line, bool state = false) {
    const auto id = takeId(line, state);
    View label;
    if (id.empty()) return std::nullopt;
    if (!state && !line.empty() && (line.front() == L'[' || line.front() == L'(' || line.front() == L'{')) {
        const auto open = line.front(), close = open == L'[' ? L']' : open == L'(' ? L')' : L'}';
        const auto count = std::min<size_t>(2, run(line, open));
        size_t at = count;
        bool quoted = false;
        for (; at < line.size(); ++at) {
            if (line[at] == L'"') quoted = !quoted;
            if (!quoted && line[at] == close) break;
        }
        if (at == line.size() || run(line.substr(at), close) < count) return std::nullopt;
        label = withoutQuotes(line.substr(count, at - count));
        line = ltrim(line.substr(at + count));
    }
    return builder.node(id, label);
}
View startsOperator(View s, std::initializer_list<View> tokens) {
    for (const auto token : tokens) if (s.starts_with(token)) return token;
    return {};
}
bool flowLine(DiagramBuilder& builder, View line, bool state = false) {
    if (line.ends_with(L';')) line = rtrim(line.substr(0, line.size() - 1));
    if (state && line.starts_with(L"state ")) line = ltrim(line.substr(6));
    auto left = flowNode(builder, line, state);
    if (!left) return false;
    while (!line.empty()) {
        auto connector = startsOperator(line, {L"<-->", L"-.->", L"==>", L"-->", L"---", L"--x", L"--o"});
        View label;
        if (!state && connector.empty() && line.starts_with(L"-- ")) {
            const auto arrow = line.find(L"-->", 3);
            if (arrow == line.npos) return false;
            label = withoutQuotes(line.substr(3, arrow - 3));
            connector = L"-->";
            line.remove_prefix(arrow);
        }
        if (connector.empty()) return false;
        line = ltrim(line.substr(connector.size()));
        if (line.starts_with(L'|')) {
            const auto end = line.find(L'|', 1);
            if (end == line.npos) return false;
            label = withoutQuotes(line.substr(1, end - 1));
            line = ltrim(line.substr(end + 1));
        }
        const auto right = flowNode(builder, line, state);
        if (!right) return false;
        if (state && line.starts_with(L':')) {
            label = trim(line.substr(1));
            line = {};
        }
        if (!builder.edge(*left, *right, connector, label)) return false;
        left = right;
    }
    return true;
}
bool flowStatements(DiagramBuilder& builder, View line, bool state = false) {
    size_t start = 0;
    unsigned shape = 0;
    bool quoted = false, pipeLabel = false, ok = true;
    for (size_t at = 0; at < line.size(); ++at) {
        const auto ch = line[at];
        if (ch == L'"') quoted = !quoted;
        if (quoted) continue;
        if (!shape && ch == L'|') pipeLabel = !pipeLabel;
        if (pipeLabel) continue;
        if (ch == L'[' || ch == L'{' || ch == L'(') ++shape;
        if (shape && (ch == L']' || ch == L'}' || ch == L')')) --shape;
        if (!shape && ch == L';') {
            const auto command = trim(line.substr(start, at - start));
            if (!command.empty()) ok = flowLine(builder, command, state) && ok;
            start = at + 1;
        }
    }
    const auto rest = trim(line.substr(start));
    return (rest.empty() || flowLine(builder, rest, state)) && ok;
}
bool sequenceLine(DiagramBuilder& builder, View line) {
    if (line.starts_with(L"participant ") || line.starts_with(L"actor ")) {
        line = ltrim(line.substr(line.find(L' ') + 1));
        const auto id = takeId(line);
        if (line.empty()) return builder.node(id).has_value();
        return line.starts_with(L"as ") && builder.node(id, withoutQuotes(line.substr(3))).has_value();
    }
    const auto from = takeId(line);
    const auto connector = startsOperator(line, {L"-->>", L"->>", L"-->", L"->", L"--x", L"-x", L"--)", L"-)"});
    if (from.empty() || connector.empty()) return false;
    line = ltrim(line.substr(connector.size()));
    if (line.starts_with(L'+') || line.starts_with(L'-')) line = line.substr(1);
    const auto to = takeId(line);
    if (to.empty() || !line.starts_with(L':')) return false;
    const auto a = builder.node(from), b = builder.node(to);
    return a && b && builder.edge(*a, *b, connector, trim(line.substr(1)));
}
bool relationLine(DiagramBuilder& builder, View line, bool entity) {
    const bool declaration = !entity && line.starts_with(L"class ");
    if (declaration) line = ltrim(line.substr(6));
    const auto from = takeId(line);
    if (from.empty()) return false;
    if (line.empty()) return builder.node(from).has_value();
    if (declaration) return false;
    View connector;
    if (entity) {
        const auto end = line.find_first_not_of(L"|o{}.-");
        connector = line.substr(0, end);
        if (connector.find(L"--") == connector.npos && connector.find(L"..") == connector.npos) return false;
    } else connector = startsOperator(line, {L"<|--", L"--|>", L"<|..", L"..|>", L"*--", L"o--", L"--*", L"--o",
        L"<--", L"-->", L"<..", L"..>", L"--", L".."});
    if (connector.empty()) return false;
    line = line.substr(connector.size());
    const auto to = takeId(line);
    if (to.empty() || (!line.empty() && !line.starts_with(L':'))) return false;
    const auto a = builder.node(from), b = builder.node(to);
    return a && b && builder.edge(*a, *b, connector, line.empty() ? View{} : withoutQuotes(line.substr(1)));
}
bool pieLine(DiagramBuilder& builder, View line) {
    if (line.starts_with(L"title ")) {
        line = trim(line.substr(6));
        if (line.size() > 256) return false;
        builder.out.title = line;
        return true;
    }
    if (!line.starts_with(L'"')) return false;
    const auto end = line.find(L'"', 1);
    if (end == line.npos || end <= 1) return false;
    const auto label = line.substr(1, end - 1);
    line = ltrim(line.substr(end + 1));
    if (!line.starts_with(L':')) return false;
    const auto value = trim(line.substr(1));
    if (value.empty() || !std::any_of(value.begin(), value.end(), digit)) return false;
    for (size_t i = 0, dots = 0; i < value.size(); ++i)
        if (!digit(value[i]) && (value[i] != L'.' || ++dots > 1)) return false;
    return builder.node(label, label, value).has_value();
}
} // namespace

std::wstring prettifyMarkdownMath(std::wstring_view formula) {
    struct Symbol { View name; wchar_t glyph; };
    constexpr auto commands = std::to_array<Symbol>({
        {L"alpha", L'α'}, {L"beta", L'β'}, {L"gamma", L'γ'}, {L"delta", L'δ'}, {L"theta", L'θ'},
        {L"lambda", L'λ'}, {L"mu", L'μ'}, {L"pi", L'π'}, {L"sigma", L'σ'}, {L"phi", L'φ'},
        {L"omega", L'ω'}, {L"Delta", L'Δ'}, {L"Gamma", L'Γ'}, {L"Omega", L'Ω'},
        {L"sum", L'∑'}, {L"prod", L'∏'}, {L"int", L'∫'}, {L"sqrt", L'√'}, {L"leq", L'≤'}, {L"le", L'≤'},
        {L"geq", L'≥'}, {L"ge", L'≥'}, {L"neq", L'≠'}, {L"ne", L'≠'}, {L"times", L'×'}, {L"cdot", L'·'},
        {L"pm", L'±'}, {L"infty", L'∞'}, {L"to", L'→'}, {L"rightarrow", L'→'}, {L"leftarrow", L'←'},
        {L"approx", L'≈'}, {L"partial", L'∂'}, {L"in", L'∈'}, {L"forall", L'∀'}, {L"exists", L'∃'}
    });
    constexpr View superIn = L"0123456789+-=()in", superOut = L"⁰¹²³⁴⁵⁶⁷⁸⁹⁺⁻⁼⁽⁾ⁱⁿ";
    constexpr View subIn = L"0123456789+-=()aehijklmnoprstuvx", subOut = L"₀₁₂₃₄₅₆₇₈₉₊₋₌₍₎ₐₑₕᵢⱼₖₗₘₙₒₚᵣₛₜᵤᵥₓ";
    static_assert(superIn.size() == superOut.size() && subIn.size() == subOut.size());
    std::wstring out;
    out.reserve(std::min(formula.size(), richSourceLimit));
    formula = formula.substr(0, richSourceLimit);
    for (size_t i = 0; i < formula.size();) {
        const auto c = formula[i++];
        if (c == L'\\' && i < formula.size()) {
            const auto start = i;
            while (i < formula.size() && asciiLetter(formula[i])) ++i;
            if (i == start) { out += c; out += formula[i++]; continue; }
            const auto name = formula.substr(start, i - start);
            const auto symbol = std::find_if(commands.begin(), commands.end(), [&](const auto& s) { return s.name == name; });
            if (symbol == commands.end()) out.append(formula.substr(start - 1, i - start + 1));
            else out += symbol->glyph;
            continue;
        }
        if ((c == L'^' || c == L'_') && i < formula.size()) {
            const auto lookup = c == L'^' ? superIn : subIn;
            const auto glyphs = c == L'^' ? superOut : subOut;
            auto script = formula.substr(i, 1);
            size_t consumed = 1;
            if (script == L"{") {
                const auto look = formula.substr(i + 1, 17);
                const auto end = look.find(L'}');
                if (end != look.npos) { script = look.substr(0, end); consumed = end + 2; }
            }
            if (!script.empty() && script.find_first_not_of(lookup) == script.npos) {
                for (const auto ch : script) out += glyphs[lookup.find(ch)];
                i += consumed;
                continue;
            }
        }
        out += c;
    }
    return out;
}

MermaidDiagram parseMermaidDiagram(std::wstring_view source) {
    DiagramBuilder builder;
    builder.out.partial = source.size() > richSourceLimit;
    source = source.substr(0, richSourceLimit);
    for (size_t n = 0; !source.empty(); ++n) {
        if (n == 1024) { builder.out.partial = true; break; }
        const auto end = source.find_first_of(L"\r\n");
        const auto line = trim(source.substr(0, end));
        if (end == source.npos) source = {};
        else source.remove_prefix(end + (source.substr(end).starts_with(L"\r\n") ? 2 : 1));
        if (line.empty() || line.starts_with(L"%%")) continue;
        auto& out = builder.out;
        if (out.kind == MermaidKind::Unknown) {
            const auto word = line.substr(0, line.find_first_of(L" \t;"));
            const auto tail = trim(line.substr(word.size()));
            if (word == L"flowchart" || word == L"graph") {
                out.kind = MermaidKind::Flowchart;
                const auto direction = tail.substr(0, tail.find_first_of(L" \t;"));
                if (direction == L"TD" || direction == L"TB" || direction == L"BT" ||
                    direction == L"LR" || direction == L"RL") out.direction = direction;
                else out.partial |= !direction.empty();
                const auto rest = trim(tail.substr(direction.size()));
                if (rest.starts_with(L';')) out.partial |= !flowStatements(builder, rest.substr(1));
                else if (!rest.empty()) out.partial = true;
            } else if (word == L"sequenceDiagram") out.kind = MermaidKind::Sequence;
            else if (word == L"stateDiagram" || word == L"stateDiagram-v2") out.kind = MermaidKind::State;
            else if (word == L"classDiagram") out.kind = MermaidKind::Class;
            else if (word == L"erDiagram") out.kind = MermaidKind::EntityRelationship;
            else if (word == L"pie") {
                out.kind = MermaidKind::Pie;
                if (tail.starts_with(L"title ")) out.partial |= !pieLine(builder, tail);
                else out.partial |= !tail.empty() && tail != L"showData";
            } else { out.partial = true; break; }
            continue;
        }
        bool ok = false;
        switch (out.kind) {
        case MermaidKind::Flowchart: ok = flowStatements(builder, line); break;
        case MermaidKind::Sequence: ok = sequenceLine(builder, line); break;
        case MermaidKind::State: ok = flowStatements(builder, line, true); break;
        case MermaidKind::Class: ok = relationLine(builder, line, false); break;
        case MermaidKind::EntityRelationship: ok = relationLine(builder, line, true); break;
        case MermaidKind::Pie: ok = pieLine(builder, line); break;
        case MermaidKind::Unknown: break;
        }
        out.partial |= !ok;
    }
    return std::move(builder.out);
}

MarkdownDocument parseMarkdownDocument(const std::wstring& body) {
    MarkdownDocument doc;
    size_t pos = !body.empty() && body.front() == L'\uFEFF' ? 1 : 0;
    size_t fenceSize = 0, fenceIndent = 0, tableBudget = maxTableCells;
    wchar_t fence = 0;
    bool join = false, paragraphHardBreak = false, paragraphBackslash = false, mathOpen = false;
    View singleParagraph;
    std::vector<size_t> listIndents;
    size_t listContentIndent = 0;
    bool tableActive = false;
    size_t tableWidth = 0;
    const auto appendRich = [&](std::wstring& target, View part, bool newline) {
        const auto take = std::min(part.size(), richSourceLimit - target.size());
        target.append(part.substr(0, take));
        if (newline && target.size() < richSourceLimit) target += L'\n';
        else if (newline) doc.truncated = true;
        doc.truncated |= take != part.size();
    };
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
                auto& block = doc.blocks.back();
                if (block.kind == MarkdownBlockKind::Mermaid) appendRich(block.text, raw.substr(remove), newline);
                else {
                    block.text.append(raw.substr(remove));
                    if (newline) block.text += L'\n';
                }
            }
            continue;
        }
        if (mathOpen) {
            auto& text = doc.blocks.back().text;
            if (line.ends_with(L"$$") && (line.size() == 2 ||
                (line[line.size() - 3] != L'$' && line[line.size() - 3] != L'\\'))) {
                appendRich(text, trim(line.substr(0, line.size() - 2)), false);
                while (!text.empty() && white(text.back())) text.pop_back();
                text = prettifyMarkdownMath(text);
                mathOpen = false;
            } else appendRich(text, line, newline);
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
            if (block.lang == L"mermaid") block.kind = MarkdownBlockKind::Mermaid;
        } else if (shallow && line.starts_with(L"$$") && run(line, L'$') == 2 &&
            (line.size() == 2 || (line.size() >= 5 && line.ends_with(L"$$") &&
                line[line.size() - 3] != L'$' && line[line.size() - 3] != L'\\') ||
                (line.size() >= 3 && line.find(L'$', 2) == line.npos))) {
            block.kind = MarkdownBlockKind::Math;
            if (line.size() >= 5 && line.ends_with(L"$$")) {
                auto formula = trim(line.substr(2, line.size() - 4));
                doc.truncated |= formula.size() > richSourceLimit;
                block.text = prettifyMarkdownMath(formula);
            } else {
                mathOpen = true;
                const auto formula = trim(line.substr(2));
                appendRich(block.text, formula, !formula.empty() && newline);
            }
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
        join = block.kind != MarkdownBlockKind::Math;
        doc.blocks.push_back(std::move(block));
    }
    if (mathOpen) {
        auto& block = doc.blocks.back();
        block.kind = MarkdownBlockKind::Paragraph;
        block.text.insert(0, L"$$\n"); // Retain unmatched input as prose.
    }
    size_t kept = 0, nextHeading = 0;
    for (size_t i = 0; i < doc.blocks.size(); ++i) {
        auto& block = doc.blocks[i];
        if (block.kind == MarkdownBlockKind::Mermaid) {
            block.mermaid = std::make_shared<const MermaidDiagram>(parseMermaidDiagram(block.text));
        } else if (block.kind == MarkdownBlockKind::Table) {
            const auto normalizeCell = [](std::wstring& text) { normalizeInlineHtml(text); inlineMath(text); };
            for (auto& cell : block.tableHeaders) normalizeCell(cell);
            for (auto& row : block.tableRows) for (auto& cell : row) normalizeCell(cell);
        } else if (block.kind != MarkdownBlockKind::Math && block.kind != MarkdownBlockKind::CodeBlock) {
            normalizeInlineHtml(block.text);
            if (block.kind == MarkdownBlockKind::Paragraph &&
                std::all_of(block.text.begin(), block.text.end(), displaySpace)) continue;
            inlineMath(block.text);
            if (block.kind == MarkdownBlockKind::Heading) {
                auto& heading = doc.outline[nextHeading++];
                heading.blockIndex = static_cast<int>(kept);
                heading.text = block.text;
            }
        }
        if (kept != i) doc.blocks[kept] = std::move(block);
        ++kept;
    }
    doc.blocks.resize(kept);
    return doc;
}

} // namespace fp
