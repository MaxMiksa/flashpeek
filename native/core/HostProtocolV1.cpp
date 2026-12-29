#include "Phase3Models.h"

#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>

namespace fp {
namespace {
using namespace phase3_detail;
using View = std::wstring_view;
constexpr DWORD badAttributes = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE |
    FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
constexpr uint64_t safeInteger = 9007199254740991ULL;
constexpr size_t requestBytes = 1024 * 1024, textBytes = 160 * 1024, notebookBytes = 4 * 1024 * 1024;

struct Close { void operator()(void* h) const { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } };
using Handle = std::unique_ptr<void, Close>;

bool letter(wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'); }
bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool hex(wchar_t c) { return digit(c) || (c >= L'a' && c <= L'f'); }
bool high(wchar_t c) { return c >= 0xd800 && c <= 0xdbff; }
bool low(wchar_t c) { return c >= 0xdc00 && c <= 0xdfff; }

std::wstring lower(View in) {
    std::wstring s(in);
    for (auto& c : s) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
    return s;
}
std::wstring normalizedPath(View input, bool allowRelative) {
    if (input.empty() || input.find(L'\0') != View::npos || input.starts_with(L"\\\\.\\")) return {};
    std::wstring path(input);
    const bool extended = path.starts_with(L"\\\\?\\");
    if (!extended) {
        if (!allowRelative && (path.size() < 3 || !letter(path[0]) || path[1] != L':' || path[2] != L'\\'))
            return {};
        const DWORD n = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
        if (!n || n > 32762) return {};
        std::wstring abs(n, L'\0');
        const auto used = GetFullPathNameW(path.c_str(), n, abs.data(), nullptr);
        if (!used || used >= n) return {};
        abs.resize(used);
        path = L"\\\\?\\" + abs;
    }
    if (path.size() < 7 || path.size() >= 32767 || !letter(path[4]) || path[5] != L':' || path[6] != L'\\' ||
        path.find_first_of(L"/:*?\"<>|", 7) != View::npos) return {};
    if (!allowRelative && !extended && (input.find(L'/', 3) != View::npos ||
        input.find(L"\\..\\") != View::npos || input.find(L"\\.\\") != View::npos ||
        input.ends_with(L"\\..") || input.ends_with(L"\\."))) return {};
    wchar_t drive[] = {path[4], L':', L'\\', 0};
    const auto type = GetDriveTypeW(drive);
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK && type != DRIVE_CDROM) return {};
    for (size_t at = 7; at < path.size();) {
        const auto end = path.find(L'\\', at);
        const auto part = View(path).substr(at, end - at);
        if (part.empty() || part.ends_with(L'.') || part.ends_with(L' ')) return {};
        if (end == View::npos) break;
        at = end + 1;
    }
    return path;
}

Handle openChecked(const std::wstring& path, bool directory) {
    Handle file(CreateFileW(path.c_str(), directory ? FILE_READ_ATTRIBUTES : GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL |
        (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr));
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (file.get() == INVALID_HANDLE_VALUE || !file || GetFileType(file.get()) != FILE_TYPE_DISK ||
        !GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &info, sizeof(info)) ||
        (info.FileAttributes & badAttributes) || (!!(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory))
        return {};
    return file;
}

Input readInput(HANDLE file, size_t bytes, bool prefix) {
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length) || length.QuadPart < 0) return {};
    const auto total = static_cast<uint64_t>(length.QuadPart);
    if (total > bytes && !prefix) return {InputStatus::Limit, {}};
    std::string buffer(static_cast<size_t>(std::min<uint64_t>(bytes, total)), '\0');
    size_t offset = 0;
    while (offset < buffer.size()) {
        const auto request = static_cast<DWORD>(std::min<size_t>(buffer.size() - offset, 1 << 20));
        DWORD got{};
        if (!ReadFile(file, buffer.data() + offset, request, &got, nullptr) || !got) return {};
        offset += got;
    }
    return {total > bytes ? InputStatus::Limit : InputStatus::Ok, std::move(buffer)};
}

class JsonParser {
public:
    JsonParser(View input, const CellVisitor& visit, CancelToken cancel) : in_(input), visit_(visit), cancel_(cancel) {}
    Json parse() {
        if (in_.starts_with(L'\uFEFF')) ++pos_;
        auto v = value(0);
        ws();
        need(pos_ == in_.size());
        return v;
    }
private:
    static void need(bool b) { if (!b) throw InputStatus::Invalid; }
    void ws() {
        while (pos_ < in_.size() && (in_[pos_] == L' ' || in_[pos_] == L'\r' ||
            in_[pos_] == L'\n' || in_[pos_] == L'\t')) ++pos_;
    }
    wchar_t peek() const { return pos_ < in_.size() ? in_[pos_] : 0; }
    bool take(wchar_t c) {
        if (pos_ == in_.size() || in_[pos_] != c) return false;
        ++pos_;
        return true;
    }
    bool literal(View text) {
        if (!in_.substr(pos_).starts_with(text)) return false;
        pos_ += text.size();
        return true;
    }
    wchar_t escapedUnit() {
        need(in_.size() - pos_ >= 4);
        unsigned value = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const auto c = in_[pos_++];
            unsigned n = 0;
            if (digit(c)) n = static_cast<unsigned>(c - L'0');
            else if (c >= L'a' && c <= L'f') n = static_cast<unsigned>(c - L'a' + 10);
            else if (c >= L'A' && c <= L'F') n = static_cast<unsigned>(c - L'A' + 10);
            else need(false);
            value = (value << 4) | n;
        }
        return static_cast<wchar_t>(value);
    }
    std::wstring string(bool keep = true) {
        need(take(L'"'));
        std::wstring out;
        size_t start = pos_;
        for (; pos_ < in_.size(); ++pos_) {
            const auto c = in_[pos_];
            if (c != L'\\' && c != L'"') {
                need(c >= 32);
                continue;
            }
            if (keep) out.append(in_.substr(start, pos_ - start));
            if (c == L'"') { ++pos_; return out; }
            need(++pos_ < in_.size());
            switch (in_[pos_++]) {
            case L'"': out += L'"'; break;
            case L'\\': out += L'\\'; break;
            case L'/': out += L'/'; break;
            case L'b': out += L'\b'; break;
            case L'f': out += L'\f'; break;
            case L'n': out += L'\n'; break;
            case L'r': out += L'\r'; break;
            case L't': out += L'\t'; break;
            case L'u': {
                const auto first = escapedUnit();
                need(!low(first));
                out += first;
                if (high(first)) {
                    need(literal(L"\\u"));
                    const auto second = escapedUnit();
                    need(low(second));
                    out += second;
                }
                break;
            }
            default: need(false);
            }
            if (!keep) out.clear();
            start = pos_;
            --pos_;
        }
        throw InputStatus::Invalid;
    }
    std::wstring number() {
        const size_t start = pos_;
        take(L'-');
        auto digits = [&] {
            need(digit(peek()));
            while (digit(peek())) ++pos_;
        };
        if (!take(L'0')) digits();
        if (take(L'.')) digits();
        if (take(L'e') || take(L'E')) {
            if (!take(L'+')) take(L'-');
            digits();
        }
        if (pos_ - start > 128) throw InputStatus::Limit;
        return std::wstring(in_.substr(start, pos_ - start));
    }
    Json value(unsigned depth, bool cells = false, bool keep = true) {
        if (cancel_ && cancel_->load()) throw InputStatus::Unavailable;
        if (depth > 64 || ++tokens_ > 96000) throw InputStatus::Limit;
        ws();
        using Kind = Json::Kind;
        Json out;
        if (peek() == L'"') {
            out.kind = Kind::String;
            out.text = string(keep);
        } else if (take(L'{')) {
            out.kind = Kind::Object;
            ws();
            if (take(L'}')) return out;
            std::vector<std::pair<std::wstring, Json>> entries;
            do {
                ws();
                if (++tokens_ > 96000) throw InputStatus::Limit;
                auto key = string();
                ws();
                need(take(L':'));
                const bool stream = visit_ && !depth && key == L"cells";
                // Notebook projection only. Still parse omitted values and check duplicate keys.
                const bool retain = keep && (!visit_ || (depth == 0 ?
                    stream || key == L"nbformat" || key == L"metadata" :
                    key == L"language_info" || key == L"kernelspec" || key == L"language" ||
                    key == L"cell_type" || key == L"execution_count" || key == L"source" ||
                    key == L"outputs" || key == L"output_type" || key == L"name" ||
                    key == L"text" || key == L"ename" || key == L"evalue" ||
                    key == L"data" || key == L"text/plain"));
                auto child = value(depth + 1, stream, retain);
                entries.emplace_back(std::move(key), retain ? std::move(child) : Json{});
                ws();
            } while (take(L','));
            need(take(L'}'));
            std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            out.keys.reserve(entries.size());
            out.items.reserve(entries.size());
            for (auto& [key, item] : entries) {
                need(out.keys.empty() || out.keys.back() != key);
                out.keys.push_back(std::move(key));
                out.items.push_back(std::move(item));
            }
        } else if (take(L'[')) {
            out.kind = Kind::Array;
            ws();
            if (take(L']')) return out;
            do {
                auto child = value(depth + 1, false, keep && (!cells || visited_ < 200));
                if (cells) { visit_(child); ++visited_; }
                else if (keep) out.items.push_back(std::move(child));
                ws();
            } while (take(L','));
            need(take(L']'));
        } else if (literal(L"null")) {
            // Default Null.
        } else if (literal(L"true")) {
            out.kind = Kind::Boolean;
            out.boolean = true;
        } else if (literal(L"false")) {
            out.kind = Kind::Boolean;
        } else {
            out.kind = Kind::Number;
            out.text = number();
        }
        return out;
    }
    View in_;
    const CellVisitor& visit_;
    CancelToken cancel_;
    size_t pos_ = 0, tokens_ = 0, visited_ = 0;
};

