#include "PreviewModel.h"

#include <shlwapi.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace fp {
namespace {
using Bytes = std::span<const uint8_t>;
constexpr DWORD unavailable = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE |
    FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
constexpr uint32_t folderLimit = 5000;
constexpr size_t catalogLimit = 50000, headerBudget = 8 * 1024 * 1024;
constexpr auto u64Max = (std::numeric_limits<uint64_t>::max)();

template<BOOL (WINAPI* Close)(HANDLE)> class Handle {
public:
    explicit Handle(HANDLE value = INVALID_HANDLE_VALUE) : value_(value) {}
    ~Handle() { if (*this) Close(value_); }
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, INVALID_HANDLE_VALUE)) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const { return value_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const { return value_; }
private:
    HANDLE value_;
};
using FileHandle = Handle<CloseHandle>;
using FindHandle = Handle<FindClose>;

uint64_t pair32(uint32_t high, uint32_t low) { return (uint64_t{high} << 32) | low; }
int64_t unixMs(FILETIME time) {
    if (!time.dwHighDateTime && !time.dwLowDateTime) return 0;
    return static_cast<int64_t>(pair32(time.dwHighDateTime, time.dwLowDateTime) / 10000) - 11644473600000LL;
}
int64_t dosMs(uint16_t date, uint16_t time) {
    FILETIME local{}, utc{};
    return DosDateTimeToFileTime(date, time, &local) && LocalFileTimeToFileTime(&local, &utc) ? unixMs(utc) : 0;
}
void addBytes(uint64_t& sum, uint64_t value, OverviewDocument& doc) {
    if (value > u64Max - sum) { sum = u64Max; doc.truncated = true; }
    else sum += value;
}
void count(OverviewDocument& doc, const OverviewEntry& entry) {
    if (entry.isDirectory) ++doc.folders;
    else ++doc.files;
    addBytes(doc.totalBytes, entry.size, doc);
    addBytes(doc.packedBytes, entry.packedSize, doc);
}
void addArchive(OverviewDocument& doc, OverviewEntry entry, uint32_t limit) {
    count(doc, entry);
    if (doc.entries.size() < limit) doc.entries.push_back(std::move(entry));
    else doc.listLimited = true;
}

bool naturalBefore(const OverviewEntry& a, const OverviewEntry& b) {
    if (a.isDirectory != b.isDirectory) return a.isDirectory;
    const int cmp = StrCmpLogicalW(a.name.c_str(), b.name.c_str());
    return cmp ? cmp < 0 : a.name < b.name;
}

std::wstring fullPath(const std::wstring& input) {
    if (input.empty() || input.find(L'\0') != std::wstring::npos || input.starts_with(L"\\\\.\\")) return {};
    if (input.starts_with(L"\\\\?\\")) return input;
    const DWORD length = GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
    if (!length || length > 32767) return {};
    std::wstring name(length, L'\0');
    const DWORD used = GetFullPathNameW(input.c_str(), length, name.data(), nullptr);
    if (!used || used >= length) return {};
    name.resize(used);
    if (name.starts_with(L"\\\\")) return L"\\\\?\\UNC\\" + name.substr(2);
    return L"\\\\?\\" + name;
}
size_t rootLength(const std::wstring& path) {
    if (path.starts_with(L"\\\\?\\UNC\\")) {
        const auto serverEnd = path.find(L'\\', 8);
        if (serverEnd == std::wstring::npos || serverEnd == 8 || serverEnd + 1 == path.size()) return 0;
        const auto shareEnd = path.find(L'\\', serverEnd + 1);
        return shareEnd == std::wstring::npos ? path.size() : shareEnd + 1;
    }
    if (path.size() >= 7 && path[5] == L':' && path[6] == L'\\' &&
        ((path[4] >= L'A' && path[4] <= L'Z') || (path[4] >= L'a' && path[4] <= L'z'))) return 7;
    return 0;
}
bool plainComponents(std::wstring_view path, size_t from) {
    if (path.find_first_of(L"/:*?\"<>|", from) != std::wstring_view::npos) return false;
    while (from < path.size()) {
        const auto end = path.find(L'\\', from);
        const auto part = path.substr(from, end == std::wstring_view::npos ? end : end - from);
        if (part.empty() || part == L"." || part == L"..") return false;
        if (end == std::wstring_view::npos) break;
        from = end + 1;
    }
    return true;
}
std::wstring childPath(const std::wstring& path, const wchar_t* name) {
    return path.back() == L'\\' ? path + name : path + L'\\' + name;
}
FileHandle pinDir(const std::wstring& path) {
    // No write/delete sharing: a directory cannot turn into a reparse point
    // between the attribute check and the path-based FindFirstFileExW call.
    FileHandle handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL |
        FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (handle && GetFileInformationByHandle(handle.get(), &info) &&
        (info.dwFileAttributes & (unavailable | FILE_ATTRIBUTE_DIRECTORY)) == FILE_ATTRIBUTE_DIRECTORY) return handle;
    return FileHandle{};
}

