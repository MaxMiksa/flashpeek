#include "Phase3Models.h"

#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <type_traits>
#include <unordered_set>

namespace fp {
namespace {
using namespace phase3_detail;
struct Db;
struct Stmt;
constexpr int ok = 0, row = 100, done = 101, sqlNull = 5;
constexpr int openReadOnly = 1, openUri = 0x40, privateCache = 0x40000;
constexpr int selectOp = 21, readOp = 20, pragmaOp = 19, functionOp = 31, deny = 1;
constexpr size_t tableLimit = 128, rowLimit = 200, columnLimit = 16, identifierBytes = 4096;

template<class T> T resolve(HMODULE module, const char* name) {
    T function{};
    const auto address = GetProcAddress(module, name);
    static_assert(sizeof(address) == sizeof(function));
    std::memcpy(&function, &address, sizeof(function));
    if (!function) throw false;
    return function;
}
struct Unload { void operator()(std::remove_pointer_t<HMODULE>* h) const { FreeLibrary(h); } };

struct Api {
    std::unique_ptr<std::remove_pointer_t<HMODULE>, Unload> module;
#define FP_SQLITE(type, name) resolve<type>(module.get(), "sqlite3_" #name)
    Api() : module(LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {}
    int (*version)() = FP_SQLITE(int (*)(), libversion_number);
    int (*open)(const char*, Db**, int, const char*) = FP_SQLITE(int (*)(const char*, Db**, int, const char*), open_v2);
    int (*close)(Db*) = FP_SQLITE(int (*)(Db*), close_v2);
    int (*readonly)(Db*, const char*) = FP_SQLITE(int (*)(Db*, const char*), db_readonly);
    int (*extension)(Db*, int) = FP_SQLITE(int (*)(Db*, int), enable_load_extension);
    int (*config)(Db*, int, ...) = FP_SQLITE(int (*)(Db*, int, ...), db_config);
    int (*drop)(Db*, const char**) = FP_SQLITE(int (*)(Db*, const char**), drop_modules);
    int (*limit)(Db*, int, int) = FP_SQLITE(int (*)(Db*, int, int), limit);
    int (*authorizer)(Db*, int (*)(void*, int, const char*, const char*, const char*, const char*), void*) =
        FP_SQLITE(int (*)(Db*, int (*)(void*, int, const char*, const char*, const char*, const char*), void*), set_authorizer);
    void (*progress)(Db*, int, int (*)(void*), void*) =
        FP_SQLITE(void (*)(Db*, int, int (*)(void*), void*), progress_handler);
    int (*options)(const char*) = FP_SQLITE(int (*)(const char*), compileoption_used);
    int (*prepare)(Db*, const char*, int, unsigned, Stmt**, const char**) =
        FP_SQLITE(int (*)(Db*, const char*, int, unsigned, Stmt**, const char**), prepare_v3);
    int (*finalize)(Stmt*) = FP_SQLITE(int (*)(Stmt*), finalize);
    int (*step)(Stmt*) = FP_SQLITE(int (*)(Stmt*), step);
    int (*type)(Stmt*, int) = FP_SQLITE(int (*)(Stmt*, int), column_type);
    int (*bytes)(Stmt*, int) = FP_SQLITE(int (*)(Stmt*, int), column_bytes);
    int (*bytes16)(Stmt*, int) = FP_SQLITE(int (*)(Stmt*, int), column_bytes16);
    const unsigned char* (*text)(Stmt*, int) = FP_SQLITE(const unsigned char* (*)(Stmt*, int), column_text);
    const void* (*text16)(Stmt*, int) = FP_SQLITE(const void* (*)(Stmt*, int), column_text16);
    int64_t (*integer)(Stmt*, int) = FP_SQLITE(int64_t (*)(Stmt*, int), column_int64);
#undef FP_SQLITE
};
void need(bool condition) { if (!condition) throw false; }

struct Close { void operator()(void* h) const { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } };
using File = std::unique_ptr<void, Close>;

bool drivePath(std::wstring_view path) {
    if (path.size() < 4 || path[1] != L':' || path[2] != L'\\' ||
        path.find_first_of(L"/:*?\"<>|", 3) != path.npos) return false;
    wchar_t root[] = {path[0], L':', L'\\', 0};
    const auto type = GetDriveTypeW(root);
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK || type == DRIVE_CDROM;
}
std::wstring sourcePath(const std::wstring& path) {
    if (path.empty() || path.find(L'\0') != path.npos) return {};
    if (path.starts_with(L"\\\\?\\")) return drivePath(std::wstring_view(path).substr(4)) ? path : std::wstring{};
    const DWORD n = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (!n || n > 32762) return {};
    std::wstring out(n, L'\0');
    const auto len = GetFullPathNameW(path.c_str(), n, out.data(), nullptr);
    if (!len || len >= n) return {};
    out.resize(len);
    return drivePath(out) ? L"\\\\?\\" + out : std::wstring{};
}
std::string immutableUri(HANDLE file, std::vector<File>& parents) {
    BY_HANDLE_FILE_INFORMATION info{};
    constexpr DWORD skip = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE |
        FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    need(GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
        !(info.dwFileAttributes & skip) && info.nNumberOfLinks == 1);
    std::wstring path(32768, L'\0');
    auto n = GetFinalPathNameByHandleW(file, path.data(), static_cast<DWORD>(path.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    need(n && n < path.size());
    path.resize(n);
    need(path.starts_with(L"\\\\?\\") && drivePath(std::wstring_view(path).substr(4)));
    for (size_t end = 7; end != path.npos; end = path.find(L'\\', end == 7 ? end : end + 1)) {
        const auto parent = path.substr(0, end);
        File pin(CreateFileW(parent.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr));
        BY_HANDLE_FILE_INFORMATION directory{};
        need(pin && pin.get() != INVALID_HANDLE_VALUE && GetFileInformationByHandle(pin.get(), &directory) &&
            (directory.dwFileAttributes & (skip | FILE_ATTRIBUTE_DIRECTORY)) == FILE_ATTRIBUTE_DIRECTORY);
        parents.push_back(std::move(pin));
    }
    const File named(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr));
    BY_HANDLE_FILE_INFORMATION current{};
    need(named && named.get() != INVALID_HANDLE_VALUE && GetFileInformationByHandle(named.get(), &current) &&
        !(current.dwFileAttributes & skip) && current.nNumberOfLinks == 1 &&
        current.dwVolumeSerialNumber == info.dwVolumeSerialNumber &&
        current.nFileIndexHigh == info.nFileIndexHigh && current.nFileIndexLow == info.nFileIndexLow);
    // A pinned handle denies writers and renames for the entire read. Do not
    // ignore a journal/WAL (or allow SQLite to create or recover either one).
    for (const auto* suffix : {L"-journal", L"-wal", L"-shm"}) {
        need(GetFileAttributesW((path + suffix).c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND);
    }
    const auto first = path.find_first_of(L'\\', 7);
    for (auto i = first; i != path.npos; i = path.find(L'\\', i + 1))
        need(path[i - 1] != L'.' && path[i - 1] != L' ');
    need(path.back() != L'.' && path.back() != L' ');
    // Reopen via the same canonical drive path, never via a URI from the caller.
    const auto* wide = path.c_str() + 4;
    const int units = static_cast<int>(path.size() - 4);
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, units, nullptr, 0, nullptr, nullptr);
    need(length > 0);
    std::string bytes(static_cast<size_t>(length), '\0');
    need(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, units, bytes.data(), length, nullptr, nullptr) == length);
    constexpr std::string_view digits = "0123456789ABCDEF";
    std::string uri = "file:///" + bytes.substr(0, 2);
    for (const auto c : std::string_view(bytes).substr(2)) {
        const auto b = static_cast<unsigned char>(c);
        if (b == '\\') uri += '/';
        else if ((b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') ||
            b == '.' || b == '-' || b == '_' || b == '~') uri += c;
        else { uri += '%'; uri += digits[b >> 4]; uri += digits[b & 15]; }
    }
    return uri + "?mode=ro&immutable=1";
}
std::string quote(std::string_view id) {
    std::string escaped(1, '"');
    for (const auto c : id) { if (c == '"') escaped += '"'; escaped += c; }
    escaped += '"';
    return escaped;
}
std::string fold(std::string id) {
    for (auto& ch : id) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return id;
}
std::wstring label(std::wstring_view s) {
    auto name = clipText(s, 120);
    for (auto& c : name) if (c < 32 || (c >= 0x7f && c <= 0x9f)) c = L' ';
    return name;
}

class Reader {
    struct Finalize { const Api* api; void operator()(Stmt* s) const { api->finalize(s); } };
    using Statement = std::unique_ptr<Stmt, Finalize>;
public:
    Reader(const Api& api, CancelToken cancel) : a_(api), cancel_(cancel) {}
    ~Reader() { if (db_) a_.close(db_); }
    void open(const std::string& uri) {
        need(a_.version() >= 3037000 &&
            a_.open(uri.c_str(), &db_, openReadOnly | openUri | privateCache, nullptr) == ok &&
            a_.readonly(db_, "main") == 1);
        a_.progress(db_, 512, progress, this);
        need(a_.extension(db_, 0) == ok);
        config(1005, 0); // ENABLE_LOAD_EXTENSION
        config(1003, 0); // ENABLE_TRIGGER
        config(1015, 0); // ENABLE_VIEW
        config(1010, 1); // DEFENSIVE
        config(1013, 0); config(1014, 0); // Disable double-quoted string fallback.
        config(1017, 0); // TRUSTED_SCHEMA
        need(a_.drop(db_, nullptr) == ok &&
            (a_.options("TEMP_STORE=1") || a_.options("TEMP_STORE=2") || a_.options("TEMP_STORE=3")));
        a_.limit(db_, 0, 8 * 1024 * 1024); // Max record/value size.
        a_.limit(db_, 1, 256 * 1024);
        a_.limit(db_, 2, 512);
        a_.limit(db_, 3, 48);
        a_.limit(db_, 5, 32768);
        a_.limit(db_, 7, 0); // Attached databases.
        a_.limit(db_, 11, 0); // Worker threads.
        need(a_.authorizer(db_, authorize, this) == ok);
        setting("temp_store", "MEMORY");
        setting("mmap_size", "0");
        setting("cache_size", "-1024");
        setting("query_only", "ON");
    }
    std::vector<std::string> list(SqlitePreview& out) {
        // Bound schema traversal before table_list enumerates the whole catalog.
        table_ = "sqlite_master";
        fields_ = {"name"};
        {
            const auto s = prepare("SELECT name FROM main.sqlite_master NOT INDEXED LIMIT 2049");
            size_t total = 0, count = 0;
            while (next(s)) {
                const auto bytes = a_.bytes(s.get(), 0);
                need(bytes >= 0 && bytes <= static_cast<int>(identifierBytes) && ++count <= 2048);
                total += static_cast<size_t>(bytes);
                need(total <= 512 * 1024);
            }
        }
        table_.clear();
        pragma_ = "table_list";
        std::unordered_set<std::string> ordinary, virtuals;
        {
            auto s = prepare("PRAGMA main.table_list");
            while (next(s)) {
                auto id = identifier(s.get(), 1);
                const auto kind = identifier(s.get(), 2);
                const auto lower = fold(id);
                if (kind == "virtual") virtuals.insert(lower);
                else if (kind == "table" && !lower.starts_with("sqlite_")) ordinary.insert(std::move(id));
            }
        }
        pragma_.clear();
        table_ = "sqlite_master";
        fields_ = {"name", "type"};
        auto s = prepare("SELECT name FROM main.sqlite_master NOT INDEXED WHERE type='table' ORDER BY name COLLATE BINARY");
        std::vector<std::string> names;
        while (next(s)) {
            auto name = identifier(s.get(), 0);
            if (!ordinary.contains(name)) continue;
            if (!virtuals.empty()) {
                auto lower = fold(name);
                bool shadow = false;
                for (auto p = lower.find('_'); p != lower.npos; p = lower.find('_', p + 1)) {
                    if (virtuals.contains(lower.substr(0, p))) { shadow = true; break; }
                }
                if (shadow) continue;
            }
            if (names.size() == tableLimit) { out.tablesLimited = true; break; }
            const auto wide = decodeUtf8(name);
            need(wide.has_value());
            out.tables.push_back(label(*wide));
            names.push_back(std::move(name));
        }
        return names;
    }
    SqliteTable read(const std::string& name) {
        SqliteTable table;
        table_.clear();
        fields_.clear();
        pragma_ = "table_xinfo";
        arg_ = name;
        {
            auto s = prepare("PRAGMA main.table_xinfo(" + quote(name) + ")");
            while (next(s)) {
                // Do not evaluate hidden or generated expressions from the schema.
                if (a_.integer(s.get(), 6) != 0 || fields_.size() == columnLimit) { table.columnsLimited = true; continue; }
                auto id = identifier(s.get(), 1);
                const auto wide = decodeUtf8(id);
                need(wide.has_value());
                table.columns.push_back({label(*wide), label(wideText(s.get(), 2, 120))});
                fields_.push_back(std::move(id));
            }
        }
        need(!fields_.empty());
        pragma_.clear(); arg_.clear(); table_ = name;
        std::string sql = "SELECT ";
        for (size_t i = 0; i < fields_.size(); ++i) {
            if (i) sql += ',';
            const auto col = "t." + quote(fields_[i]);
            const auto blob = "typeof(" + col + ")='blob'";
            sql += "CASE WHEN " + blob + " THEN length(" + col + ") WHEN typeof(" + col +
                ")='text' THEN substr(" + col + ",1,97) ELSE " + col + " END," + blob;
        }
        const auto from = " FROM main." + quote(name) + " AS t NOT INDEXED";
        {
            auto s = prepare(sql + from + " LIMIT 201");
            while (next(s)) {
                if (table.rows.size() == rowLimit) { table.rowsLimited = true; break; }
                auto& values = table.rows.emplace_back();
                for (size_t i = 0; i < fields_.size(); ++i) {
                    const int column = static_cast<int>(i * 2);
                    if (a_.integer(s.get(), column + 1)) {
                        const auto bytes = a_.integer(s.get(), column);
                        need(bytes >= 0);
                        values.push_back({SqliteCellKind::Blob, {}, static_cast<uint64_t>(bytes)});
                    } else if (a_.type(s.get(), column) == sqlNull) values.emplace_back();
                    else values.push_back({SqliteCellKind::Text, wideText(s.get(), column, 96), 0});
                }
            }
        }
        return table;
    }
private:
    static int progress(void* self) {
        const auto& reader = *static_cast<const Reader*>(self);
        return (reader.cancel_ && reader.cancel_->load()) || GetTickCount64() - reader.start_ >= 2000;
    }
    static int authorize(void* self, int action, const char* a, const char* b, const char* db, const char* source) {
        const auto& c = *static_cast<const Reader*>(self);
        if (source || progress(self)) return deny;
        if (action == pragmaOp && !c.pragma_.empty() && db && std::string_view(db) == "main" &&
            a && c.pragma_ == a && (b ? c.arg_ == b && !c.arg_.empty() : c.arg_.empty())) return ok;
        if (c.table_.empty()) return deny;
        if (action == selectOp) return ok;
        if (action == readOp && db && std::string_view(db) == "main" && a && b && c.table_ == a &&
            std::find(c.fields_.begin(), c.fields_.end(), std::string_view(b)) != c.fields_.end()) return ok;
        if (action == functionOp && b && c.table_ != "sqlite_master" &&
            (std::string_view(b) == "length" || std::string_view(b) == "typeof" || std::string_view(b) == "substr")) return ok;
        return deny;
    }
    void config(int op, int val) {
        int actual = -1;
        need(a_.config(db_, op, val, &actual) == ok && actual == val);
    }
    void setting(const char* name, const char* value) {
        pragma_ = name; arg_ = value;
        auto s = prepare("PRAGMA main." + pragma_ + "=" + arg_);
        while (next(s)) {}
        pragma_.clear(); arg_.clear();
    }
    Statement prepare(std::string_view sql) {
        need(!progress(this));
        Stmt* s = nullptr;
        const auto code = a_.prepare(db_, sql.data(), static_cast<int>(sql.size()), 4, &s, nullptr); // NO_VTAB
        Statement result(s, Finalize{&a_});
        need(code == ok && result);
        return result;
    }
    bool next(const Statement& s) {
        need(!progress(this));
        const auto code = a_.step(s.get());
        need(code == row || code == done);
        return code == row;
    }
    std::string identifier(Stmt* s, int col) {
        const auto* raw = a_.text(s, col);
        const auto n = a_.bytes(s, col);
        need(raw && n > 0 && n <= static_cast<int>(identifierBytes) && !std::memchr(raw, 0, static_cast<size_t>(n)));
        return {reinterpret_cast<const char*>(raw), static_cast<size_t>(n)};
    }
    std::wstring wideText(Stmt* s, int col, size_t cap) {
        const auto* ptr = static_cast<const wchar_t*>(a_.text16(s, col));
        const int bytes = a_.bytes16(s, col);
        need(bytes >= 0 && !(bytes % 2) && (ptr || !bytes));
        if (!ptr || !bytes) return {};
        auto value = clipText(std::wstring_view(ptr, static_cast<size_t>(bytes) / 2), cap);
        // SQLite permits arbitrary UTF-16 in a stored text value.
        for (size_t i = 0; i < value.size(); ++i) {
            const auto c = value[i];
            if (c >= 0xd800 && c <= 0xdbff) {
                if (i + 1 < value.size() && value[i + 1] >= 0xdc00 && value[i + 1] <= 0xdfff) ++i;
                else value[i] = L'\uFFFD';
            } else if (c >= 0xdc00 && c <= 0xdfff) value[i] = L'\uFFFD';
        }
        return value;
    }
    const Api& a_;
    CancelToken cancel_;
    Db* db_ = nullptr;
    const ULONGLONG start_ = GetTickCount64();
    std::string table_, pragma_, arg_;
    std::vector<std::string> fields_;
};
} // namespace

SqlitePreview readSqlitePreview(const std::wstring& path, size_t tableIndex, CancelToken cancel) {
    SqlitePreview out;
    try {
        need(!cancel || !cancel->load());
        const auto name = sourcePath(path);
        need(!name.empty());
        const File file(CreateFileW(name.c_str(), GENERIC_READ,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr));
        need(file && file.get() != INVALID_HANDLE_VALUE);
        BY_HANDLE_FILE_INFORMATION info{};
        constexpr DWORD unavailable = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE |
            FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
        need(GetFileType(file.get()) == FILE_TYPE_DISK && GetFileInformationByHandle(file.get(), &info) &&
            !(info.dwFileAttributes & unavailable));
        std::array<uint8_t, 100> header{};
        DWORD got = 0;
        need(ReadFile(file.get(), header.data(), static_cast<DWORD>(header.size()), &got, nullptr) != FALSE);
        if (got < 16 || std::memcmp(header.data(), "SQLite format 3\0", 16) != 0) {
            out.noticeCode = L"unsupported-type";
            return out;
        }
        uint32_t page = (uint32_t{header[16]} << 8) | header[17];
        if (page == 1) page = 65536;
        const auto length = (uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow;
        need(got == header.size() && (header[18] == 1 || header[18] == 2) && header[19] == header[18] &&
            page >= 512 && !(page & (page - 1)) && length % page == 0);
        std::vector<File> parents;
        const auto uri = immutableUri(file.get(), parents);
        static const Api api;
        Reader reader(api, cancel);
        reader.open(uri);
        // Cache only validated identifiers, never a connection or a lock on the source.
        struct Key {
            std::string uri;
            DWORD volume, high, low;
            uint64_t bytes;
            LONGLONG write, change;
            std::array<uint8_t, 100> header;
            bool operator==(const Key&) const = default;
        };
        struct Catalog {
            Key key;
            std::vector<std::string> names;
            std::vector<std::wstring> labels;
            bool limited;
        };
        static std::mutex gate;
        static std::shared_ptr<const Catalog> cached;
        FILE_BASIC_INFO basic{};
        const bool reusable = GetFileInformationByHandleEx(file.get(), FileBasicInfo, &basic, sizeof(basic)) &&
            basic.ChangeTime.QuadPart && (info.nFileIndexHigh || info.nFileIndexLow);
        Key key{uri, info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow, length,
            basic.LastWriteTime.QuadPart, basic.ChangeTime.QuadPart, header};
        std::shared_ptr<const Catalog> catalog;
        if (reusable) {
            std::lock_guard lock(gate);
            if (cached && cached->key == key) catalog = cached;
        }
        if (catalog) {
            out.catalogReused = true;
            out.tables = catalog->labels;
            out.tablesLimited = catalog->limited;
        } else {
            auto ids = reader.list(out);
            catalog = std::make_shared<Catalog>(Catalog{std::move(key), std::move(ids), out.tables, out.tablesLimited});
            if (reusable) {
                std::lock_guard lock(gate);
                cached = catalog;
            }
        }
        const auto& names = catalog->names;
        if (!names.empty() || tableIndex) {
            need(tableIndex < names.size());
            out.table = reader.read(names[tableIndex]);
        }
    } catch (bool) {
        out = {};
        out.noticeCode = L"sqlite-unavailable";
    }
    return out;
}
} // namespace fp