struct CoFree { void operator()(wchar_t* p) const { CoTaskMemFree(p); } };
std::wstring defaultRoot() {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DONT_VERIFY, nullptr, &raw))) return {};
    const std::unique_ptr<wchar_t, CoFree> path(raw);
    return std::wstring(path.get()) + L"\\dev.flashpeek.windows\\requests";
}
bool uuid(View value) {
    if (value.size() != 36) return false;
    for (size_t i = 0; i < value.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (value[i] != L'-') return false;
        } else if (!hex(value[i])) return false;
    }
    return true;
}
struct RequestScope {
    std::wstring path, directory, root, session;
    std::vector<Handle> pins;
};
std::optional<RequestScope> requestScope(const std::wstring& input, const std::wstring& rootOverride) {
    auto root = normalizedPath(rootOverride.empty() ? defaultRoot() : rootOverride, false);
    auto path = normalizedPath(input, false);
    if (root.size() < 7 || path.empty()) return std::nullopt;
    if (!root.ends_with(L'\\')) root += L'\\';
    if (path.size() != root.size() + 36 + 1 + View(L"request.previewreq").size() ||
        CompareStringOrdinal(path.c_str(), static_cast<int>(root.size()), root.c_str(),
            static_cast<int>(root.size()), TRUE) != CSTR_EQUAL) return std::nullopt;
    const auto tail = View(path).substr(root.size());
    if (!uuid(tail.substr(0, 36)) || tail.substr(36) != L"\\request.previewreq") return std::nullopt;
    RequestScope result;
    result.session = tail.substr(0, 36);
    result.directory = path.substr(0, root.size() + 36);
    result.root = root; // Includes the trailing slash.
    result.path = std::move(path);
    // Pin all components with no write/delete sharing, so later textual paths
    // cannot be redirected through a replacement or a reparse point.
    for (size_t end = 7;;) {
        auto pin = openChecked(result.directory.substr(0, end), true);
        if (!pin) return std::nullopt;
        result.pins.push_back(std::move(pin));
        if (end == result.directory.size()) break;
        end = result.directory.find(L'\\', end == 7 ? end : end + 1);
        if (end == View::npos) end = result.directory.size();
    }
    return result;
}
bool markerExists(const RequestScope& scope, const wchar_t* marker) {
    const auto f = openChecked(scope.directory + L'\\' + marker, false);
    LARGE_INTEGER length{};
    return f && GetFileSizeEx(f.get(), &length) && length.QuadPart == 0;
}
bool unlinked(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(file, &info) && info.nNumberOfLinks == 1;
}
std::optional<uint64_t> stagedSize(const std::wstring& path) {
    const auto handle = openChecked(path, false);
    LARGE_INTEGER size{};
    if (!handle || !unlinked(handle.get()) || !GetFileSizeEx(handle.get(), &size) || size.QuadPart <= 0) return {};
    return static_cast<uint64_t>(size.QuadPart);
}

