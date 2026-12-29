#include "DesignTokens.h"
#include <array>
#include <charconv>
#include <cmath>
#include <memory>

namespace fp {
namespace {
using namespace design_tokens::detail;
constexpr size_t maxTokenFileBytes = 64 * 1024;

constexpr bool digit(char c) noexcept { return c >= '0' && c <= '9'; }

constexpr int hexDigit(char c) noexcept {
    if (digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The schema is only two levels deep, with string or numeric leaves. No DOM,
// recursion over untrusted input, or allocation on the successful parse path.
class TokenParser {
public:
    TokenParser(std::string_view json, std::wstring& error) : json_(json), error_(error) {
        if (json_.starts_with("\xef\xbb\xbf")) pos_ = 3;
    }

    bool parse(DesignTokens& tokens) {
        std::uint64_t seen = 0;
        if (!object([&](std::string_view name) {
            if (name == "light") return first(seen, 0) && group(tokens.light, ThemePaletteFields);
            if (name == "dark") return first(seen, 1) && group(tokens.dark, ThemePaletteFields);
            if (name == "typography") return first(seen, 2) && group(tokens.typography, TypographyTokensFields);
            if (name == "spacing") return first(seen, 3) && group(tokens.spacing, SpacingTokensFields);
            if (name == "radius") return first(seen, 4) && group(tokens.radius, RadiusTokensFields);
            if (name == "elevation") return first(seen, 5) && group(tokens.elevation, ElevationTokensFields);
            if (name == "metrics") return first(seen, 6) && group(tokens.metrics, MetricTokensFields);
            return fail(L"Unknown token group");
        })) return false;
        space();
        return pos_ == json_.size() || fail(L"Unexpected trailing data");
    }

private:
    using StringBuffer = std::array<char, 64>;

    bool fail(const wchar_t* message) {
        error_ = message;
        error_ += L" at byte ";
        error_ += std::to_wstring(pos_);
        return false;
    }

    char peek() const noexcept { return pos_ < json_.size() ? json_[pos_] : '\0'; }

    void space() noexcept {
        while (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') ++pos_;
    }

    bool consume(char expected) noexcept {
        if (peek() != expected) return false;
        ++pos_;
        return true;
    }

    bool take(char expected) noexcept {
        space();
        return consume(expected);
    }

    bool first(std::uint64_t& seen, size_t index) {
        const auto bit = std::uint64_t{1} << index;
        if (seen & bit) return fail(L"Duplicate token key");
        seen |= bit;
        return true;
    }

    template<class Member>
    bool object(Member member) {
        if (!take('{')) return fail(L"Expected an object");
        if (take('}')) return true;
        do {
            StringBuffer buffer;
            std::string_view key;
            if (!string(buffer, key)) return false;
            if (!take(':')) return fail(L"Expected ':'");
            if (!member(key)) return false;
            if (take('}')) return true;
        } while (take(','));
        return fail(L"Expected ',' or '}'");
    }

    // All schema keys and hex colors are printable ASCII, including when
    // encoded with a JSON \u escape. Other decoded characters cannot match.
    bool string(StringBuffer& buffer, std::string_view& value) {
        if (!take('"')) return fail(L"Expected a quoted token name or color");
        size_t length = 0;
        while (pos_ < json_.size()) {
            if (consume('"')) {
                value = {buffer.data(), length};
                return true;
            }
            int c = static_cast<unsigned char>(json_[pos_++]);
            if (c == '\\') {
                if (consume('u')) {
                    c = 0;
                    for (int i = 0; i < 4; ++i) {
                        const int digitValue = hexDigit(peek());
                        if (digitValue < 0) return fail(L"Invalid Unicode escape");
                        c = c * 16 + digitValue;
                        ++pos_;
                    }
                } else {
                    c = peek();
                    if (c != '"' && c != '\\' && c != '/') return fail(L"Invalid token string escape");
                    ++pos_;
                }
            }
            if (c < 0x20 || c > 0x7e || length == buffer.size()) return fail(L"Invalid token string");
            buffer[length++] = static_cast<char>(c);
        }
        return fail(L"Unterminated string");
    }

    bool read(D2D1_COLOR_F& out, bool) {
        StringBuffer buffer;
        std::string_view value;
        if (!string(buffer, value)) return false;
        if ((value.size() != 7 && value.size() != 9) || value.front() != '#')
            return fail(L"Expected #RRGGBB or #RRGGBBAA");
        std::array<std::uint8_t, 4> color{0, 0, 0, 255};
        for (size_t i = 1; i < value.size(); i += 2) {
            const int hi = hexDigit(value[i]);
            const int lo = hexDigit(value[i + 1]);
            if (hi < 0 || lo < 0) return fail(L"Invalid hex color");
            color[i / 2] = static_cast<std::uint8_t>(hi * 16 + lo);
        }
        out = rgba(color[0], color[1], color[2], color[3]);
        return true;
    }

    bool read(float& out, bool unitInterval) {
        space();
        const size_t start = pos_;
        consume('-');
        if (!digit(peek())) return fail(L"Expected a JSON number");
        if (!consume('0')) while (digit(peek())) ++pos_;
        if (consume('.')) {
            if (!digit(peek())) return fail(L"Expected a fractional digit");
            while (digit(peek())) ++pos_;
        }
        if (consume('e') || consume('E')) {
            if (!consume('+')) consume('-');
            if (!digit(peek())) return fail(L"Expected an exponent digit");
            while (digit(peek())) ++pos_;
        }
        float number = 0.0f;
        const auto end = json_.data() + pos_;
        const auto result = std::from_chars(json_.data() + start, end, number);
        if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(number) ||
            number < 0.0f || (unitInterval && number > 1.0f)) return fail(L"Token number out of range");
        out = number;
        return true;
    }

    template<class Group, class Value, size_t N>
    bool group(Group& target, const TokenField<Group, Value> (&fields)[N]) {
        static_assert(N <= 64);
        std::uint64_t seen = 0;
        return object([&](std::string_view name) {
            for (size_t i = 0; i < N; ++i) {
                const auto& field = fields[i];
                if (name == field.key)
                    return first(seen, i) && read(target.*field.member, field.unitInterval);
            }
            return fail(L"Unknown token field");
        });
    }

    std::string_view json_;
    std::wstring& error_;
    size_t pos_ = 0;
};
} // namespace

bool parseDesignTokensJson(std::string_view json, DesignTokens& out, std::wstring& error) {
    error.clear();
    auto updated = out;
    if (!TokenParser(json, error).parse(updated)) return false;
    out = updated;
    return true;
}

bool loadDesignTokensFile(const std::wstring& path, DesignTokens& out, std::wstring& error) {
    const auto handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = L"Could not open design tokens file";
        return false;
    }
    const auto close = [](void* file) noexcept { CloseHandle(file); };
    const std::unique_ptr<void, decltype(close)> file(handle, close);
    LARGE_INTEGER size{};
    if (GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileSizeEx(file.get(), &size) ||
        size.QuadPart < 0 || size.QuadPart > static_cast<LONGLONG>(maxTokenFileBytes)) {
        error = L"Could not open design tokens file or it exceeds 64 KiB";
        return false;
    }
    const auto bytes = static_cast<DWORD>(size.QuadPart);
    DWORD read = 0;
    std::string json(static_cast<size_t>(bytes) + 1, '\0');
    if (!ReadFile(file.get(), json.data(), bytes + 1, &read, nullptr) || read != bytes) {
        error = L"Could not read design tokens file";
        return false;
    }
    return parseDesignTokensJson(std::string_view(json.data(), read), out, error);
}

} // namespace fp
