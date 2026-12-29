#include "Crc32.h"
#ifdef FP_CODECS
#include <libdeflate.h>
#endif
#include "PreviewModel.h"

// CoreTests links this translation unit without Deflate.cpp. Give the shared
// inflater an archive-private namespace so that target stays self-contained
// and targets that also link the public inflater have no duplicate symbols.
#define compression archive_deflate
#include "Deflate.cpp"
#undef compression

#include <shlwapi.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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
    // Allow concurrent read/write/delete so active Explorer/IDE/terminal folders do not fail with
    // ERROR_SHARING_VIOLATION, while still pinning the directory handle and rejecting reparse points.
    FileHandle handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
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
    explicit ArchiveFile(const std::wstring& path, CancelToken token) : cancel(token) {
        // Accept only regular files and never ask a placeholder to recall data.
        const auto root = rootLength(path);
        if (!root || !plainComponents(path, root)) return;
        FileHandle opened(CreateFileW(path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        if (!opened || GetFileType(opened.get()) != FILE_TYPE_DISK ||
            !GetFileInformationByHandle(opened.get(), &info) ||
            (info.dwFileAttributes & (unavailable | FILE_ATTRIBUTE_DIRECTORY))) return;
        size = pair32(info.nFileSizeHigh, info.nFileSizeLow);
        handle.emplace(std::move(opened));
    }
    bool read(uint64_t at, std::span<uint8_t> out) {
        if ((cancel && cancel->load()) || !handle || at > size || out.size() > size - at) return false;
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
    CancelToken cancel;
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
std::wstring displayName(std::wstring name, size_t maxUnits = 255) {
    const bool shortened = name.size() > maxUnits;
    if (shortened) name.resize(highSurrogate(name[maxUnits - 1]) ? maxUnits - 1 : maxUnits);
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
        if ((i & 63) == 0 && ((file.cancel && file.cancel->load()) || GetTickCount64() - started >= 2000)) { doc.timedOut = true; return false; }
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

uint32_t crc32(Bytes bytes) {
    uint32_t crc = UINT32_MAX;
    crc = updateCrc32(crc, bytes);
    return ~crc;
}

constexpr std::array<uint8_t, 6> sevenSignature{0x37, 0x7a, 0xbc, 0xaf, 0x27, 0x1c};

void archiveCheck(bool ok, ArchiveNotice notice = ArchiveNotice::Invalid) {
    if (!ok) throw notice;
}

class SevenCursor {
public:
    explicit SevenCursor(Bytes bytes) : bytes_(bytes) {}
    Bytes take(uint64_t n) {
        archiveCheck(n <= bytes_.size());
        const auto out = bytes_.first(static_cast<size_t>(n));
        bytes_ = bytes_.subspan(out.size());
        return out;
    }
    uint8_t byte() { return take(1).front(); }
    uint64_t number() {
        const auto first = byte();
        uint64_t value = 0;
        for (unsigned i = 0, mask = 128; i < 8; ++i, mask >>= 1) {
            if (!(first & mask)) return value | (uint64_t{first & (mask - 1)} << (8 * i));
            value |= uint64_t{byte()} << (8 * i);
        }
        return value;
    }
    size_t count(size_t limit = catalogLimit) {
        const auto n = number();
        archiveCheck(n <= limit, ArchiveNotice::Limit);
        return static_cast<size_t>(n);
    }
    bool empty() const { return bytes_.empty(); }
private:
    Bytes bytes_;
};

bool sevenBit(Bytes bits, size_t i) { return (bits[i / 8] & (0x80u >> (i % 8))) != 0; }
std::vector<bool> sevenDefined(SevenCursor& c, size_t count) {
    if (c.byte()) return std::vector<bool>(count, true);
    const auto bits = c.take((count + 7) / 8);
    std::vector<bool> defined(count);
    for (size_t i = 0; i < count; ++i) defined[i] = sevenBit(bits, i);
    return defined;
}
std::vector<bool> sevenDigests(SevenCursor& c, size_t count) {
    auto defined = sevenDefined(c, count);
    c.take(4 * static_cast<size_t>(std::count(defined.begin(), defined.end(), true)));
    return defined;
}

struct SevenFolder {
    size_t outputs = 0, lastOutput = 0, packedCount = 0, substreams = 1;
    uint64_t unpacked = 0, packed = 0;
    bool encrypted = false;
};
SevenFolder sevenFolder(SevenCursor& c) {
    size_t inputs = 0;
    SevenFolder out;
    const auto coders = c.count(32);
    archiveCheck(coders != 0);
    for (size_t i = 0; i < coders; ++i) {
        const auto info = c.byte();
        archiveCheck(!(info & 0xc0) && (info & 0xf) != 0, ArchiveNotice::UnsupportedHeader);
        const auto method = c.take(info & 0xf);
        out.encrypted |= method.size() == 4 && u32(method, 0) == 0x0706f106; // 06 F1 06 07 (7zAES)
        const auto in = (info & 0x10) ? c.count(64) : 1;
        const auto nout = (info & 0x10) ? c.count(64) : 1;
        archiveCheck(in && nout && inputs + in <= 64 && out.outputs + nout <= 64);
        inputs += in;
        out.outputs += nout;
        if (info & 0x20) c.take(c.number());
    }
    const auto binds = out.outputs - 1;
    archiveCheck(inputs > binds);
    std::array<bool, 64> usedIn{}, usedOut{};
    for (size_t i = 0; i < binds; ++i) {
        const auto a = c.number(), b = c.number();
        archiveCheck(a < inputs && b < out.outputs);
        archiveCheck(!usedIn[static_cast<size_t>(a)] && !usedOut[static_cast<size_t>(b)]);
        usedIn[static_cast<size_t>(a)] = usedOut[static_cast<size_t>(b)] = true;
    }
    while (usedOut[out.lastOutput]) ++out.lastOutput;
    out.packedCount = inputs - binds;
    if (out.packedCount > 1) {
        for (size_t i = 0; i < out.packedCount; ++i) {
            const auto index = c.number();
            archiveCheck(index < inputs && !usedIn[static_cast<size_t>(index)]);
            usedIn[static_cast<size_t>(index)] = true;
        }
    }
    return out;
}

struct SevenStream { uint64_t size, packed; bool encrypted; };
struct SevenStreams {
    std::vector<SevenStream> files;
    uint64_t packed = 0;
    bool encrypted = false;
};
SevenStreams sevenStreams(SevenCursor& c, uint64_t dataLimit) {
    SevenStreams info;
    std::vector<uint64_t> packSizes;
    std::vector<SevenFolder> folders;
    std::vector<bool> crc;
    auto tag = c.byte();
    if (tag == 6) {
        const auto packPos = c.number();
        const auto streams = c.count();
        archiveCheck(packPos <= dataLimit);
        tag = c.byte();
        if (tag == 9) {
            packSizes.reserve(streams);
            for (size_t i = 0; i < streams; ++i) {
                const auto size = c.number();
                archiveCheck(size <= dataLimit - packPos - info.packed);
                info.packed += size;
                packSizes.push_back(size);
            }
            tag = c.byte();
        }
        archiveCheck(packSizes.size() == streams);
        if (tag == 10) { sevenDigests(c, streams); tag = c.byte(); }
        archiveCheck(!tag);
        tag = c.byte();
    }
    if (tag == 7) {
        archiveCheck(c.byte() == 11);
        const auto count = c.count();
        archiveCheck(!c.byte(), ArchiveNotice::UnsupportedHeader);
        folders.reserve(count);
        size_t packedIndex = 0;
        for (size_t i = 0; i < count; ++i) {
            auto folder = sevenFolder(c);
            archiveCheck(folder.packedCount <= packSizes.size() - packedIndex);
            for (size_t j = 0; j < folder.packedCount; ++j) folder.packed += packSizes[packedIndex++];
            info.encrypted |= folder.encrypted;
            folders.push_back(folder);
        }
        archiveCheck(packedIndex == packSizes.size() && c.byte() == 12);
        for (auto& folder : folders) {
            for (size_t j = 0; j < folder.outputs; ++j) {
                const auto size = c.number();
                if (j == folder.lastOutput) folder.unpacked = size;
            }
        }
        tag = c.byte();
        if (tag == 10) { crc = sevenDigests(c, count); tag = c.byte(); }
        archiveCheck(!tag);
        tag = c.byte();
    }
    archiveCheck(!folders.empty() || packSizes.empty());
    const bool substreams = tag == 8;
    if (substreams) {
        tag = c.byte();
        if (tag == 13) {
            for (auto& folder : folders) folder.substreams = c.count();
            tag = c.byte();
        }
    }
    const bool sizes = substreams && tag == 9;
    size_t digests = 0;
    for (size_t i = 0; i < folders.size(); ++i) {
        const auto& folder = folders[i];
        archiveCheck(folder.substreams <= catalogLimit - info.files.size(), ArchiveNotice::Limit);
        if (!folder.substreams) continue;
        archiveCheck(folder.substreams == 1 || sizes);
        auto remaining = folder.unpacked;
        for (size_t n = 1; n < folder.substreams; ++n) {
            const auto size = c.number();
            archiveCheck(size <= remaining);
            info.files.push_back({size, 0, folder.encrypted});
            remaining -= size;
        }
        info.files.push_back({remaining, folder.substreams == 1 ? folder.packed : 0, folder.encrypted});
        if (folder.substreams != 1 || crc.empty() || !crc[i]) digests += folder.substreams;
    }
    if (substreams) {
        if (sizes) tag = c.byte();
        if (tag == 10) { sevenDigests(c, digests); tag = c.byte(); }
        archiveCheck(!tag);
        tag = c.byte();
    }
    archiveCheck(!tag);
    return info;
}

void sevenFiles(SevenCursor& c, const SevenStreams& streams, OverviewDocument& doc, uint32_t limit) {
    const auto count = c.count();
    Bytes emptyStreams, emptyFiles, antiFiles, names, times;
    for (auto tag = c.byte(); tag; tag = c.byte()) {
        const auto data = c.take(c.number());
        auto save = [&](Bytes& dest) {
            archiveCheck(dest.empty() && !data.empty());
            dest = data;
        };
        if (tag == 0x0e) save(emptyStreams);
        if (tag == 0x0f) save(emptyFiles);
        if (tag == 0x10) save(antiFiles);
        if (tag == 0x11) save(names);
        if (tag == 0x14) save(times);
    }
    archiveCheck(count == 0 || !names.empty());
    archiveCheck(emptyStreams.empty() || emptyStreams.size() == (count + 7) / 8);
    size_t emptyCount = 0;
    if (!emptyStreams.empty()) for (size_t i = 0; i < count; ++i) emptyCount += sevenBit(emptyStreams, i);
    archiveCheck(streams.files.size() == count - emptyCount &&
        (emptyFiles.empty() || emptyFiles.size() == (emptyCount + 7) / 8) &&
        (antiFiles.empty() || antiFiles.size() == (emptyCount + 7) / 8));
    SevenCursor fileNames(names), stamps(times);
    if (!names.empty()) archiveCheck(!fileNames.byte(), ArchiveNotice::UnsupportedHeader);
    auto defined = times.empty() ? std::vector<bool>{} : sevenDefined(stamps, count);
    if (!times.empty() && stamps.byte()) defined.clear(); // External timestamps are optional.
    size_t emptyIndex = 0, streamIndex = 0;
    for (size_t i = 0; i < count; ++i) {
        OverviewEntry entry;
        std::wstring name;
        const bool keepName = doc.entries.size() < limit;
        for (;;) {
            const auto ch = u16(fileNames.take(2), 0);
            if (!ch) break;
            if (keepName && name.size() < 1025) name += ch == '\\' ? L'/' : static_cast<wchar_t>(ch);
        }
        if (keepName) entry.name = displayName(std::move(name), 1024);
        if (!defined.empty() && defined[i]) {
            const auto t = u64(stamps.take(8), 0);
            entry.modifiedUnixMs = unixMs({static_cast<DWORD>(t), static_cast<DWORD>(t >> 32)});
        }
        if (!emptyStreams.empty() && sevenBit(emptyStreams, i)) {
            const auto index = emptyIndex++;
            if (!antiFiles.empty() && sevenBit(antiFiles, index)) continue;
            entry.isDirectory = emptyFiles.empty() || !sevenBit(emptyFiles, index);
        } else {
            const auto& stream = streams.files[streamIndex++];
            entry.size = stream.size;
            entry.packedSize = stream.packed;
            entry.isEncrypted = stream.encrypted;
        }
        addArchive(doc, std::move(entry), limit);
    }
    archiveCheck(fileNames.empty() && (defined.empty() || stamps.empty()));
    doc.packedBytes = streams.packed; // A solid folder cannot assign packed bytes to individual files.
}

void scanSeven(ArchiveFile& file, Bytes first, OverviewDocument& doc, uint32_t limit) {
    archiveCheck(file.size >= 32 && std::equal(sevenSignature.begin(), sevenSignature.end(), first.begin()));
    archiveCheck(!first[6], ArchiveNotice::UnsupportedHeader);
    archiveCheck(crc32(first.subspan(12, 20)) == u32(first, 8));
    const auto offset = u64(first, 12), size = u64(first, 20);
    archiveCheck(offset <= file.size - 32 && size <= file.size - 32 - offset);
    doc.headerPackedBytes = size;
    archiveCheck(size <= headerBudget, ArchiveNotice::Limit);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    archiveCheck(file.read(32 + offset, bytes) && crc32(bytes) == u32(first, 28));
    if (bytes.empty()) { archiveCheck(!offset); return; }
    SevenCursor c(bytes);
    auto tag = c.byte();
    if (tag == 0x17) {
        const auto streams = sevenStreams(c, offset);
        archiveCheck(c.empty());
        if (streams.packed) doc.headerPackedBytes = streams.packed;
        doc.notice = streams.encrypted ? ArchiveNotice::EncryptedHeader : ArchiveNotice::EncodedHeader;
        return;
    }
    archiveCheck(tag == 1);
    tag = c.byte();
    if (tag == 2) {
        while (c.byte()) c.take(c.number());
        tag = c.byte();
    }
    if (tag == 3) { sevenStreams(c, offset); tag = c.byte(); }
    SevenStreams streams;
    if (tag == 4) { streams = sevenStreams(c, offset); tag = c.byte(); }
    if (tag == 5) { sevenFiles(c, streams, doc, limit); tag = c.byte(); }
    else archiveCheck(streams.files.empty());
    archiveCheck(!tag && c.empty());
}

constexpr uint32_t isoSector = 2048;
uint32_t isoBoth32(Bytes b, size_t at) {
    const auto be = (uint32_t{b[at + 4]} << 24) | (uint32_t{b[at + 5]} << 16) |
        (uint32_t{b[at + 6]} << 8) | b[at + 7];
    const auto le = u32(b, at);
    archiveCheck(le == be);
    return le;
}
uint16_t isoBoth16(Bytes b, size_t at) {
    const auto le = u16(b, at);
    archiveCheck(le == ((uint32_t{b[at + 2]} << 8) | b[at + 3]));
    return le;
}
int64_t isoDate(Bytes b) {
    SYSTEMTIME t{};
    t.wYear = static_cast<WORD>(1900 + b[0]);
    t.wMonth = b[1]; t.wDay = b[2]; t.wHour = b[3]; t.wMinute = b[4]; t.wSecond = b[5];
    FILETIME f{};
    const int zone = b[6] < 128 ? b[6] : int{b[6]} - 256;
    return zone >= -48 && zone <= 52 && SystemTimeToFileTime(&t, &f) ?
        unixMs(f) - int64_t{zone} * 15 * 60 * 1000 : 0;
}
struct IsoExtent { uint64_t pos; uint32_t size; };
struct IsoVolume {
    uint64_t size;
    uint16_t block;
    IsoExtent root;
};
IsoExtent isoExtent(Bytes row, const IsoVolume& volume) {
    archiveCheck(row.size() >= 34 && row[26] == 0 && row[27] == 0 &&
        isoBoth16(row, 28) == 1, ArchiveNotice::UnsupportedHeader);
    const auto pos = (uint64_t{isoBoth32(row, 2)} + row[1]) * volume.block;
    const auto length = isoBoth32(row, 10);
    archiveCheck(pos <= volume.size && length <= volume.size - pos);
    return {pos, length};
}
IsoVolume isoVolume(Bytes block, uint64_t fileSize) {
    const auto size = isoBoth32(block, 80);
    const auto logical = isoBoth16(block, 128);
    archiveCheck(logical == 512 || logical == 1024 || logical == 2048, ArchiveNotice::UnsupportedHeader);
    IsoVolume volume{uint64_t{size} * logical, logical, {}};
    archiveCheck(volume.size <= fileSize && volume.size >= 17 * isoSector && block[156] == 34 &&
        (block[181] & 2) && block[188] == 1 && block[189] == 0);
    volume.root = isoExtent(block.subspan(156, 34), volume);
    archiveCheck(volume.root.size != 0 && volume.root.pos % isoSector == 0);
    return volume;
}
std::wstring isoName(Bytes name, bool joliet, bool dir) {
    std::wstring result;
    if (joliet) {
        archiveCheck(name.size() % 2 == 0);
        for (size_t i = 0; i < name.size(); i += 2)
            result += static_cast<wchar_t>((uint32_t{name[i]} << 8) | name[i + 1]);
    } else {
        for (const auto ch : name) result += ch < 128 ? static_cast<wchar_t>(ch) : L'\ufffd';
    }
    if (!dir) {
        const auto semi = result.rfind(L';');
        if (semi != result.npos && semi + 1 < result.size() &&
            std::all_of(result.begin() + semi + 1, result.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
            result.resize(semi);
        if (result.ends_with(L'.')) result.pop_back();
    }
    archiveCheck(!result.empty());
    for (auto& ch : result) if (ch == L'/' || ch == L'\\') ch = L'\ufffd';
    if (result == L"." || result == L"..") result.assign(1, L'\ufffd');
    return displayName(std::move(result));
}

struct IsoWalk {
    ArchiveFile& file;
    OverviewDocument& doc;
    IsoVolume volume;
    uint32_t limit;
    size_t budget = headerBudget, records = 0;
    std::unordered_set<uint64_t> dirs;

    void directory(IsoExtent extent, const std::wstring& parent, unsigned depth) {
        if (!dirs.insert(extent.pos).second) { doc.notice = ArchiveNotice::Invalid; doc.truncated = true; return; }
        archiveCheck(extent.size && extent.pos % isoSector == 0);
        std::array<uint8_t, isoSector> buffer{};
        std::optional<OverviewEntry> multipart;
        for (uint64_t offset = 0; offset < extent.size; offset += isoSector) {
            const auto count = static_cast<size_t>(std::min<uint64_t>(isoSector, extent.size - offset));
            archiveCheck(count <= budget, ArchiveNotice::Limit);
            budget -= count;
            archiveCheck(file.read(extent.pos + offset, std::span(buffer).first(count)));
            for (size_t at = 0; at < count && buffer[at];) {
                const auto n = buffer[at];
                archiveCheck(n >= 34 && n <= count - at);
                const auto row = Bytes(buffer).subspan(at, n);
                at += n;
                const auto nameLength = row[32];
                archiveCheck(nameLength != 0 && 33u + nameLength + (nameLength % 2 == 0) <= n);
                if (nameLength == 1 && row[33] <= 1) continue;
                archiveCheck(records++ < 5000, ArchiveNotice::Limit);
                if (depth == 16) {
                    if (doc.notice == ArchiveNotice::None) doc.notice = ArchiveNotice::Limit;
                    doc.truncated = true;
                    return;
                }
                const bool dir = (row[25] & 2) != 0, more = (row[25] & 0x80) != 0;
                const auto child = isoExtent(row, volume);
                auto name = isoName(row.subspan(33, nameLength), doc.joliet, dir);
                if (!parent.empty()) name = parent + L'/' + name;
                if (multipart) {
                    archiveCheck(!dir && multipart->name == name);
                    multipart->size += child.size; // <= 5,000 uint32-sized extents.
                    multipart->packedSize = multipart->size;
                    if (!more) {
                        multipart->name = displayName(std::move(multipart->name), 1024);
                        addArchive(doc, std::move(*multipart), limit);
                        multipart.reset();
                    }
                    continue;
                }
                const uint64_t size = dir ? 0 : child.size;
                OverviewEntry entry{std::move(name), dir, false, size, size, isoDate(row.subspan(18, 7))};
                if (more) { archiveCheck(!dir); multipart = std::move(entry); continue; }
                if (dir) {
                    auto path = std::move(entry.name);
                    entry.name = displayName(path, 1024);
                    addArchive(doc, std::move(entry), limit);
                    directory(child, path, depth + 1);
                } else {
                    entry.name = displayName(std::move(entry.name), 1024);
                    addArchive(doc, std::move(entry), limit);
                }
            }
        }
        archiveCheck(!multipart);
    }
};

void scanIso(ArchiveFile& file, OverviewDocument& doc, uint32_t limit) {
    std::optional<IsoVolume> primary, joliet;
    unsigned level = 0;
    std::array<uint8_t, isoSector> block{};
    bool terminated = false;
    for (uint32_t s = 16; s < 80; ++s) {
        archiveCheck(file.read(uint64_t{s} * isoSector, block) && std::memcmp(block.data() + 1, "CD001", 5) == 0 &&
            block[6] == 1);
        if (block[0] == 255) { terminated = true; break; }
        if (block[0] == 1 && !primary) primary = isoVolume(block, file.size);
        if (block[0] == 2 && block[88] == '%' && block[89] == '/') {
            const unsigned candidate = block[90] == '@' ? 1 : block[90] == 'C' ? 2 : block[90] == 'E' ? 3 : 0;
            if (candidate > level) {
                try { joliet = isoVolume(block, file.size); level = candidate; }
                catch (ArchiveNotice) {} // A broken supplementary descriptor needn't hide a valid primary.
            }
        }
    }
    archiveCheck(terminated && primary.has_value());
    doc.joliet = joliet.has_value();
    const auto volume = joliet.value_or(*primary);
    IsoWalk walk{file, doc, volume, limit, headerBudget, 0, {}};
    walk.directory(volume.root, std::wstring{}, 0);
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
bool tarEntry(Bytes h, uint64_t remaining, OverviewDocument& doc, uint32_t limit, bool compressed, uint64_t& padded) {
    const bool ustar = isUstar(h);
    const bool gnu = std::memcmp(h.data() + 257, "ustar  \0", 8) == 0;
    if (!ustar && !gnu && !allZero(h.subspan(257))) return false;
    uint32_t sum = 0;
    for (size_t b = 0; b < h.size(); ++b) sum += b >= 148 && b < 156 ? 32u : h[b];
    if (octal(h.subspan(148, 8)) != sum) return false;
    const auto type = h[156];
    if (type != 0 && (type < '0' || type > '7')) return false;
    const auto size = octal(h.subspan(124, 12));
    if (!size || (type >= '1' && type <= '6' && *size)) return false;
    padded = (*size + 511) & ~uint64_t{511};
    if (padded > remaining) return false;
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
    addArchive(doc, {displayName(std::move(name)), type == '5', false, *size, compressed ? 0 : *size,
        static_cast<int64_t>(time * 1000)}, limit);
    return true;
}

template<class Read>
bool scanTar(uint64_t bytes, Read read, OverviewDocument& doc, uint32_t limit) {
    const auto started = GetTickCount64();
    std::array<uint8_t, 512> header{};
    for (uint64_t pos = 0, i = 0; read(pos, header); ++i) {
        pos += header.size();
        if (allZero(header)) return read(pos, header) && allZero(header);
        if (i == 4096 || GetTickCount64() - started >= 500) {
            doc.timedOut = i != 4096;
            return false;
        }
        uint64_t padded{};
        if (!tarEntry(header, bytes - pos, doc, limit, false, padded)) return false;
        pos += padded;
    }
    return false;
}

std::wstring memberName(std::wstring_view path, size_t suffix) {
    auto name = path.substr(path.find_last_of(L"\\/") + 1);
    if (name.size() > suffix) name.remove_suffix(suffix);
    return displayName(std::wstring(name));
}

void scanGzip(ArchiveFile& file, std::wstring_view path, OverviewDocument& doc, uint32_t limit, bool tar) {
    constexpr size_t maxHeader = 128 * 1024, maxPacked = 32 * 1024 * 1024, maxPlain = 48 * 1024 * 1024;
    archiveCheck(file.size >= 20);
    const auto footer = file.size - 8;
    std::array<uint8_t, 8> trailer{};
    std::vector<uint8_t> header(static_cast<size_t>(std::min<uint64_t>(maxHeader, footer)));
    archiveCheck(file.read(0, header) && file.read(footer, trailer));
    const Bytes h(header);
    archiveCheck(h[0] == 0x1f && h[1] == 0x8b && h[2] == 8 && !(h[3] & 0xe0));
    size_t at = 10;
    const auto field = [&] {
        const auto tail = h.subspan(at);
        const auto end = std::find(tail.begin(), tail.end(), 0);
        archiveCheck(end != tail.end(), header.size() == maxHeader ? ArchiveNotice::Limit : ArchiveNotice::Invalid);
        const auto n = static_cast<size_t>(end - tail.begin());
        at += n + 1;
        return tail.first(n);
    };
    if (h[3] & 4) {
        archiveCheck(h.size() - at >= 2);
        at += 2 + static_cast<size_t>(u16(h, at));
        archiveCheck(at <= h.size());
    }
    std::wstring name;
    if (h[3] & 8) name = decode(field(), 28591); // RFC 1952 stores the original name in Latin-1.
    if (h[3] & 16) field();
    if (h[3] & 2) {
        archiveCheck(h.size() - at >= 2 && (crc32(h.first(at)) & 0xffff) == u16(h, at));
        at += 2;
    }
    archiveCheck(at < footer && footer - at >= 2);
    const auto expected = u32(trailer, 4);
    if (!tar) {
        if (name.empty()) name = memberName(path, 3);
        addArchive(doc, {displayName(std::move(name)), false, false, expected, file.size,
            int64_t{u32(h, 4)} * 1000}, limit);
        return;
    }
    archiveCheck(footer - at <= maxPacked && expected <= maxPlain, ArchiveNotice::Limit);
    const auto deadline = GetTickCount64() + 900;
    std::array<uint8_t, 32768> input{};
    auto refill = [&]() -> Bytes {
        if (at < h.size()) {
            auto buffered = h.subspan(at, std::min(input.size(), h.size() - at));
            at += buffered.size();
            return buffered;
        }
        auto chunk = std::span(input).first(static_cast<size_t>(std::min<uint64_t>(footer - at, input.size())));
        if (!chunk.empty()) archiveCheck(file.read(at, chunk));
        at += chunk.size();
        return chunk;
    };
    OverviewDocument listing;
    uint64_t offset = 0, skip = 0;
    uint32_t crc = UINT32_MAX, entries = 0, zeros = 0;
    auto consume = [&](Bytes chunk) {
        archiveCheck(!file.cancel || !file.cancel->load(), ArchiveNotice::Limit);
        // The inflater emits aligned 32 KiB windows except for the final tail.
#ifdef FP_CODECS
        crc = ~libdeflate_crc32(~crc, chunk.data(), chunk.size());
#else
        crc = updateCrc32(crc, chunk);
#endif
        while (zeros < 2 && !chunk.empty()) {
            archiveCheck(chunk.size() >= 512);
            auto block = chunk.first(512);
            chunk = chunk.subspan(512);
            offset += 512;
            if (skip) { skip -= 512; continue; }
            if (allZero(block)) { ++zeros; continue; }
            archiveCheck(!zeros && ++entries <= 4096 &&
                tarEntry(block, expected - offset, listing, limit, true, skip));
        }
        offset += chunk.size();
    };
    try {
#ifdef FP_CODECS
        // Short, bounded jobs only. Large or high-ratio streams retain the
        // 32 KiB ring and its fine-grained cancellation. Verify all bytes
        // and CRC before exposing a single row, including on the fast path.
        if (expected && expected <= 8u * 1024 * 1024 && footer - at <= 8u * 1024 * 1024) {
            const size_t packed = static_cast<size_t>(footer - at);
            std::unique_ptr<libdeflate_decompressor, decltype(&libdeflate_free_decompressor)> codec(
                libdeflate_alloc_decompressor(), libdeflate_free_decompressor);
            auto buffer = std::make_unique_for_overwrite<uint8_t[]>(packed + expected);
            archiveCheck(codec && file.read(at, {buffer.get(), packed}));
            size_t used = 0;
            archiveCheck(libdeflate_deflate_decompress_ex(codec.get(), buffer.get(), packed,
                buffer.get() + packed, expected, &used, nullptr) == LIBDEFLATE_SUCCESS && used == packed);
            archiveCheck(GetTickCount64() < deadline, ArchiveNotice::Limit);
            consume({buffer.get() + packed, expected});
        } else
#endif
        archive_deflate::inflateStream(refill, consume, expected, deadline);
    } catch (archive_deflate::InflateError error) {
        doc.timedOut = error == archive_deflate::InflateError::Timeout;
        throw doc.timedOut ? ArchiveNotice::Limit : ArchiveNotice::Invalid;
    }
    archiveCheck(zeros == 2 && offset == expected && ~crc == u32(trailer, 0));
    listing.kind = doc.kind;
    listing.packedBytes = file.size;
    doc = std::move(listing);
}
} // namespace

OverviewDocument scanFolderOverview(const std::wstring& folderPath, uint32_t maxEntries, uint32_t timeoutMs,
    bool recursive, CancelToken cancel) {
    OverviewDocument doc;
    doc.kind = L"folder";
    const auto started = GetTickCount64();
    auto path = fullPath(folderPath);
    const auto root = rootLength(path);
    if (!root || !plainComponents(path, root)) { doc.truncated = true; return doc; }
    while (path.size() > root && path.back() == L'\\') path.pop_back();
    size_t visited = 0;
    const auto expired = [&] {
        if (cancel && cancel->load()) { doc.truncated = true; return true; }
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
            if (!(attrs & unavailable)) {
                if (recursive) directories.push_back(entry.name);
                else doc.statisticsPending = true;
            }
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
    if (!recursive || doc.timedOut || visited == folderLimit || top.failed()) {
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

OverviewDocument scanArchiveOverview(const std::wstring& archivePath, uint32_t maxEntries, CancelToken cancel) {
    OverviewDocument doc;
    const auto extension = archivePath.find_last_of(L'.');
    const auto hasExtension = [&](const wchar_t* ext) {
        return extension != std::wstring::npos && _wcsicmp(archivePath.c_str() + extension, ext) == 0;
    };
    if (hasExtension(L".zip")) doc.kind = L"zip";
    else if (hasExtension(L".rar")) doc.kind = L"rar";
    else if (hasExtension(L".tar")) doc.kind = L"tar";
    else if (hasExtension(L".7z")) doc.kind = L"7z";
    else if (hasExtension(L".iso")) doc.kind = L"iso";
    else if (hasExtension(L".gz")) doc.kind = L"gz";
    else if (hasExtension(L".tgz")) doc.kind = L"tgz";
    else if (hasExtension(L".bz2")) doc.kind = L"bz2";
    else if (hasExtension(L".xz")) doc.kind = L"xz";
    const bool wrapper = doc.kind == L"gz" || doc.kind == L"tgz" || doc.kind == L"bz2" || doc.kind == L"xz";
    ArchiveFile file(fullPath(archivePath), cancel);
    if (!file.handle) {
        doc.truncated = true;
        if (wrapper || doc.kind == L"7z" || doc.kind == L"iso") doc.notice = ArchiveNotice::Invalid;
        return doc;
    }
    std::array<uint8_t, 512> first{};
    if (!file.read(0, std::span(first).first(static_cast<size_t>(std::min<uint64_t>(first.size(), file.size))))) {
        doc.truncated = true;
        if (wrapper) doc.notice = ArchiveNotice::Invalid;
        return doc;
    }
    if (wrapper) {
        const auto limit = std::min<uint32_t>(maxEntries, catalogLimit);
        try {
            if (doc.kind == L"gz" || doc.kind == L"tgz") {
                const bool tar = doc.kind == L"tgz" || (extension >= 4 &&
                    _wcsicmp(archivePath.c_str() + extension - 4, L".tar.gz") == 0);
                if (tar && doc.kind == L"gz") doc.kind = L"tar.gz";
                scanGzip(file, archivePath, doc, limit, tar);
            } else {
                const bool bz2 = doc.kind == L"bz2";
                constexpr uint8_t xz[] = {0xfd, '7', 'z', 'X', 'Z', 0};
                archiveCheck(bz2 ? file.size >= 4 && std::memcmp(first.data(), "BZh", 3) == 0 &&
                    first[3] >= '1' && first[3] <= '9' :
                    file.size >= sizeof(xz) && std::memcmp(first.data(), xz, sizeof(xz)) == 0);
                // These wrappers don't expose a portable uncompressed size in the header.
                addArchive(doc, {memberName(archivePath, bz2 ? 4 : 3), false, false, 0, file.size, 0}, limit);
            }
        } catch (ArchiveNotice notice) {
            doc.notice = notice;
            doc.truncated = true;
        }
        return doc;
    }
    constexpr uint8_t rarMark[] = {'R', 'a', 'r', '!', 0x1a, 7};
    const bool rar = file.size >= 7 && std::memcmp(first.data(), rarMark, sizeof(rarMark)) == 0;
    const auto sig = u32(first, 0);
    const bool seven = std::equal(sevenSignature.begin(), sevenSignature.end(), first.begin());
    if (seven || doc.kind == L"7z" || doc.kind == L"iso") {
        if (seven) doc.kind = L"7z";
        try {
            if (doc.kind == L"7z") scanSeven(file, first, doc, std::min<uint32_t>(maxEntries, catalogLimit));
            else scanIso(file, doc, std::min(maxEntries, folderLimit));
        } catch (ArchiveNotice notice) {
            if (doc.kind == L"7z") {
                doc.entries.clear();
                doc.files = doc.folders = doc.totalBytes = doc.packedBytes = 0;
                doc.listLimited = false;
            }
            doc.notice = notice;
            doc.truncated = true;
        }
        return doc;
    }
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
        complete = scanTar(file.size, [&file](uint64_t pos, std::span<uint8_t> out) { return file.read(pos, out); },
            doc, maxEntries);
    }
    doc.truncated |= !complete;
    return doc;
}

} // namespace fp