bool is(const Json* value, Json::Kind kind) { return value && value->kind == kind; }
View str(const Json* value) { return is(value, Json::Kind::String) ? View(value->text) : View{}; }
bool boolean(const Json* value) { return is(value, Json::Kind::Boolean) && value->boolean; }
bool optBool(const Json& json, View key) {
    const auto* v = json.get(key);
    return !v || is(v, Json::Kind::Boolean);
}
bool optString(const Json& json, View key, size_t limit) {
    const auto* v = json.get(key);
    return !v || (is(v, Json::Kind::String) && v->text.size() <= limit && v->text.find(L'\0') == View::npos);
}
std::optional<uint64_t> integer(const Json* v, uint64_t min = 0, uint64_t max = safeInteger) {
    const auto n = v ? v->uintValue() : std::nullopt;
    return n && *n >= min && *n <= max ? n : std::nullopt;
}
bool dims(const Json& json, View w, View h, uint32_t& width, uint32_t& height, uint32_t min, uint32_t max,
    uint64_t pixels) {
    const auto x = integer(json.get(w), min, max), y = integer(json.get(h), min, max);
    if (!x || !y || *x * *y > pixels) return false;
    width = static_cast<uint32_t>(*x); height = static_cast<uint32_t>(*y);
    return true;
}
bool imageName(View s) {
    return s.size() == 74 && s.starts_with(L"image-") && (s.ends_with(L".jpg") || s.ends_with(L".png")) &&
        std::all_of(s.begin() + 6, s.begin() + 70, hex);
}
bool mediaName(View s, bool video) {
    constexpr View audio[] = {L"media.mp3", L"media.wav", L"media.m4a", L"media.flac", L"media.ogg", L"media.aac", L"media.wma"};
    constexpr View visual[] = {L"media.mp4", L"media.m4v", L"media.mov", L"media.webm", L"media.mkv"};
    const auto has = [s](const auto& allowed) { return std::find(std::begin(allowed), std::end(allowed), s) != std::end(allowed); };
    return video ? has(visual) : has(audio);
}
std::optional<double> realNumber(const Json* v) {
    if (!is(v, Json::Kind::Number) || v->text.size() > 128) return {};
    char buf[128]{};
    std::transform(v->text.begin(), v->text.end(), buf, [](wchar_t c) { return static_cast<char>(c); });
    double real = 0;
    const auto result = std::from_chars(buf, buf + v->text.size(), real);
    if (result.ec != std::errc{} || result.ptr != buf + v->text.size() || !std::isfinite(real)) return {};
    return real;
}

