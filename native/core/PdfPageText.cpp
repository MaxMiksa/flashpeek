#include "PdfPageText.h"
#include "Deflate.h"

#include <windows.h>
#include <algorithm>
#include <charconv>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace fp {
namespace {
using View = std::string_view;
using Bytes = std::span<const uint8_t>;
constexpr size_t maxPageCount = 20000, maxObjects = 50000, maxContentBytes = 4u * 1024 * 1024;

void check(bool ok, PdfTextStatus why = PdfTextStatus::Invalid) { if (!ok) throw why; }
bool white(char c) { return c == ' ' || c == '\r' || c == '\n' || c == '\t' || c == '\f' || !c; }
bool delim(char c) { return white(c) || View("()<>[]{}/%").find(c) != View::npos; }
int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
std::optional<uint32_t> natural(View s) {
    if (s.empty()) return std::nullopt;
    uint32_t n = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size() ? std::optional(n) : std::nullopt;
}

struct Budget {
    uint64_t deadline = GetTickCount64() + 1300;
    size_t tokens = 0;
    void use() {
        ++tokens;
        if ((tokens & 1023) == 0) check(tokens < 500000 && GetTickCount64() < deadline, PdfTextStatus::Limit);
    }
};
enum class Type { End, Word, Name, String, Hex, Array, ArrayEnd, Dict, DictEnd, Ref };
struct Token { Type kind = Type::End; View text{}; size_t start = 0, end = 0; };
struct Ref { uint32_t id = 0, generation = 0; };
struct Value { Token token; Ref ref; };

class Lex {
public:
    Lex(View input, Budget& budget) : input_(input), budget_(budget) {}
    Token next() {
        budget_.use();
        while (at < input_.size()) {
            if (white(input_[at])) ++at;
            else if (input_[at] == '%') {
                const auto end = input_.find_first_of("\r\n", at);
                at = end == input_.npos ? input_.size() : end;
            } else break;
        }
        if (at == input_.size()) return {Type::End, {}, at, at};
        const auto begin = at;
        const auto c = input_[at++];
        auto type = Type::Word;
        if (c == '(') {
            type = Type::String;
            unsigned depth = 1;
            while (at < input_.size() && depth) {
                const auto ch = input_[at++];
                if (ch == '\\' && at < input_.size()) ++at;
                else if (ch == '(') { ++depth; check(depth <= 16, PdfTextStatus::Limit); }
                else if (ch == ')') --depth;
                check(at - begin <= 128 * 1024, PdfTextStatus::Limit);
            }
            check(!depth);
        } else if (c == '<') {
            if (at < input_.size() && input_[at] == '<') { ++at; type = Type::Dict; }
            else {
                type = Type::Hex;
                const auto end = input_.find('>', at);
                check(end != input_.npos && end - at <= 128 * 1024, PdfTextStatus::Limit);
                at = end + 1;
            }
        } else if (c == '>') {
            check(at < input_.size() && input_[at++] == '>');
            type = Type::DictEnd;
        } else if (c == '[') type = Type::Array;
        else if (c == ']') type = Type::ArrayEnd;
        else {
            if (c == '/') type = Type::Name;
            else check(c != ')' && c != '{' && c != '}');
            while (at < input_.size() && !delim(input_[at])) ++at;
            check(at - begin <= 1024, PdfTextStatus::Limit);
        }
        return {type, input_.substr(begin, at - begin), begin, at};
    }
    Value value(Token token, unsigned depth = 0) {
        check(depth <= 24, PdfTextStatus::Limit);
        auto ref = Ref{};
        if (token.kind == Type::Dict || token.kind == Type::Array) {
            for (size_t count = 0;; ++count) {
                const auto t = next();
                if (t.kind == (token.kind == Type::Dict ? Type::DictEnd : Type::ArrayEnd)) break;
                check(count < maxPageCount, PdfTextStatus::Limit);
                if (token.kind == Type::Dict) {
                    check(t.kind == Type::Name);
                    value(next(), depth + 1);
                } else value(t, depth + 1);
            }
        } else if (token.kind == Type::Word) {
            if (const auto id = natural(token.text)) {
                const auto saved = at;
                const auto gen = next();
                if (const auto g = natural(gen.text); g && next().text == "R") {
                    ref = {*id, *g};
                    token.kind = Type::Ref;
                } else at = saved;
            }
        } else check(token.kind == Type::Name || token.kind == Type::String || token.kind == Type::Hex);
        token.end = at;
        return {token, ref};
    }
    size_t at = 0;
private:
    View input_;
    Budget& budget_;
};

std::string name(Token token) {
    check(token.kind == Type::Name && token.text.size() <= 128, PdfTextStatus::Unsupported);
    std::string out;
    const auto s = token.text.substr(1);
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '#') {
            check(i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0);
            out += static_cast<char>((hex(s[i + 1]) << 4) | hex(s[i + 2]));
            i += 2;
        } else out += s[i];
    }
    return out;
}
using Dictionary = std::unordered_map<std::string, Value>;
Dictionary dict(Lex& lex, Token open) {
    check(open.kind == Type::Dict);
    Dictionary values;
    for (auto token = lex.next(); token.kind != Type::DictEnd; token = lex.next()) {
        check(values.size() < 128, PdfTextStatus::Limit);
        const auto key = name(token);
        const auto [iterator, inserted] = values.emplace(key, lex.value(lex.next()));
        static_cast<void>(iterator);
        check(inserted);
    }
    return values;
}
const Value& get(const Dictionary& d, const char* key) {
    static constexpr Value absent{};
    const auto found = d.find(key);
    return found == d.end() ? absent : found->second;
}
uint32_t number(Token token) {
    const auto n = natural(token.text);
    check(token.kind == Type::Word && n.has_value());
    return *n;
}
Ref reference(const Value& value) {
    check(value.token.kind == Type::Ref && value.ref.id);
    return value.ref;
}