struct FolderFrame {
    explicit FolderFrame(std::wstring name) : path(std::move(name)), pin(pinDir(path)) {}
    std::wstring path;
    FileHandle pin;
    WIN32_FIND_DATAW item{};
    FindHandle find{pin ? FindFirstFileExW(childPath(path, L"*").c_str(), FindExInfoBasic, &item,
        FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH) : INVALID_HANDLE_VALUE};
    DWORD error = find ? ERROR_SUCCESS : (pin ? GetLastError() : ERROR_ACCESS_DENIED);
    bool first = true;
    bool next() {
        if (!find) return false;
        for (;;) {
            if (!std::exchange(first, false) && !FindNextFileW(find.get(), &item)) {
                error = GetLastError();
                return false;
            }
            if (std::wcscmp(item.cFileName, L".") && std::wcscmp(item.cFileName, L"..")) return true;
        }
    }
    bool failed() const {
        return error != ERROR_SUCCESS && error != ERROR_FILE_NOT_FOUND && error != ERROR_NO_MORE_FILES;
    }
};

OverviewEntry folderEntry(const WIN32_FIND_DATAW& item) {
    const bool dir = (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return {item.cFileName, dir, false,
        dir ? 0 : pair32(item.nFileSizeHigh, item.nFileSizeLow), 0, unixMs(item.ftLastWriteTime)};
}

class ArchiveFile {
public:
    explicit ArchiveFile(const std::wstring& path) {
        // Accept only regular files and never ask a placeholder to recall data.
        const auto root = rootLength(path);
        if (!root || !plainComponents(path, root)) return;
        FileHandle opened(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if (!opened || GetFileType(opened.get()) != FILE_TYPE_DISK ||
            !GetFileInformationByHandle(opened.get(), &info) ||
            (info.dwFileAttributes & (unavailable | FILE_ATTRIBUTE_DIRECTORY))) return;
        size = pair32(info.nFileSizeHigh, info.nFileSizeLow);
        handle.emplace(std::move(opened));
    }
    bool read(uint64_t at, std::span<uint8_t> out) {
        if (!handle || at > size || out.size() > size - at) return false;
        if (out.empty()) return true;
        LARGE_INTEGER offset{};
        offset.QuadPart = static_cast<LONGLONG>(at);
        if (pos != at && !SetFilePointerEx(handle->get(), offset, nullptr, FILE_BEGIN)) return false;
        DWORD got{};
        const auto requested = static_cast<DWORD>(out.size());
        const bool ok = ReadFile(handle->get(), out.data(), requested, &got, nullptr) && got == requested;
        pos = ok ? at + got : u64Max;
        return ok;
    }
    std::optional<FileHandle> handle;
    uint64_t size = 0;
private:
    uint64_t pos = 0;
};

uint16_t u16(Bytes b, size_t at) {
    return static_cast<uint16_t>(b[at] | (uint32_t{b[at + 1]} << 8));
}
uint32_t u32(Bytes b, size_t at) { return u16(b, at) | (uint32_t{u16(b, at + 2)} << 16); }
uint64_t u64(Bytes b, size_t at) { return pair32(u32(b, at + 4), u32(b, at)); }

std::wstring decode(Bytes raw, UINT cp = CP_UTF8) {
    if (raw.empty()) return {};
    const auto* data = reinterpret_cast<const char*>(raw.data());
    const auto size = static_cast<int>(raw.size());
    const auto flags = cp == CP_UTF8 || cp == 936 ? MB_ERR_INVALID_CHARS : 0u;
    const int n = MultiByteToWideChar(cp, flags, data, size, nullptr, 0);
    if (!n) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    if (!MultiByteToWideChar(cp, flags, data, size, out.data(), n)) return {};
    return out;
}
bool highSurrogate(wchar_t c) { return c >= 0xd800 && c <= 0xdbff; }
bool lowSurrogate(wchar_t c) { return c >= 0xdc00 && c <= 0xdfff; }
std::wstring displayName(std::wstring name) {
    const bool shortened = name.size() > 255;
    if (shortened) name.resize(highSurrogate(name[254]) ? 254 : 255);
    for (size_t i = 0; i < name.size(); ++i) {
        auto& c = name[i];
        if (highSurrogate(c) && i + 1 < name.size() && lowSurrogate(name[i + 1])) {
            ++i;
        } else if (highSurrogate(c) || lowSurrogate(c) || c < 32 || (c >= 0x7f && c <= 0x9f) ||
            c == 0xad || c == 0x061c || c == 0x180e || (c >= 0x200b && c <= 0x200f) ||
            (c >= 0x2028 && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) || c == 0xfeff ||
            (c >= 0xfff9 && c <= 0xfffb)) c = L'\uFFFD';
    }
    if (shortened) name += L'\u2026';
    return name;
}
std::wstring zipName(Bytes name, bool utf8) {
    if (utf8) return decode(name);
    const auto oem = GetOEMCP();
    if (oem != 936 && oem != 950 && std::any_of(name.begin(), name.end(), [](uint8_t b) { return b >= 128; })) {
        auto chinese = decode(name, 936);
        const auto han = std::count_if(chinese.begin(), chinese.end(), [](wchar_t c) { return c >= 0x3400 && c <= 0x9fff; });
        if (han >= 2 || (han == 1 && name.size() == chinese.size() + 1)) return chinese;
    }
    return decode(name, oem);
}

bool zip64Entry(Bytes extra, bool longSize, bool longPacked, bool longOffset, bool longDisk,
    uint64_t& size, uint64_t& packed, uint64_t& offset) {
    for (size_t pos = 0; extra.size() - pos >= 4;) {
        const auto type = u16(extra, pos);
        const auto length = u16(extra, pos + 2);
        pos += 4;
        if (length > extra.size() - pos) return false;
        if (type == 1) {
            const auto data = extra.subspan(pos, length);
            size_t cursor = 0;
            const auto field = [&](bool needed, uint64_t& value) {
                if (!needed) return true;
                if (data.size() - cursor < 8) return false;
                value = u64(data, cursor);
                cursor += 8;
                return true;
            };
            return field(longSize, size) && field(longPacked, packed) && field(longOffset, offset) &&
                (!longDisk || (data.size() - cursor >= 4 && u32(data, cursor) == 0));
        }
        pos += length;
    }
    return false;
}

bool scanZip(ArchiveFile& file, OverviewDocument& doc, uint32_t limit) {
    const auto started = GetTickCount64();
    const auto tailSize = static_cast<size_t>(std::min<uint64_t>(file.size, 65535 + 22));
    if (tailSize < 22) return false;
    std::vector<uint8_t> tail(tailSize);
    const auto tailAt = file.size - tailSize;
    if (!file.read(tailAt, tail)) return false;
    size_t end = tailSize - 22;
    while (u32(tail, end) != 0x06054b50) {
        if (!end) return false;
        --end;
    }
    if (tailSize - end - 22 != u16(tail, end + 20) || u16(tail, end + 4) || u16(tail, end + 6) ||
        u16(tail, end + 8) != u16(tail, end + 10)) return false;
    for (size_t i = end + 1; i + 4 <= tailSize; ++i) if (u32(tail, i) == 0x06054b50) return false;
    uint64_t records = u16(tail, end + 10), bytes = u32(tail, end + 12), offset = u32(tail, end + 16);
    uint64_t boundary = tailAt + end;
    // Some writers emit ZIP64 records without saturating the legacy fields.
    // A normal CD ends at the legacy EOCD, so don't probe for a locator there.
    if (records == 0xffff || bytes == UINT32_MAX || offset == UINT32_MAX ||
        (offset <= boundary && bytes != boundary - offset)) {
        std::array<uint8_t, 20> locator{};
        if (boundary < 76 || !file.read(boundary - locator.size(), locator) ||
            u32(locator, 0) != 0x07064b50 || u32(locator, 4) || u32(locator, 16) != 1) return false;
        const auto at = u64(locator, 8);
        std::array<uint8_t, 56> record{};
        if (at > boundary - 76 || !file.read(at, record) || u32(record, 0) != 0x06064b50 ||
            u64(record, 4) != boundary - 32 - at || u32(record, 16) || u32(record, 20) ||
            u64(record, 24) != u64(record, 32)) return false;
        if ((records != 0xffff && records != u64(record, 32)) ||
            (bytes != UINT32_MAX && bytes != u64(record, 40)) ||
            (offset != UINT32_MAX && offset != u64(record, 48))) return false;
        records = u64(record, 32);
        bytes = u64(record, 40);
        offset = u64(record, 48);
        boundary = at;
    }
    if (bytes > headerBudget || records > catalogLimit || offset > boundary || bytes != boundary - offset) return false;
    std::vector<uint8_t> directory(static_cast<size_t>(bytes));
    if (!file.read(offset, directory)) return false;
    const Bytes data(directory);
    size_t pos = 0;
    for (uint64_t i = 0; i < records; ++i) {
        if ((i & 63) == 0 && GetTickCount64() - started >= 2000) { doc.timedOut = true; return false; }
        if (data.size() - pos < 46) return false;
        const auto h = data.subspan(pos, 46);
        if (u32(h, 0) != 0x02014b50) return false;
        const auto nameLen = u16(h, 28), extraLen = u16(h, 30), commentLen = u16(h, 32), disk = u16(h, 34);
        pos += 46;
        const auto variable = size_t{nameLen} + extraLen + commentLen;
        if (!nameLen || variable > data.size() - pos || (disk != 0 && disk != 0xffff)) return false;
        const auto raw = data.subspan(pos, nameLen);
        const auto flags = u16(h, 8);
        const auto attrs = u32(h, 38);
        uint64_t size = u32(h, 24), packed = u32(h, 20), local = u32(h, 42);
        if ((size == UINT32_MAX || packed == UINT32_MAX || local == UINT32_MAX || disk == 0xffff) &&
            !zip64Entry(data.subspan(pos + nameLen, extraLen), size == UINT32_MAX, packed == UINT32_MAX,
                local == UINT32_MAX, disk == 0xffff, size, packed, local)) return false;
        if (local > offset || offset - local < 30 || packed > offset - local - 30) return false;
        const bool folder = raw.back() == '/' || raw.back() == '\\' || (attrs & 0x10) || (attrs >> 28) == 4;
        std::wstring name;
        int64_t modified = 0;
        if (doc.entries.size() < limit) {
            name = zipName(raw, (flags & 0x800) != 0);
            if (name.empty()) return false;
            modified = dosMs(u16(h, 14), u16(h, 12));
        }
        addArchive(doc, {displayName(std::move(name)), folder, (flags & 0x41) != 0, size, packed,
            modified}, limit);
        pos += variable;
    }
    return pos == data.size();
}

constexpr auto crcLookup() {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < table.size(); ++i) {
        uint32_t c = i;
        for (unsigned bit = 0; bit < 8; ++bit) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
        table[i] = c;
    }
    return table;
}
constexpr auto crcTable = crcLookup();
uint32_t crc32(Bytes bytes) {
    uint32_t crc = UINT32_MAX;
    for (auto b : bytes) crc = crcTable[(crc ^ b) & 0xff] ^ (crc >> 8);
    return ~crc;
}

std::wstring rar4Name(Bytes bytes, bool unicode) {
    if (!unicode) return decode(bytes, CP_OEMCP);
    const auto zero = std::find(bytes.begin(), bytes.end(), 0);
    if (zero == bytes.end()) return decode(bytes);
    const auto prefix = static_cast<size_t>(zero - bytes.begin());
    size_t p = prefix + 1;
    if (p == bytes.size()) return decode(bytes.first(prefix), CP_OEMCP);
    const uint32_t high = uint32_t{bytes[p++]} << 8;
    unsigned left = 0, flags = 0;
    std::wstring name;
    while (p < bytes.size() && name.size() < 256) {
        if (!left) { flags = bytes[p++]; left = 4; }
        const auto mode = (flags >> (2 * --left)) & 3;
        if (p == bytes.size()) return {};
        const auto value = bytes[p++];
        if (mode == 0) name += static_cast<wchar_t>(value);
        else if (mode == 1) name += static_cast<wchar_t>(high | value);
        else if (mode == 2) {
            if (p == bytes.size()) return {};
            name += static_cast<wchar_t>(value | (uint32_t{bytes[p++]} << 8));
        } else {
            const size_t n = (value & 127u) + 2u;
            const bool correction = (value & 128) != 0;
            if (name.size() > prefix || n > prefix - name.size() || (correction && p == bytes.size())) return {};
            const unsigned adjustment = correction ? bytes[p++] : 0;
            for (size_t i = 0; i < n && name.size() < 256; ++i)
                name += static_cast<wchar_t>((correction ? high : 0) | ((bytes[name.size()] + adjustment) & 255));
        }
    }
    return name;
}

bool scanRar4(ArchiveFile& file, OverviewDocument& doc, uint32_t limit) {
    uint64_t pos = 7;
    size_t headerBytes = 0;
    const auto started = GetTickCount64();
    std::vector<uint8_t> header;
    for (size_t i = 0; pos < file.size; ++i) {
        if (i == catalogLimit || GetTickCount64() - started >= 600) {
            doc.timedOut = i != catalogLimit;
            return false;
        }
        std::array<uint8_t, 7> fixed{};
        if (!file.read(pos, fixed)) return false;
        const auto type = fixed[2];
        const auto flags = u16(fixed, 3), size = u16(fixed, 5);
        if (size < 7 || (i == 0) != (type == 0x73) || size > headerBudget - headerBytes) return false;
        header.resize(size);
        std::copy(fixed.begin(), fixed.end(), header.begin());
        if (!file.read(pos + fixed.size(), std::span(header).subspan(fixed.size()))) return false;
        const Bytes h(header);
        if (u16(h, 0) != (crc32(h.subspan(2)) & 0xffff)) return false;
        headerBytes += size;
        pos += size;
        uint64_t packed = 0;
        if (flags & 0x8000) {
            if (size < 11) return false;
            packed = u32(h, 7);
        }
        if (type == 0x73) {
            if (size < 13 || packed) return false;
            if (flags & 0x80) return false; // Encrypted catalog: no rows can be read.
            doc.truncated |= (flags & 1) != 0;
        } else if (type == 0x74 || type == 0x7a) {
            const bool large = (flags & 0x100) != 0;
            const size_t nameAt = large ? 40 : 32;
            if (size < nameAt) return false;
            const auto nameLen = u16(h, 26);
            if (!nameLen || nameLen > size - nameAt) return false;
            packed = pair32(large ? u32(h, 32) : 0, u32(h, 7));
            if (packed > file.size - pos) return false;
            if (type == 0x74) {
                auto unpacked = pair32(large ? u32(h, 36) : 0, u32(h, 11));
                if ((!large && unpacked == UINT32_MAX) || unpacked == u64Max) { unpacked = 0; doc.truncated = true; }
                const auto attrs = u32(h, 28);
                const bool isDir = (flags & 0xe0) == 0xe0 ||
                    (h[15] <= 2 ? (attrs & 0x10) != 0 : (attrs & 0xf000) == 0x4000);
                std::wstring name;
                if (doc.entries.size() < limit) {
                    name = rar4Name(h.subspan(nameAt, nameLen), (flags & 0x200) != 0);
                    if (name.empty()) return false;
                    std::replace(name.begin(), name.end(), L'\\', L'/');
                }
                doc.truncated |= (flags & 3) != 0;
                addArchive(doc, {displayName(std::move(name)), isDir, (flags & 4) != 0, unpacked, packed,
                    dosMs(u16(h, 22), u16(h, 20))}, limit);
            }
        } else if (type == 0x7b) {
            doc.truncated |= (flags & 1) != 0;
            return packed == 0;
        }
        if (packed > file.size - pos) return false;
        pos += packed;
    }
    return pos > 7; // An otherwise complete RAR4 need not carry an end block.
}

struct VIntReader {
    Bytes bytes;
    size_t pos = 0;
    bool valid = true;
    uint64_t get() {
        uint64_t value = 0;
        for (unsigned shift = 0; shift <= 63 && pos < bytes.size(); shift += 7) {
            const auto b = bytes[pos++];
            if (shift == 63 && b > 1) break;
            value |= uint64_t{b & 127u} << shift;
            if (!(b & 128)) return value;
        }
        valid = false;
        return 0;
    }
    Bytes take(uint64_t n) {
        if (n > bytes.size() - pos) { valid = false; return {}; }
        const auto length = static_cast<size_t>(n);
        const auto s = bytes.subspan(pos, length);
        pos += length;
        return s;
    }
};

bool scanRar5(ArchiveFile& file, OverviewDocument& doc, uint32_t limit) {
    uint64_t pos = 8;
    size_t headerBytes = 0;
    const auto started = GetTickCount64();
    std::vector<uint8_t> buffer(3);
    for (size_t i = 0; pos < file.size; ++i) {
        if (i == catalogLimit || GetTickCount64() - started >= 600) {
            doc.timedOut = i != catalogLimit;
            return false;
        }
        std::array<uint8_t, 4> crc{};
        if (!file.read(pos, crc)) return false;
        pos += crc.size();
        size_t lengthBytes = 0;
        do {
            if (lengthBytes == 3 || !file.read(pos++, std::span(buffer).subspan(lengthBytes, 1))) return false;
        } while (buffer[lengthBytes++] & 128);
        VIntReader length{Bytes(buffer).first(lengthBytes)};
        const auto size = length.get();
        if (!length.valid || size < 2 || size > 2 * 1024 * 1024 - 1 ||
            size + lengthBytes + crc.size() > headerBudget - headerBytes) return false;
        buffer.resize(lengthBytes + static_cast<size_t>(size));
        if (!file.read(pos, std::span(buffer).subspan(lengthBytes))) return false;
        if (crc32(buffer) != u32(crc, 0)) return false;
        headerBytes += buffer.size() + crc.size();
        pos += size;
        VIntReader h{Bytes(buffer).subspan(lengthBytes)};
        const auto type = h.get(), flags = h.get();
        const auto extra = flags & 1 ? h.get() : 0;
        const auto packed = flags & 2 ? h.get() : 0;
        if (!h.valid || extra > h.bytes.size() - h.pos || packed > file.size - pos) return false;
        VIntReader extras{h.bytes.last(static_cast<size_t>(extra))};
        h.bytes = h.bytes.first(h.bytes.size() - static_cast<size_t>(extra));
        if (i == 0) {
            if (type == 4) return false; // The following headers are encrypted.
            if (type != 1 || packed) return false;
            const auto archiveFlags = h.get();
            if (archiveFlags & 2) h.get();
            if (!h.valid) return false;
            doc.truncated |= (archiveFlags & 1) != 0;
        } else if (type == 1 || type == 4) {
            return false;
        } else if (type == 2) {
            const auto fileFlags = h.get();
            auto unpacked = h.get();
            h.get(); // attributes
            int64_t modified = 0;
            if (fileFlags & 2) {
                const auto time = h.take(4);
                if (time.size() == 4) modified = int64_t{u32(time, 0)} * 1000;
            }
            if (fileFlags & 4) h.take(4); // data CRC
            h.get(); // compression info
            h.get(); // host OS
            const auto nameLength = h.get();
            const auto nameBytes = h.take(nameLength);
            if (!h.valid || nameBytes.empty()) return false;
            std::wstring name;
            if (doc.entries.size() < limit) {
                name = decode(nameBytes);
                if (name.empty()) return false;
            }
            bool encrypted = false;
            while (extras.pos < extras.bytes.size()) {
                const auto fieldSize = extras.get();
                VIntReader field{extras.take(fieldSize)};
                const auto fieldType = field.get();
                if (!extras.valid || !field.valid) return false;
                encrypted |= fieldType == 1;
            }
            if (fileFlags & 8) { unpacked = 0; doc.truncated = true; }
            doc.truncated |= (flags & 24) != 0;
            addArchive(doc, {displayName(std::move(name)), (fileFlags & 1) != 0, encrypted,
                unpacked, packed, modified}, limit);
        } else if (type == 5) {
            const auto endFlags = h.get();
            doc.truncated |= (endFlags & 1) != 0;
            return h.valid && !packed;
        } else if (type != 3 && !(flags & 4)) {
            return false;
        }
        pos += packed;
    }
    return false;
}

bool allZero(Bytes span) { return std::all_of(span.begin(), span.end(), [](auto b) { return b == 0; }); }
std::optional<uint64_t> octal(Bytes span) {
    uint64_t value = 0;
    size_t i = 0;
    while (i < span.size() && span[i] == ' ') ++i;
    const auto first = i;
    while (i < span.size() && span[i] >= '0' && span[i] <= '7') value = (value << 3) | (span[i++] - '0');
    if (first == i) return std::nullopt;
    while (i < span.size() && (!span[i] || span[i] == ' ')) ++i;
    return i == span.size() ? std::optional<uint64_t>(value) : std::nullopt;
}
std::wstring tarName(Bytes bytes) {
    const auto end = static_cast<size_t>(std::find(bytes.begin(), bytes.end(), 0) - bytes.begin());
    if (!allZero(bytes.subspan(end))) return {};
    return decode(bytes.first(end));
}

bool isUstar(Bytes h) { return h.size() >= 265 && std::memcmp(h.data() + 257, "ustar\0" "00", 8) == 0; }
bool scanTar(ArchiveFile& file, OverviewDocument& doc, uint32_t limit) {
    const auto started = GetTickCount64();
    std::array<uint8_t, 512> header{};
    const Bytes h(header);
    for (uint64_t pos = 0, i = 0; file.read(pos, header); ++i) {
        pos += h.size();
        if (allZero(h)) return file.read(pos, header) && allZero(h);
        if (i == 4096 || GetTickCount64() - started >= 500) {
            doc.timedOut = i != 4096;
            return false;
        }
        const bool ustar = isUstar(h);
        if (!ustar && !allZero(h.subspan(257))) return false; // No PAX/GNU/sparse extensions.
        uint32_t sum = 0;
        for (size_t b = 0; b < h.size(); ++b) sum += b >= 148 && b < 156 ? 32u : h[b];
        if (octal(h.subspan(148, 8)) != sum) return false;
        const auto type = h[156];
        if (type != 0 && (type < '0' || type > '6')) return false;
        const auto size = octal(h.subspan(124, 12));
        if (!size || ((type && type != '0') && *size)) return false;
        const auto padded = (*size + 511) & ~uint64_t{511};
        if (padded > file.size - pos) return false;
        std::wstring name;
        if (doc.entries.size() < limit) {
            name = tarName(h.first(100));
            if (name.empty()) return false;
            if (ustar && h[345]) {
                auto prefix = tarName(h.subspan(345, 155));
                if (prefix.empty()) return false;
                name = prefix + L'/' + name;
            }
        }
        const auto time = octal(h.subspan(136, 12)).value_or(0);
        addArchive(doc, {displayName(std::move(name)), type == '5', false, *size, *size,
            static_cast<int64_t>(time * 1000)}, limit);
        pos += padded;
    }
    return false;
}
} // namespace