std::optional<uint64_t> exactMagnitude(View text, uint64_t max) {
    // 1.0 and 1e0 are valid spellings of an integer. Never round through double.
    std::array<wchar_t, 128> digits{};
    size_t i = 0, n = 0;
    int shift = 0;
    bool fractional = false;
    if (text.empty() || text.size() > digits.size()) return {};
    for (; i < text.size() && text[i] != L'e' && text[i] != L'E'; ++i) {
        const auto c = text[i];
        if (c == L'.' && !fractional) { fractional = true; continue; }
        if (!digit(c)) return {};
        digits[n++] = c;
        if (fractional) --shift;
    }
    if (!n) return {};
    if (i < text.size()) {
        ++i;
        const bool minus = i < text.size() && text[i] == L'-';
        if (i < text.size() && (text[i] == L'-' || text[i] == L'+')) ++i;
        if (i == text.size()) return {};
        int exponent = 0;
        for (; i < text.size(); ++i) {
            if (!digit(text[i])) return {};
            exponent = std::min(256, exponent * 10 + (text[i] - L'0'));
        }
        shift += minus ? -exponent : exponent;
    }
    size_t first = 0;
    while (first < n && digits[first] == L'0') ++first;
    if (first == n) return 0;
    while (shift < 0 && digits[n - 1] == L'0') { ++shift; --n; }
    if (shift < 0 || n - first + static_cast<size_t>(shift) > 20) return {};
    uint64_t value = 0;
    for (size_t tail = n + static_cast<size_t>(shift); first < tail; ++first) {
        const auto digitValue = first < n ? static_cast<unsigned>(digits[first] - L'0') : 0u;
        if (value > (max - digitValue) / 10) return {};
        value = value * 10 + digitValue;
    }
    return value;
}

bool readOverview(const Json& value, HostOverview& out) {
    const auto kind = str(value.get(L"kind"));
    if (kind != L"folder" && kind != L"zip" && kind != L"rar" && kind != L"7z") return false;
    const bool folder = kind == L"folder", packedKind = kind == L"zip" || kind == L"rar";
    const uint64_t maxEntries = folder ? 5000 : 50000;
    out.kind = kind;
    const auto f = integer(value.get(L"files"), 0, maxEntries), d = integer(value.get(L"folders"), 0, maxEntries),
        t = integer(value.get(L"total"), 0, maxEntries);
    const auto b = integer(value.get(L"bytes")), p = integer(value.get(L"packedBytes"));
    const auto* entries = value.get(L"entries");
    if (!f || !d || !t || *t != *f + *d || !b || !p || !is(entries, Json::Kind::Array) ||
        entries->items.size() > 500 || (!folder && entries->items.size() > *t) ||
        !is(value.get(L"truncated"), Json::Kind::Boolean) || !is(value.get(L"timedOut"), Json::Kind::Boolean) ||
        !is(value.get(L"listLimited"), Json::Kind::Boolean) || (!packedKind && *p)) return false;
    out.files = *f; out.folders = *d; out.total = *t; out.bytes = *b; out.packedBytes = *p;
    out.truncated = boolean(value.get(L"truncated"));
    out.timedOut = boolean(value.get(L"timedOut"));
    out.listLimited = boolean(value.get(L"listLimited"));
    const auto skipped = integer(value.get(L"skipped"), 0, maxEntries);
    if (!skipped || (out.timedOut && !out.truncated)) return false;
    out.skipped = *skipped;
    const auto* compression = value.get(L"compression");
    if (!compression) return false;
    if (packedKind && *b && (kind == L"zip" || !out.truncated)) {
        out.compression = realNumber(compression);
        const double ratio = 1 - static_cast<double>(*p) / static_cast<double>(*b);
        if (!out.compression || std::abs(*out.compression - ratio) > 1e-9 * std::max(1., std::abs(ratio)))
            return false;
    } else if (compression->kind != Json::Kind::Null) return false;
    for (const auto& entry : entries->items) {
        const auto* name = entry.get(L"name");
        const auto n = integer(entry.get(L"size"), 0, folder ? safeInteger : *b),
            packed = integer(entry.get(L"packed"), 0, *p);
        const auto* modified = entry.get(L"modified");
        const auto ms = modified ? modified->intValue() : std::nullopt;
        if (!is(name, Json::Kind::String) || name->text.empty() || name->text.size() > 256 ||
            name->text.find(L'\0') != View::npos || (folder && name->text.find_first_of(L"\\/") != View::npos) ||
            !n || !packed || !ms || *ms < -62135596800000LL || *ms > 253402300799999LL ||
            !is(entry.get(L"directory"), Json::Kind::Boolean) || !is(entry.get(L"encrypted"), Json::Kind::Boolean) ||
            (!packedKind && boolean(entry.get(L"encrypted")))) return false;
        out.entries.push_back({name->text, *n, *packed, *ms,
            boolean(entry.get(L"directory")), boolean(entry.get(L"encrypted"))});
    }
    return true;
}