struct Object { View source; Lex lex; };
struct Location { uint32_t offset, generation; };
class Pdf {
public:
    explicit Pdf(View input) : data(input) {
        const auto footer = input.substr(input.size() > 65536 ? input.size() - 65536 : 0);
        const auto tail = footer.rfind("startxref");
        check(tail != footer.npos);
        Lex end(footer.substr(tail + 9), budget);
        const auto offset = number(end.next());
        check(offset < input.size());
        xref = offset;
        Lex cross(data.substr(xref), budget);
        check(cross.next().text == "xref", PdfTextStatus::Unsupported);
        size_t total = 0;
        for (auto token = cross.next(); token.text != "trailer"; token = cross.next()) {
            const auto first = number(token), count = number(cross.next());
            check(count <= maxObjects - total && uint64_t{first} + count <= UINT32_MAX, PdfTextStatus::Limit);
            total += count;
            for (uint32_t i = 0; i < count; ++i) {
                const auto pos = number(cross.next()), gen = number(cross.next());
                const auto flag = cross.next();
                if (flag.text == "n") {
                    check(pos < xref && gen <= 65535 && locations.emplace(first + i, Location{pos, gen}).second);
                } else check(flag.text == "f");
            }
        }
        const auto trailer = dict(cross, cross.next());
        check(get(trailer, "Encrypt").token.kind == Type::End && get(trailer, "Prev").token.kind == Type::End &&
            get(trailer, "XRefStm").token.kind == Type::End, PdfTextStatus::Unsupported);
        const auto catalog = dictionary(reference(get(trailer, "Root")));
        root = reference(get(catalog, "Pages"));
    }