OverviewDocument scanFolderOverview(const std::wstring& folderPath, uint32_t maxEntries, uint32_t timeoutMs) {
    OverviewDocument doc;
    doc.kind = L"folder";
    const auto started = GetTickCount64();
    auto path = fullPath(folderPath);
    const auto root = rootLength(path);
    if (!root || !plainComponents(path, root)) { doc.truncated = true; return doc; }
    while (path.size() > root && path.back() == L'\\') path.pop_back();
    size_t visited = 0;
    const auto expired = [&] {
        if (GetTickCount64() - started < timeoutMs) return false;
        doc.truncated = doc.timedOut = true;
        return true;
    };
    const auto more = [&] {
        if (expired()) return false;
        if (visited < folderLimit) { ++visited; return true; }
        doc.truncated = true;
        return false;
    };
    std::vector<FileHandle> parents;
    if (path.size() > root) {
        for (auto end = root; end < path.size();) {
            if (expired()) return doc;
            auto pin = pinDir(path.substr(0, end));
            if (!pin) { doc.truncated = true; return doc; }
            parents.push_back(std::move(pin));
            const auto next = path.find(L'\\', end == root ? end : end + 1);
            end = next == std::wstring::npos ? path.size() : next;
        }
    }
    if (expired()) return doc;
    FolderFrame top(path);
    std::vector<std::wstring> directories;
    // Maintain just a bounded heap of the naturally first entries while
    // collecting the immediate children; enumeration itself is unordered.
    while (!expired() && top.next()) {
        if (!more()) { doc.listLimited = true; break; }
        const auto attrs = top.item.dwFileAttributes;
        if (attrs & FILE_ATTRIBUTE_DEVICE) continue;
        auto entry = folderEntry(top.item);
        if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) && !(attrs & (FILE_ATTRIBUTE_OFFLINE |
            FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS))) entry.size = 0;
        count(doc, entry);
        if (entry.isDirectory) {
            if (!(attrs & unavailable)) directories.push_back(entry.name);
            else if (attrs & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS))
                doc.truncated = true;
        }
        if (doc.entries.size() < maxEntries) {
            doc.entries.push_back(std::move(entry));
            std::push_heap(doc.entries.begin(), doc.entries.end(), naturalBefore);
        } else {
            doc.listLimited = true;
            if (!doc.entries.empty() && naturalBefore(entry, doc.entries.front())) {
                std::pop_heap(doc.entries.begin(), doc.entries.end(), naturalBefore);
                doc.entries.back() = std::move(entry);
                std::push_heap(doc.entries.begin(), doc.entries.end(), naturalBefore);
            }
        }
    }
    doc.truncated |= top.failed();
    doc.listLimited |= doc.timedOut;
    std::sort_heap(doc.entries.begin(), doc.entries.end(), naturalBefore);
    if (doc.timedOut || visited == folderLimit || top.failed()) {
        doc.truncated |= !directories.empty();
        return doc;
    }
    std::unordered_map<std::wstring_view, size_t> displayed;
    for (size_t i = 0; i < doc.entries.size() && doc.entries[i].isDirectory; ++i)
        displayed.emplace(doc.entries[i].name, i);
    std::vector<FolderFrame> stack;
    for (const auto& directory : directories) {
        if (expired()) break;
        const auto shown = displayed.find(directory);
        auto* subtotal = shown == displayed.end() ? nullptr : &doc.entries[shown->second].size;
        stack.emplace_back(childPath(path, directory.c_str()));
        while (!stack.empty()) {
            auto& current = stack.back();
            if (expired()) return doc;
            if (!current.next()) {
                doc.truncated |= current.failed();
                stack.pop_back();
                continue;
            }
            if (!more()) return doc;
            const auto attrs = current.item.dwFileAttributes;
            if (attrs & FILE_ATTRIBUTE_DEVICE) continue;
            if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) && !(attrs & (FILE_ATTRIBUTE_OFFLINE |
                FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS))) continue;
            const auto entry = folderEntry(current.item);
            count(doc, entry);
            if (subtotal) addBytes(*subtotal, entry.size, doc);
            if (entry.isDirectory) {
                // Limit concurrently pinned ancestors as well as entries.
                if ((attrs & unavailable) || stack.size() == 128) doc.truncated = true;
                else stack.emplace_back(childPath(current.path, current.item.cFileName));
            }
        }
    }
    expired();
    return doc;
}