bool readSqlite(const Json& value, SqlitePreview& out) {
    const auto* tables = value.get(L"tables");
    const auto* first = value.get(L"first");
    if (!is(tables, Json::Kind::Array) || tables->items.size() > 128 ||
        !is(value.get(L"tablesLimited"), Json::Kind::Boolean) || !first) return false;
    out.tablesLimited = boolean(value.get(L"tablesLimited"));
    for (const auto& table : tables->items) {
        if (!is(&table, Json::Kind::String) || table.text.empty() || table.text.size() > 120 ||
            table.text.find(L'\0') != View::npos) return false;
        out.tables.push_back(table.text);
    }
    if (out.tables.empty()) return first->kind == Json::Kind::Null;
    auto& t = out.table.emplace();
    auto* cols = first->get(L"columns");
    auto* rows = first->get(L"rows");
    if (!is(cols, Json::Kind::Array) || cols->items.empty() || cols->items.size() > 16 ||
        !is(rows, Json::Kind::Array) || rows->items.size() > 200 ||
        !is(first->get(L"rowsLimited"), Json::Kind::Boolean) || !is(first->get(L"columnsLimited"), Json::Kind::Boolean)) return false;
    t.rowsLimited = boolean(first->get(L"rowsLimited"));
    t.columnsLimited = boolean(first->get(L"columnsLimited"));
    for (const auto& col : cols->items) {
        if (!is(col.get(L"name"), Json::Kind::String) || !is(col.get(L"type"), Json::Kind::String) ||
            !optString(col, L"name", 120) || !optString(col, L"type", 120)) return false;
        t.columns.push_back({std::wstring(str(col.get(L"name"))), std::wstring(str(col.get(L"type")))});
    }
    for (const auto& row : rows->items) {
        if (!is(&row, Json::Kind::Array) || row.items.size() != t.columns.size()) return false;
        auto& cells = t.rows.emplace_back();
        for (const auto& cell : row.items) {
            if (cell.kind == Json::Kind::Null) cells.emplace_back();
            else if (cell.kind == Json::Kind::String && cell.text.size() <= 96)
                cells.push_back({SqliteCellKind::Text, cell.text, 0});
            else if (const auto count = integer(&cell))
                cells.push_back({SqliteCellKind::Blob, {}, *count});
            else return false;
        }
    }
    return true;
}