    Object object(Ref ref) {
        const auto found = locations.find(ref.id);
        check(found != locations.end() && ref.generation == found->second.generation);
        const auto source = data.substr(found->second.offset, xref - found->second.offset);
        Lex lex(source, budget);
        check(number(lex.next()) == ref.id && number(lex.next()) == ref.generation && lex.next().text == "obj");
        return {source, lex};
    }
    Dictionary dictionary(Ref ref) {
        auto o = object(ref);
        return dict(o.lex, o.lex.next());
    }

    std::vector<Ref> array(Value value, View source, size_t limit) {
        if (value.token.kind == Type::Ref) return {reference(value)};
        check(value.token.kind == Type::Array);
        Lex elements(source.substr(value.token.start + 1, value.token.end - value.token.start - 1), budget);
        std::vector<Ref> refs;
        for (auto token = elements.next(); token.kind != Type::ArrayEnd; token = elements.next()) {
            check(refs.size() < limit, PdfTextStatus::Limit);
            refs.push_back(reference(elements.value(token)));
        }
        return refs;
    }

    std::optional<Ref> findPage(Ref ref, uint32_t& wanted, unsigned depth) {
        check(depth <= 32 && visited.size() < maxPageCount, PdfTextStatus::Limit);
        check(visited.insert(ref.id).second);
        auto o = object(ref);
        const auto d = dict(o.lex, o.lex.next());
        const auto type = name(get(d, "Type").token);
        if (type == "Page") {
            if (--wanted == 0) return ref;
            return std::nullopt;
        }
        check(type == "Pages");
        const auto count = number(get(d, "Count").token);
        check(count <= maxPageCount, PdfTextStatus::Limit);
        if (wanted > count) { wanted -= count; return std::nullopt; }
        const auto& kids = get(d, "Kids");
        check(kids.token.kind == Type::Array);
        for (const auto child : array(kids, o.source, maxPageCount))
            if (auto page = findPage(child, wanted, depth + 1)) return page;
        throw PdfTextStatus::Invalid; // The Pages node's Count didn't match its subtree.
    }

    View stream(Ref ref, size_t remaining, std::vector<uint8_t>& decoded) {
        auto o = object(ref);
        const auto d = dict(o.lex, o.lex.next());
        const auto len = get(d, "Length");
        uint32_t length = 0;
        if (len.token.kind == Type::Ref) {
            auto lengthObject = object(reference(len));
            length = number(lengthObject.lex.next());
            check(lengthObject.lex.next().text == "endobj");
        } else length = number(len.token);
        check(length <= maxContentBytes, PdfTextStatus::Limit);
        check(o.lex.next().text == "stream");
        auto at = o.lex.at;
        if (o.source.substr(at).starts_with("\r\n")) at += 2;
        else {
            check(at < o.source.size() && (o.source[at] == '\r' || o.source[at] == '\n'));
            ++at;
        }
        check(length <= o.source.size() - at);
        const auto content = o.source.substr(at, length);
        o.lex.at = at + length;
        check(o.lex.next().text == "endstream" && o.lex.next().text == "endobj");
        auto filter = get(d, "Filter").token;
        if (filter.kind == Type::End) {
            check(length <= remaining, PdfTextStatus::Limit);
            return content;
        }
        if (filter.kind == Type::Array) {
            Lex filters(o.source.substr(filter.start + 1, filter.end - filter.start - 1), budget);
            filter = filters.next();
            check(filters.next().kind == Type::ArrayEnd, PdfTextStatus::Unsupported);
        }
        check(name(filter) == "FlateDecode", PdfTextStatus::Unsupported);
        const auto params = get(d, "DecodeParms").token;
        check(params.kind == Type::End || params.text == "null", PdfTextStatus::Unsupported);
        const Bytes zlib(reinterpret_cast<const uint8_t*>(content.data()), content.size());
        check(zlib.size() >= 6 && (zlib[0] & 0xf) == 8 && (zlib[0] >> 4) <= 7 && !(zlib[1] & 32) &&
            ((uint32_t{zlib[0]} << 8) + zlib[1]) % 31 == 0);
        decoded = compression::inflateRaw(zlib.subspan(2, zlib.size() - 6), remaining, budget.deadline);
        uint32_t a = 1, b = 0;
        for (const auto byte : decoded) {
            a += byte;
            if (a >= 65521) a -= 65521;
            b += a;
            if (b >= 65521) b -= 65521;
        }
        const auto end = zlib.last(4);
        check(((b << 16) | a) == ((uint32_t{end[0]} << 24) | (uint32_t{end[1]} << 16) |
            (uint32_t{end[2]} << 8) | end[3]));
        return decoded.empty() ? View{} : View(reinterpret_cast<const char*>(decoded.data()), decoded.size());
    }

