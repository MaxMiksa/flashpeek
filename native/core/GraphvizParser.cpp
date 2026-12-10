#include "Phase3Models.h"

#include <algorithm>
#include <bitset>
#include <unordered_map>

namespace fp {
namespace {
using namespace phase3_detail;
using View = std::wstring_view;
constexpr size_t maxBytes = 64 * 1024, maxLines = 1500, maxNodes = 256, maxEdges = 512;
enum class Token { End, Id, Strict, Graph, Digraph, Node, Edge, Open, Close, Left, Right,
    Semicolon, Comma, Colon, Equal, Arrow, Dash };

bool whitespace(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' ||
    c == L'\f' || c == 0x2028 || c == 0x2029; }
bool newline(wchar_t c) { return c == L'\r' || c == L'\n' || c == 0x2028 || c == 0x2029; }
bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool alpha(wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') ||
    c == L'_' || (c >= 0x80 && !whitespace(c)); }
void need(bool ok) { if (!ok) throw GraphvizStatus::SourceOnly; }

class Lexer {
public:
    explicit Lexer(View source) : rest_(source) {}
    Token next() {
        value.clear();
        for (;;) {
            while (!rest_.empty() && whitespace(rest_.front())) drop();
            if (rest_.starts_with(L"//") || rest_.starts_with(L'#')) {
                const auto eol = rest_.find_first_of(L"\r\n\u2028\u2029");
                rest_.remove_prefix(std::min(eol, rest_.size()));
            } else if (rest_.starts_with(L"/*")) {
                const auto end = rest_.find(L"*/", 2);
                need(end != View::npos);
                rest_.remove_prefix(end + 2);
            } else break;
        }
        if (rest_.empty()) return Token::End;
        if (rest_.starts_with(L"->")) { rest_.remove_prefix(2); return Token::Arrow; }
        if (rest_.starts_with(L"--")) { rest_.remove_prefix(2); return Token::Dash; }
        switch (rest_.front()) {
        case L'{': drop(); return Token::Open;
        case L'}': drop(); return Token::Close;
        case L'[': drop(); return Token::Left;
        case L']': drop(); return Token::Right;
        case L';': drop(); return Token::Semicolon;
        case L',': drop(); return Token::Comma;
        case L':': drop(); return Token::Colon;
        case L'=': drop(); return Token::Equal;
        case L'"':
            drop();
            while (!rest_.empty()) {
                const auto c = drop();
                if (c == L'"') return Token::Id;
                if (c == L'\\') {
                    need(!rest_.empty());
                    const auto n = drop();
                    if (n == L'\r' && rest_.starts_with(L'\n')) drop();
                    if (n == L'\r' || n == L'\n') continue;
                    if (n != L'"') value += c;
                    value += n;
                } else value += c;
            }
            throw GraphvizStatus::SourceOnly;
        default: break;
        }
        const auto before = rest_;
        if (alpha(rest_.front())) {
            drop();
            while (!rest_.empty() && (alpha(rest_.front()) || digit(rest_.front()))) drop();
            value = before.substr(0, before.size() - rest_.size());
            auto key = value;
            for (auto& c : key) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
            if (key == L"graph") return Token::Graph;
            if (key == L"digraph") return Token::Digraph;
            if (key == L"strict") return Token::Strict;
            if (key == L"node") return Token::Node;
            if (key == L"edge") return Token::Edge;
            need(key != L"subgraph");
        } else {
            if (rest_.starts_with(L'-')) drop();
            size_t digits = 0;
            while (!rest_.empty() && digit(rest_.front())) { drop(); ++digits; }
            if (rest_.starts_with(L'.')) {
                drop();
                while (!rest_.empty() && digit(rest_.front())) { drop(); ++digits; }
            }
            need(digits != 0); // Includes HTML labels and unsupported operators.
            value = before.substr(0, before.size() - rest_.size());
        }
        return Token::Id;
    }
    std::wstring value;
private:
    wchar_t drop() { const auto c = rest_.front(); rest_.remove_prefix(1); return c; }
    View rest_;
};

void summarize(GraphvizPreview& result) {
    Lexer lexer(result.source);
    Token look = lexer.next();
    auto take = [&](Token token) {
        if (look != token) return false;
        look = lexer.next();
        return true;
    };
    auto id = [&] {
        need(look == Token::Id);
        auto name = std::move(lexer.value);
        look = lexer.next();
        return name;
    };
    const auto attributes = [&] {
        while (take(Token::Left)) {
            while (!take(Token::Right)) {
                id();
                need(take(Token::Equal));
                id();
                if (!take(Token::Comma)) take(Token::Semicolon);
            }
        }
    };
    const bool strict = take(Token::Strict), directed = take(Token::Digraph);
    if (!directed) need(take(Token::Graph));
    take(Token::Id);
    need(take(Token::Open));
    std::unordered_map<std::wstring, size_t> nodes;
    std::bitset<maxNodes * maxNodes> seen;
    size_t edges = 0, occurrences = 0;
    auto endpoint = [&](std::wstring name) {
        if (take(Token::Colon)) {
            id();
            if (take(Token::Colon)) id();
        }
        const auto [it, inserted] = nodes.try_emplace(std::move(name), nodes.size());
        if (inserted && nodes.size() > maxNodes) throw GraphvizStatus::Limit;
        return it->second;
    };
    while (!take(Token::Close)) {
        if (take(Token::Semicolon)) continue;
        if (take(Token::Graph) || take(Token::Node) || take(Token::Edge)) {
            need(look == Token::Left);
            attributes();
            continue;
        }
        auto name = id();
        if (take(Token::Equal)) { id(); continue; }
        auto from = endpoint(std::move(name));
        while (take(directed ? Token::Arrow : Token::Dash)) {
            if (++occurrences > maxEdges) throw GraphvizStatus::Limit;
            const auto to = endpoint(id());
            const auto key = directed || from <= to ? from * maxNodes + to : to * maxNodes + from;
            if (!strict || !seen.test(key)) {
                ++edges;
                if (strict) seen.set(key);
            }
            from = to;
        }
        attributes();
    }
    need(look == Token::End);
    result.directed = directed;
    result.strict = strict;
    result.nodes = nodes.size();
    result.edges = edges;
    result.status = GraphvizStatus::Summary;
}

std::optional<std::wstring> decodeSource(std::string_view bytes, bool truncated) {
    bool be = false;
    size_t width = 0;
    if (bytes.starts_with(std::string_view("\xff\xfe\0\0", 4))) width = 4;
    else if (bytes.starts_with(std::string_view("\0\0\xfe\xff", 4))) { width = 4; be = true; }
    else if (bytes.starts_with("\xff\xfe")) width = 2;
    else if (bytes.starts_with("\xfe\xff")) { width = 2; be = true; }
    if (width) {
        bytes.remove_prefix(width);
        if (!truncated && bytes.size() % width) return {};
        std::wstring out;
        for (size_t pos = 0; pos + width <= bytes.size(); pos += width) {
            uint32_t cp = 0;
            for (size_t i = 0; i < width; ++i)
                cp = (cp << 8) | static_cast<uint8_t>(bytes[pos + (be ? i : width - 1 - i)]);
            if (width == 2 && cp >= 0xd800 && cp <= 0xdbff) {
                if (pos + 4 > bytes.size()) {
                    if (truncated) break;
                    return {};
                }
                const auto next = (uint32_t{static_cast<uint8_t>(bytes[pos + (be ? 2 : 3)])} << 8) |
                    static_cast<uint8_t>(bytes[pos + (be ? 3 : 2)]);
                if (next < 0xdc00 || next > 0xdfff) return {};
                out += static_cast<wchar_t>(cp);
                out += static_cast<wchar_t>(next);
                pos += 2;
            } else {
                if ((cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return {};
                if (cp >= 0x10000) {
                    cp -= 0x10000;
                    out += static_cast<wchar_t>(0xd800 + (cp >> 10));
                    cp = 0xdc00 + (cp & 0x3ff);
                }
                out += static_cast<wchar_t>(cp);
            }
        }
        return out;
    }
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
    auto decoded = decodeUtf8(bytes);
    if (!decoded && truncated) {
        for (size_t trim = 1; trim <= 3 && trim <= bytes.size() && !decoded; ++trim)
            decoded = decodeUtf8(bytes.substr(0, bytes.size() - trim));
    }
    return decoded;
}

void excerpt(std::wstring& source) {
    size_t lines = 1, last = 0;
    while (last < source.size() && last < 4096) {
        const auto c = source[last];
        if (newline(c) && !(c == L'\n' && last && source[last - 1] == L'\r') && ++lines > 60) break;
        ++last;
    }
    if (last && source[last - 1] >= 0xd800 && source[last - 1] <= 0xdbff) --last;
    source.resize(last);
}
} // namespace

GraphvizPreview parseGraphviz(std::string_view bytes, bool truncated) {
    truncated |= bytes.size() > maxBytes;
    GraphvizPreview result;
    auto source = decodeSource(bytes.substr(0, maxBytes), truncated);
    if (!source) { result.status = GraphvizStatus::InvalidText; return result; }
    result.source = std::move(*source);
    size_t lines = 1;
    for (size_t i = 0; i < result.source.size(); ++i) {
        const auto c = result.source[i];
        if ((c < 32 && !whitespace(c)) || (c >= 0x7f && c <= 0x9f) || c == 0xfffe || c == 0xffff) {
            result.status = GraphvizStatus::InvalidText;
            result.source.clear();
            return result;
        }
        if (newline(c) && !(c == L'\n' && i && result.source[i - 1] == L'\r')) ++lines;
    }
    if (truncated || lines > maxLines || utf8Size(result.source) > maxBytes) result.status = GraphvizStatus::Limit;
    else try { summarize(result); }
    catch (GraphvizStatus status) { result.status = status; }
    if (result.status == GraphvizStatus::Limit) excerpt(result.source);
    return result;
}

GraphvizPreview readGraphviz(const std::wstring& path) {
    const auto input = readLocalInput(path, maxBytes, true);
    if (input.status == InputStatus::Ok || input.status == InputStatus::Limit)
        return parseGraphviz(input.bytes, input.status == InputStatus::Limit);
    GraphvizPreview result;
    result.status = GraphvizStatus::InvalidText;
    return result;
}
} // namespace fp