bool parseRequest(Json& json, HostProtocolRequest& out, const RequestScope& scope) {
    using Kind = Json::Kind;
    const auto* name = json.get(L"name");
    const auto size = integer(json.get(L"size"));
    if (!is(name, Kind::String) || name->text.empty() || !optString(json, L"name", 255) || !size) return false;
    for (const auto key : {L"zh", L"openable", L"locatable", L"truncated", L"editable", L"reloadable",
        L"sourceChanges", L"poster", L"pdfText", L"pdfTextPage"})
        if (!optBool(json, key)) return false;
    if (!optString(json, L"ext", 32) || !optString(json, L"encoding", 24) ||
        !optString(json, L"readOnlyReason", 100) || !optString(json, L"noticeDetail", 1000)) return false;
    constexpr View payloadKeys[] = {L"body", L"notebook", L"image", L"media", L"overview", L"sqlite", L"notice"};
    size_t forms = 0;
    for (const auto key : payloadKeys) forms += json.get(key) != nullptr;
    // Derived fields and original paths have no meaning in the public envelope.
    if (forms != 1 || json.get(L"graphviz") || json.get(L"notebookContent")) return false;
    out.name = name->text;
    out.size = *size;
    out.zh = boolean(json.get(L"zh"));
    out.openable = boolean(json.get(L"openable"));
    if (const auto* l = json.get(L"locatable")) out.locatable = l->boolean;
    out.truncated = boolean(json.get(L"truncated"));
    out.encoding = lower(str(json.get(L"encoding")));
    out.extension = lower(str(json.get(L"ext")));
    const auto dot = out.name.rfind(L'.');
    const auto suffix = dot == View::npos ? std::wstring{} : lower(View(out.name).substr(dot + 1));
    if (out.extension.empty()) out.extension = suffix;
    out.readOnlyReason = str(json.get(L"readOnlyReason"));
    out.noticeDetail = str(json.get(L"noticeDetail"));
    const auto* save = json.get(L"saveMode");
    if (save && str(save) != L"manual") return false;
    const auto format = json.get(L"bodyFormat");
    const bool editing = boolean(json.get(L"editable")) || save;
    out.reloadable = boolean(json.get(L"reloadable"));
    out.sourceChanges = boolean(json.get(L"sourceChanges"));
    if (out.sourceChanges && !out.reloadable) return false;
    if (const auto* nav = json.get(L"navigable")) {
        if (!is(nav, Kind::Object) || !is(nav->get(L"previous"), Kind::Boolean) || !is(nav->get(L"next"), Kind::Boolean))
            return false;
        out.navigatePrevious = boolean(nav->get(L"previous"));
        out.navigateNext = boolean(nav->get(L"next"));
    }
    if (const auto* child = json.get(L"childWindow")) {
        if (str(child) != L"markdown" && str(child) != L"folder") return false;
        out.childWindow = child->text;
    }
    if (auto* body = json.get(L"body")) {
        const bool graph = suffix == L"dot" || suffix == L"gv";
        const bool notebook = suffix == L"ipynb";
        if (!is(body, Kind::String) || utf8Size(body->text) > (graph ? 64 * 1024 : textBytes)) return false;
        if (format) {
            if (str(format) != L"office-markdown" || editing ||
                (suffix != L"docx" && suffix != L"xlsx" && suffix != L"pptx")) return false;
            out.officeMarkdown = true;
        }
        if ((graph || notebook) && (editing || json.get(L"textPaging") || json.get(L"visualSource"))) return false;
        if (notebook) {
            out.content = HostContent::Notebook;
            if (out.truncated || out.size > notebookBytes) out.notebook.emplace().noticeCode = L"notebook-limit";
            else {
                const auto& text = body->text;
                const auto n = static_cast<int>(text.size());
                const int len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), n, nullptr, 0, nullptr, nullptr);
                std::string utf8(static_cast<size_t>(len), '\0');
                if (len) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), n, utf8.data(), len, nullptr, nullptr);
                out.notebook = parseNotebook(utf8);
            }
        } else {
            out.body = std::move(body->text);
            const bool utf8 = out.encoding.empty() || out.encoding == L"utf-8" || out.encoding == L"utf-8-bom";
            if (!out.truncated && utf8 && out.readOnlyReason.empty() && !json.get(L"textPaging") && !json.get(L"visualSource")) {
                out.manualSave = save != nullptr;
                out.editable = editing;
            }
        }
    } else if (format || editing) {
        return false;
    } else if (const auto* notebook = json.get(L"notebook")) {
        if (!boolean(notebook) || suffix != L"ipynb" || out.truncated || !out.size || out.size > notebookBytes)
            return false;
        const auto f = openChecked(scope.directory + L"\\notebook.json", false);
        if (!f || !unlinked(f.get())) return false;
        const auto data = readInput(f.get(), notebookBytes, false);
        if (data.status != InputStatus::Ok || data.bytes.size() != out.size) return false;
        out.notebook = parseNotebook(data.bytes);
        out.content = HostContent::Notebook;
    } else if (const auto* image = json.get(L"image")) {
        auto& a = out.asset;
        const auto basename = str(image);
        if (!imageName(basename) || !dims(json, L"width", L"height", a.width, a.height, 1, 12000, 50000000))
            return false;
        a.basename = basename;
        const auto bytes = stagedSize(scope.root + a.basename);
        if (!bytes || *bytes > 32 * 1024 * 1024) return false;
        a.imageWidth = a.width; a.imageHeight = a.height;
        if ((json.get(L"imageWidth") || json.get(L"imageHeight")) &&
            !dims(json, L"imageWidth", L"imageHeight", a.imageWidth, a.imageHeight, 1, 2048, 3000000)) return false;
        if (a.imageWidth > a.width || a.imageHeight > a.height || a.imageWidth > 2048 || a.imageHeight > 2048 ||
            uint64_t{a.imageWidth} * a.imageHeight > 3000000) return false;
        a.poster = boolean(json.get(L"poster"));
        if (const auto* pages = json.get(L"pageCount")) {
            const auto count = integer(pages, 1, INT_MAX);
            if (!count || a.poster) return false;
            a.pageCount = static_cast<uint32_t>(*count);
        }
        if (const auto* page = json.get(L"page")) {
            const auto n = integer(page, 1, a.pageCount);
            if (!n) return false;
            a.page = static_cast<uint32_t>(*n);
        }
        out.content = HostContent::Image;
    } else if (const auto* media = json.get(L"media")) {
        const auto type = str(media->get(L"kind"));
        const auto basename = str(media->get(L"asset"));
        const auto duration = integer(media->get(L"durationMs"), 0, 604800000);
        auto& a = out.asset;
        a.video = type == L"video";
        if ((!a.video && type != L"audio") || !mediaName(basename, a.video) || !duration ||
            out.size < 16 || out.size > 128 * 1024 * 1024 ||
            !dims(*media, L"width", L"height", a.width, a.height, a.video ? 1 : 0, a.video ? 2048 : 0, 3000000))
            return false;
        a.basename = basename;
        if (stagedSize(scope.directory + L'\\' + a.basename) != out.size) return false;
        a.durationMs = *duration;
        out.content = HostContent::Media;
    } else if (const auto* overview = json.get(L"overview")) {
        if (!readOverview(*overview, out.overview.emplace())) return false;
        out.content = HostContent::Overview;
    } else if (const auto* sqlite = json.get(L"sqlite")) {
        if ((suffix != L"sqlite" && suffix != L"sqlite3" && suffix != L"db") ||
            !readSqlite(*sqlite, out.sqlite.emplace())) return false;
        out.content = HostContent::Sqlite;
    } else if (const auto* notice = json.get(L"notice")) {
        const auto kind = str(notice->get(L"kind"));
        if ((kind != L"unsupported" && kind != L"limit" && kind != L"failed") || !optString(*notice, L"code", 100))
            return false;
        out.noticeKind = kind;
        out.noticeCode = str(notice->get(L"code"));
        out.content = HostContent::Notice;
    }
    if (out.content != HostContent::Image && (json.get(L"page") || json.get(L"pageCount"))) return false;
    out.pdfText = boolean(json.get(L"pdfText"));
    out.pdfTextPage = boolean(json.get(L"pdfTextPage"));
    if ((out.pdfText || out.pdfTextPage) && !out.asset.page) return false;
    if (const auto* parts = json.get(L"sessionParts")) {
        const auto kind = str(parts->get(L"kind"));
        const auto gen = integer(parts->get(L"generation"), 1);
        const bool matches = (kind == L"sqlite" && out.sqlite) ||
            (kind == L"archive" && out.overview && out.overview->kind != L"folder") ||
            (kind == L"folder" && out.overview && out.overview->kind == L"folder") ||
            (kind == L"office" && out.officeMarkdown) || (kind == L"pdf" && out.asset.page) ||
            (kind == L"media" && out.content == HostContent::Media);
        if (integer(parts->get(L"version")) != 1 || str(parts->get(L"session")) != scope.session || !gen || !matches)
            return false;
        out.sessionParts = HostSessionParts{std::wstring(kind), *gen};
    }
    if (out.sqlite && out.sqlite->tables.size() > 1 && !out.sessionParts) return false;
    if ((out.childWindow == L"folder" && (!out.overview || out.overview->kind != L"folder")) ||
        (out.childWindow == L"markdown" && (out.content != HostContent::Text || out.officeMarkdown ||
            (suffix != L"md" && suffix != L"markdown" && out.extension != L"md" && out.extension != L"markdown") ||
            json.get(L"textPaging")))) out.childWindow.clear();
    return true;
}

} // namespace