    View data;
    Budget budget;
    Ref root;
private:
    size_t xref = 0;
    std::unordered_map<uint32_t, Location> locations;
    std::unordered_set<uint32_t> visited;
};

std::string stringBytes(Token token) {
    std::string out;
    const auto s = token.text.substr(1, token.text.size() - 2);
    out.reserve(s.size());
    if (token.kind == Type::Hex) {
        int high = -1;
        for (const auto c : s) {
            if (white(c)) continue;
            const auto nibble = hex(c);
            check(nibble >= 0);
            if (high < 0) high = nibble;
            else { out += static_cast<char>((high << 4) | nibble); high = -1; }
        }
        if (high >= 0) out += static_cast<char>(high << 4);
        return out;
    }
    for (size_t i = 0; i < s.size(); ++i) {
        const auto c = s[i];
        if (c == '\r') { if (i + 1 < s.size() && s[i + 1] == '\n') ++i; out += '\n'; }
        else if (c != '\\') out += c;
        else if (++i < s.size()) {
            switch (s[i]) {
            case '\r': if (i + 1 < s.size() && s[i + 1] == '\n') ++i; break;
            case '\n': break;
            case 'n': out += '\n'; break;
            case 'r': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            default:
                if (s[i] >= '0' && s[i] <= '7') {
                    unsigned n = static_cast<unsigned>(s[i] - '0');
                    for (int j = 0; j < 2 && i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '7'; ++j)
                        n = n * 8 + static_cast<unsigned>(s[++i] - '0');
                    out += static_cast<char>(n & 0xff);
                } else out += s[i];
            }
        }
    }
    return out;
}
void appendText(std::wstring& text, Token t) {
    const auto bytes = stringBytes(t);
    if (bytes.empty()) return;
    const bool wide = View(bytes).starts_with("\xfe\xff");
    const auto count = wide ? bytes.size() / 2 - 1 : bytes.size();
    check(count <= pdfTextMaxUnits - text.size(), PdfTextStatus::Limit);
    if (wide) {
        check((bytes.size() & 1) == 0);
        for (size_t i = 2; i < bytes.size(); i += 2)
            text += static_cast<wchar_t>((uint32_t{static_cast<uint8_t>(bytes[i])} << 8) |
                static_cast<uint8_t>(bytes[i + 1]));
    } else {
        const auto at = text.size();
        text.resize(at + count);
        check(MultiByteToWideChar(1252, 0, bytes.data(), static_cast<int>(bytes.size()), text.data() + at,
            static_cast<int>(count)) == static_cast<int>(count));
    }
}
void separator(std::wstring& text, wchar_t c) {
    if (text.empty() || text.back() == L'\n' || (c == L' ' && text.back() == L' ')) return;
    check(text.size() < pdfTextMaxUnits, PdfTextStatus::Limit);
    text += c;
}
bool stringToken(Token t) { return t.kind == Type::String || t.kind == Type::Hex; }