OverviewDocument scanArchiveOverview(const std::wstring& archivePath, uint32_t maxEntries) {
    OverviewDocument doc;
    const auto extension = archivePath.find_last_of(L'.');
    const auto hasExtension = [&](const wchar_t* ext) {
        return extension != std::wstring::npos && _wcsicmp(archivePath.c_str() + extension, ext) == 0;
    };
    if (hasExtension(L".zip")) doc.kind = L"zip";
    else if (hasExtension(L".rar")) doc.kind = L"rar";
    else if (hasExtension(L".tar")) doc.kind = L"tar";
    else if (hasExtension(L".7z")) doc.kind = L"7z";
    ArchiveFile file(fullPath(archivePath));
    if (!file.handle) { doc.truncated = true; return doc; }
    std::array<uint8_t, 512> first{};
    if (!file.read(0, std::span(first).first(static_cast<size_t>(std::min<uint64_t>(first.size(), file.size))))) {
        doc.truncated = true;
        return doc;
    }
    constexpr uint8_t rarMark[] = {'R', 'a', 'r', '!', 0x1a, 7};
    const bool rar = file.size >= 7 && std::memcmp(first.data(), rarMark, sizeof(rarMark)) == 0;
    const auto sig = u32(first, 0);
    bool complete = false;
    if (rar) {
        doc.kind = L"rar";
        if (!first[6]) complete = scanRar4(file, doc, maxEntries);
        else if (first[6] == 1 && file.size >= 8 && !first[7]) complete = scanRar5(file, doc, maxEntries);
    } else if (sig == 0x04034b50 || sig == 0x06054b50 || sig == 0x08074b50 || doc.kind == L"zip") {
        doc.kind = L"zip";
        complete = scanZip(file, doc, maxEntries);
    } else if (isUstar(first) || doc.kind == L"tar") {
        doc.kind = L"tar";
        complete = scanTar(file, doc, maxEntries);
    }
    doc.truncated |= !complete;
    return doc;
}

} // namespace fp