namespace phase3_detail {
Input readLocalInput(const std::wstring& path, size_t maxBytes, bool prefix) {
    const auto full = normalizedPath(path, true);
    if (full.empty()) return {};
    const auto file = openChecked(full, false);
    return file ? readInput(file.get(), maxBytes, prefix) : Input{};
}
std::optional<std::wstring> decodeUtf8(std::string_view bytes) {
    if (bytes.empty()) return std::wstring{};
    if (bytes.size() > INT_MAX) return std::nullopt;
    const auto n = static_cast<int>(bytes.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), n, nullptr, 0);
    if (!length) return std::nullopt;
    std::wstring wide(static_cast<size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), n, wide.data(), length) != length)
        return std::nullopt;
    return wide;
}
size_t utf8Size(std::wstring_view text) {
    size_t size = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = text[i];
        if (high(c) && i + 1 < text.size() && low(text[i + 1])) { size += 4; ++i; }
        else size += c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
    }
    return size;
}
std::wstring clipText(std::wstring_view text, size_t units) {
    if (text.size() <= units) return std::wstring(text);
    if (!units) return {};
    size_t n = units - 1;
    if (n && high(text[n - 1])) --n;
    return std::wstring(text.substr(0, n)) + L'\u2026';
}

const Json* Json::get(std::wstring_view key) const {
    if (kind != Kind::Object) return nullptr;
    const auto i = std::lower_bound(keys.begin(), keys.end(), key);
    return i != keys.end() && *i == key ? &items[static_cast<size_t>(i - keys.begin())] : nullptr;
}
Json* Json::get(std::wstring_view key) {
    return const_cast<Json*>(std::as_const(*this).get(key));
}
std::optional<uint64_t> Json::uintValue() const {
    if (kind != Kind::Number || text.empty()) return std::nullopt;
    const bool minus = text.front() == L'-';
    const auto number = exactMagnitude(View(text).substr(minus ? 1 : 0), UINT64_MAX);
    return minus && number != 0 ? std::nullopt : number;
}
std::optional<int64_t> Json::intValue() const {
    if (kind != Kind::Number || text.empty()) return std::nullopt;
    const bool negative = text.front() == L'-';
    const uint64_t max = uint64_t{INT64_MAX} + (negative ? 1 : 0);
    const auto magnitude = exactMagnitude(View(text).substr(negative ? 1 : 0), max);
    if (!magnitude) return std::nullopt;
    if (*magnitude == uint64_t{INT64_MAX} + 1) return INT64_MIN;
    return negative ? -static_cast<int64_t>(*magnitude) : static_cast<int64_t>(*magnitude);
}
InputStatus parseJson(std::string_view utf8, Json& out, const CellVisitor& visit, CancelToken cancel) {
    const auto text = decodeUtf8(utf8);
    if (!text) return InputStatus::Invalid;
    try {
        out = JsonParser(*text, visit, cancel).parse();
        return InputStatus::Ok;
    } catch (InputStatus status) { return status; }
}
} // namespace phase3_detail