void textOperators(View stream, Budget& budget, std::wstring& text) {
    Lex lex(stream, budget);
    bool inText = false;
    Token argument{};
    for (auto t = lex.next(); t.kind != Type::End; t = lex.next()) {
        if (t.kind == Type::Array || t.kind == Type::Dict) {
            argument = lex.value(t).token;
            continue;
        }
        if (t.kind == Type::Name || stringToken(t) ||
            (t.kind == Type::Word && t.text.find_first_not_of("0123456789+-.") == View::npos)) {
            argument = t;
            continue;
        }
        if (t.text == "BI") throw PdfTextStatus::Unsupported; // Inline image data isn't PDF token syntax.
        if (t.text == "BT") { inText = true; separator(text, L'\n'); }
        else if (t.text == "ET") { inText = false; separator(text, L'\n'); }
        else if (inText) {
            if (t.text == "Td" || t.text == "TD" || t.text == "Tm" || t.text == "T*" ||
                t.text == "'" || t.text == "\"") separator(text, L'\n');
            if ((t.text == "Tj" || t.text == "'" || t.text == "\"") && stringToken(argument))
                appendText(text, argument);
            if (t.text == "TJ" && argument.kind == Type::Array) {
                Lex pieces(stream.substr(argument.start + 1, argument.end - argument.start - 1), budget);
                for (auto item = pieces.next(); item.kind != Type::ArrayEnd; item = pieces.next()) {
                    if (stringToken(item)) appendText(text, item);
                    else {
                        check(item.kind == Type::Word);
                        double delta = 0;
                        const auto r = std::from_chars(item.text.data(), item.text.data() + item.text.size(), delta);
                        if (r.ec == std::errc{} && delta <= -120.0) separator(text, L' ');
                    }
                }
            }
        }
        argument = {};
    }
    check(!inText);
}
} // namespace

PdfPageTextResult parsePdfPageText(std::span<const uint8_t> input, uint32_t page) {
    PdfPageTextResult result;
    try {
        check(input.size() <= pdfTextMaxFileBytes, PdfTextStatus::Limit);
        check(input.size() >= 12 && page);
        const View view(reinterpret_cast<const char*>(input.data()), input.size());
        check(view.starts_with("%PDF-"));
        Pdf pdf(view);
        const auto root = pdf.dictionary(pdf.root);
        result.pageCount = number(get(root, "Count").token);
        check(result.pageCount <= maxPageCount, PdfTextStatus::Limit);
        check(page <= result.pageCount);
        const auto target = pdf.findPage(pdf.root, page, 0);
        check(target.has_value());
        auto o = pdf.object(*target);
        const auto leaf = dict(o.lex, o.lex.next());
        const auto contents = get(leaf, "Contents");
        if (contents.token.kind != Type::End && contents.token.text != "null") {
            auto remaining = maxContentBytes;
            for (const auto ref : pdf.array(contents, o.source, 64)) {
                std::vector<uint8_t> decoded;
                const auto content = pdf.stream(ref, remaining, decoded);
                remaining -= content.size();
                textOperators(content, pdf.budget, result.text);
            }
        }
        // Normalize controls and malformed UTF-16 before exposing the shared copy.
        for (size_t i = 0; i < result.text.size(); ++i) {
            auto& c = result.text[i];
            if (c >= 0xd800 && c <= 0xdbff && i + 1 < result.text.size() &&
                result.text[i + 1] >= 0xdc00 && result.text[i + 1] <= 0xdfff) { ++i; continue; }
            if ((c < 32 && c != L'\n' && c != L'\t') || (c >= 0xd800 && c <= 0xdfff)) c = L'\ufffd';
        }
        while (!result.text.empty() && (result.text.back() == L'\n' || result.text.back() == L' ' ||
            result.text.back() == L'\t')) result.text.pop_back();
        result.status = result.text.empty() ? PdfTextStatus::NoText : PdfTextStatus::Ok;
    } catch (PdfTextStatus status) {
        result.status = status;
        result.text.clear();
    } catch (compression::InflateError error) {
        result.status = error == compression::InflateError::Invalid ? PdfTextStatus::Invalid : PdfTextStatus::Limit;
        result.text.clear();
    }
    return result;
}
} // namespace fp