// Readiness only: the receiver must validate the manifest and staged assets itself.
HostRequestStatus probeHostManifest(const std::wstring& path) {
    auto scope = requestScope(path, {});
    if (!scope) return HostRequestStatus::InvalidPath;
    if (markerExists(*scope, L"cancelled")) return HostRequestStatus::Cancelled;
    const auto file = openChecked(scope->path, false);
    LARGE_INTEGER size{};
    if (!file || !unlinked(file.get()) || !GetFileSizeEx(file.get(), &size)) return HostRequestStatus::Unavailable;
    if (!size.QuadPart && markerExists(*scope, L"preparing")) return HostRequestStatus::Preparing;
    return HostRequestStatus::Accepted;
}

HostProtocolRequest readHostProtocolRequest(const std::wstring& path, const std::wstring& trustedRoot) {
    HostProtocolRequest out;
    auto scope = requestScope(path, trustedRoot);
    if (!scope) { out.status = HostRequestStatus::InvalidPath; return out; }
    out.requestPath = scope->path;
    out.session = scope->session;
    if (markerExists(*scope, L"cancelled")) { out.status = HostRequestStatus::Cancelled; return out; }
    const auto request = openChecked(scope->path, false);
    if (!request || !unlinked(request.get())) { out.status = HostRequestStatus::Unavailable; return out; }
    const auto data = readInput(request.get(), requestBytes, false);
    if (data.status == InputStatus::Unavailable) out.status = HostRequestStatus::Unavailable;
    else if (data.status == InputStatus::Limit) out.status = HostRequestStatus::Limit;
    else if (data.bytes.empty() && markerExists(*scope, L"preparing")) out.status = HostRequestStatus::Preparing;
    else {
        Json json;
        const auto status = parseJson(data.bytes, json);
        if (status == InputStatus::Limit) out.status = HostRequestStatus::Limit;
        else if (status == InputStatus::Ok && parseRequest(json, out, *scope)) out.status = HostRequestStatus::Accepted;
        else { // Do not return partially validated content or capabilities.
            const auto authority = std::move(out.requestPath);
            const auto session = std::move(out.session);
            out = {};
            out.requestPath = authority;
            out.session = session;
        }
    }
    return out;
}

bool writeHostProtocolMarker(const std::wstring& path, HostMarker marker, const std::wstring& trustedRoot) {
    constexpr const wchar_t* names[] = {L"presented", L"ready", L"closed", L"open", L"locate", L"failed", L"blocked"};
    const auto index = static_cast<size_t>(marker);
    if (index >= std::size(names)) return false;
    auto scope = requestScope(path, trustedRoot);
    if (!scope) return false;
    const auto request = openChecked(scope->path, false);
    if (!request || !unlinked(request.get())) return false;
    GUID id{};
    wchar_t suffix[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, ARRAYSIZE(suffix))) return false;
    const auto target = scope->directory + L'\\' + names[index];
    const auto temporary = target + L'.' + suffix + L".tmp";
    const Handle f(CreateFileW(temporary.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (f.get() == INVALID_HANDLE_VALUE || !f) return false;
    const auto publish = [&] {
        constexpr char ready[] = "dismiss-v1";
        DWORD written{};
        if (marker == HostMarker::Ready &&
            (!WriteFile(f.get(), ready, sizeof(ready) - 1, &written, nullptr) || written != sizeof(ready) - 1))
            return false;
        if (!FlushFileBuffers(f.get())) return false;
        const auto length = target.size() * sizeof(wchar_t);
        std::vector<std::byte> buffer(sizeof(FILE_RENAME_INFO) + length);
        auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
        info->ReplaceIfExists = TRUE;
        info->FileNameLength = static_cast<DWORD>(length);
        std::memcpy(info->FileName, target.data(), length);
        return SetFileInformationByHandle(f.get(), FileRenameInfo, info, static_cast<DWORD>(buffer.size())) != FALSE;
    };
    if (publish()) return true;
    FILE_DISPOSITION_INFO discard{TRUE};
    SetFileInformationByHandle(f.get(), FileDispositionInfo, &discard, sizeof(discard));
    return false;
}
} // namespace fp
