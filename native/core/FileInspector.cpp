#include "PreviewModel.h"
#include "OfficeParser.h"
#include "StaticInfo.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <objbase.h>
#include <string_view>
#include <winioctl.h>

namespace fp {
namespace {

constexpr size_t textLimit = 160 * 1024;
constexpr uint64_t imageLimit = 32ull * 1024 * 1024;
constexpr DWORD cloudAttributes = FILE_ATTRIBUTE_OFFLINE | 0x00440000;
constexpr DWORD shared = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr DWORD unsafeLeaf = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE;

class Handle {
public:
    explicit Handle(HANDLE value = INVALID_HANDLE_VALUE) noexcept : value_(value) {}
    ~Handle() { if (*this) CloseHandle(value_); }
    Handle(Handle&& other) noexcept : value_(other.value_) { other.value_ = INVALID_HANDLE_VALUE; }
    Handle& operator=(Handle&& other) noexcept {
        std::swap(value_, other.value_);
        return *this;
    }
    explicit operator bool() const noexcept { return value_ != INVALID_HANDLE_VALUE; }
    operator HANDLE() const noexcept { return value_; }
private:
    HANDLE value_;
};

bool listed(std::wstring_view list, std::wstring_view word) {
    if (word.empty() || word.find(L' ') != word.npos) return false;
    for (size_t pos = list.find(word); pos != list.npos; pos = list.find(word, pos + 1)) {
        const size_t end = pos + word.size();
        if ((pos == 0 || list[pos - 1] == L' ') && (end == list.size() || list[end] == L' ')) return true;
    }
    return false;
}

wchar_t asciiLower(wchar_t ch) { return ch >= L'A' && ch <= L'Z' ? ch + (L'a' - L'A') : ch; }

bool localDrive(const wchar_t* root) {
    const UINT drive = GetDriveTypeW(root);
    return drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_CDROM || drive == DRIVE_RAMDISK;
}

bool deviceName(std::wstring_view component) {
    auto name = component.substr(0, component.find(L'.'));
    while (!name.empty() && name.back() == L' ') name.remove_suffix(1);
    if (name.size() > 7) return false;
    wchar_t lower[8]{};
    std::transform(name.begin(), name.end(), lower, asciiLower);
    if (listed(L"con prn aux nul conin$ conout$", lower)) return true;
    return name.size() == 4 && (std::wstring_view(lower, 3) == L"com" || std::wstring_view(lower, 3) == L"lpt") &&
        listed(L"1 2 3 4 5 6 7 8 9 \u00b9 \u00b2 \u00b3", std::wstring_view(lower + 3, 1));
}

bool normalizeLocalPath(const std::wstring& input, std::wstring& path) {
    if (input.size() < 3 || input.size() >= 32760 || input[1] != L':' ||
        (input[2] != L'\\' && input[2] != L'/') ||
        asciiLower(input[0]) < L'a' || asciiLower(input[0]) > L'z' ||
        input.find(L'\0') != input.npos || input.find_first_of(L":*?\"<>|", 2) != input.npos) return false;
    DWORD capacity = GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
    if (capacity == 0 || capacity >= 32760) return false;
    path.resize(capacity);
    const DWORD length = GetFullPathNameW(input.c_str(), capacity, path.data(), nullptr);
    if (length < 3 || length >= capacity || path[1] != L':' || path[2] != L'\\') return false;
    path.resize(length);
    const wchar_t root[] = {path[0], L':', L'\\', L'\0'};
    if (!localDrive(root)) return false;
    for (size_t i = 3; i < path.size();) {
        size_t end = path.find(L'\\', i);
        if (end == path.npos) end = path.size();
        const std::wstring_view component(path.data() + i, end - i);
        if (component.empty() || component.back() == L' ' || component.back() == L'.' || deviceName(component) ||
            std::any_of(component.begin(), component.end(), [](wchar_t ch) { return ch < L' '; })) return false;
        i = end + 1;
    }
    return true;
}

std::wstring extendedPath(const std::wstring& path) { return L"\\\\?\\" + path; }

enum class PathState { Local, Linked, Cloud, Unavailable };

DWORD pathAttributes(const wchar_t* path, uint64_t* size = nullptr) {
    WIN32_FIND_DATAW data{};
    const HANDLE search = FindFirstFileW(path, &data);
    if (search == INVALID_HANDLE_VALUE) return INVALID_FILE_ATTRIBUTES;
    FindClose(search);
    if (size) *size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    return data.dwFileAttributes;
}

std::wstring linkSubstitute(HANDLE dir, DWORD tag, std::wstring_view parent) {
    unsigned char data[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
    DWORD used = 0;
    const bool symbolic = tag == IO_REPARSE_TAG_SYMLINK;
    const size_t nameStart = symbolic ? 20 : 16;
    if (!DeviceIoControl(dir, FSCTL_GET_REPARSE_POINT, nullptr, 0, data, sizeof(data), &used, nullptr) ||
        used < nameStart) return {};
    DWORD actualTag = 0, flags = 0;
    uint16_t length = 0, offset = 0, nameBytes = 0;
    std::memcpy(&actualTag, data, sizeof(actualTag));
    std::memcpy(&length, data + 4, sizeof(length));
    std::memcpy(&offset, data + 8, sizeof(offset));
    std::memcpy(&nameBytes, data + 10, sizeof(nameBytes));
    if (symbolic) std::memcpy(&flags, data + 16, sizeof(flags));
    if (actualTag != tag || used != 8u + length || nameBytes == 0 ||
        ((offset | nameBytes) & 1) != 0 || nameStart + offset + nameBytes > used) return {};
    std::wstring target(nameBytes / sizeof(wchar_t), L'\0');
    std::memcpy(target.data(), data + nameStart + offset, nameBytes);
    if (target.find_first_of(L"/") != target.npos || target.find(L'\0') != target.npos) return {};
    if (flags == 0 && target.starts_with(L"\\??\\")) {
        target.erase(0, 4);
        if (target.size() >= 3 && target[1] == L':' && target[2] == L'\\') return target;
    } else if (flags == 1 && target.front() != L'\\' && target.find(L':') == target.npos) {
        return std::wstring(parent) + target;
    }
    return {};
}

// Check parents top-down so an offline directory is detected before touching
// any child. Resolve only directory symlinks/junctions with local DOS targets
// ourselves, so opening a child never implicitly follows a remote link.
// For saving, keep each ordinary parent open without share-delete.
PathState checkParents(std::wstring& path, std::vector<Handle>* pins = nullptr) {
    unsigned hops = 0;
    for (size_t i = path.find(L'\\', 7); i != path.npos;) {
        path[i] = L'\0';
        DWORD attributes = pathAttributes(path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & cloudAttributes) != 0) {
            path[i] = L'\\';
            return PathState::Cloud;
        }
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (attributes & FILE_ATTRIBUTE_DEVICE)) {
            path[i] = L'\\';
            return PathState::Unavailable;
        }
        if (pins || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            Handle dir(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT |
                FILE_FLAG_OPEN_NO_RECALL, nullptr));
            FILE_ATTRIBUTE_TAG_INFO info{};
            if (!dir || GetFileType(dir) != FILE_TYPE_DISK ||
                !GetFileInformationByHandleEx(dir, FileAttributeTagInfo, &info, sizeof(info))) {
                path[i] = L'\\';
                return PathState::Unavailable;
            }
            attributes = info.FileAttributes;
            if (attributes & cloudAttributes) {
                path[i] = L'\\';
                return PathState::Cloud;
            }
            if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_DEVICE)) {
                path[i] = L'\\';
                return PathState::Unavailable;
            }
            if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                path[i] = L'\\';
                if (pins) return PathState::Linked;
                if (++hops > 32 || (info.ReparseTag != IO_REPARSE_TAG_SYMLINK && info.ReparseTag != IO_REPARSE_TAG_MOUNT_POINT))
                    return PathState::Unavailable;
                const size_t parentEnd = path.rfind(L'\\', i - 1) + 1;
                std::wstring target = linkSubstitute(dir, info.ReparseTag,
                    std::wstring_view(path).substr(4, parentEnd - 4));
                if (target.empty()) return PathState::Unavailable;
                if (target.back() == L'\\') target.pop_back();
                target.append(path, i, path.npos);
                std::wstring normalized;
                if (!normalizeLocalPath(target, normalized)) return PathState::Unavailable;
                path = extendedPath(normalized);
                i = path.find(L'\\', 7);
                continue;
            } else if (pins) {
                pins->push_back(std::move(dir));
            }
        }
        path[i] = L'\\';
        i = path.find(L'\\', i + 1);
    }
    return hops ? PathState::Linked : PathState::Local;
}

bool localLinkTarget(HANDLE file) {
    wchar_t prefix[MAX_PATH]{};
    DWORD size = GetFinalPathNameByHandleW(file, prefix, ARRAYSIZE(prefix), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (size >= ARRAYSIZE(prefix)) {
        std::wstring path(size, L'\0');
        const DWORD length = GetFinalPathNameByHandleW(file, path.data(), size, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (length < 7 || length >= size) return false;
        std::copy_n(path.data(), 7, prefix);
        size = length;
    }
    if (size < 7 || std::wstring_view(prefix, 4) != L"\\\\?\\" || prefix[5] != L':' || prefix[6] != L'\\') return false;
    const wchar_t root[] = {prefix[4], L':', L'\\', L'\0'};
    return localDrive(root);
}

Handle openFile(const std::wstring& path, DWORD access, DWORD share) {
    return Handle(CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr));
}

uint64_t joinParts(DWORD high, DWORD low) { return (static_cast<uint64_t>(high) << 32) | low; }

FileIdentity identityOf(HANDLE handle, BY_HANDLE_FILE_INFORMATION* details = nullptr) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)) return {};
    if (details) *details = info;
    return {joinParts(info.nFileSizeHigh, info.nFileSizeLow),
        joinParts(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime),
        info.dwVolumeSerialNumber, joinParts(info.nFileIndexHigh, info.nFileIndexLow), true};
}

bool sameFile(const FileIdentity& a, const FileIdentity& b) {
    return a.valid && b.valid && a.volumeSerial == b.volumeSerial && a.fileIndex == b.fileIndex;
}

bool sameVersion(const FileIdentity& a, const FileIdentity& b) {
    return sameFile(a, b) && a.size == b.size && a.lastWriteTime == b.lastWriteTime;
}

void status(PreviewDocument& doc, NoticeKind kind, const wchar_t* code) {
    doc.kind = PreviewKind::Status;
    doc.noticeKind = kind;
    doc.noticeCode = code;
}

bool readRange(HANDLE file, uint64_t start, unsigned char* buffer, size_t size) {
    if (size == 0) return true;
    LARGE_INTEGER offset{};
    offset.QuadPart = static_cast<LONGLONG>(start);
    if (!SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)) return false;
    DWORD read = 0;
    return ReadFile(file, buffer, static_cast<DWORD>(size), &read, nullptr) && read == size;
}

enum class Encoding { Utf8, Utf8Bom, Utf16Le, Utf16Be, Gbk };
bool wideEncoding(Encoding encoding) { return encoding == Encoding::Utf16Le || encoding == Encoding::Utf16Be; }
constexpr const char* encodingNames[] = {"utf-8", "utf-8-bom", "utf-16le", "utf-16be", "gbk"};

size_t bomSize(Encoding encoding) {
    if (wideEncoding(encoding)) return 2;
    return encoding == Encoding::Utf8Bom ? 3 : 0;
}

bool highSurrogate(wchar_t c) { return c >= 0xd800 && c <= 0xdbff; }
bool lowSurrogate(wchar_t c) { return c >= 0xdc00 && c <= 0xdfff; }
bool continuation(unsigned char c) { return (c & 0xc0) == 0x80; }
bool gbkLead(unsigned char c) { return c >= 0x81 && c <= 0xfe; }
bool gbkTrail(unsigned char c) { return c >= 0x40 && c <= 0xfe && c != 0x7f; }

size_t gbkStep(const unsigned char* bytes, size_t i, size_t end) {
    if (bytes[i] <= 0x80) return 1;
    return gbkLead(bytes[i]) && i + 1 < end && gbkTrail(bytes[i + 1]) ? 2 : 0;
}

bool validGbk(const unsigned char* bytes, size_t begin, size_t end) {
    for (size_t i = begin; i < end;) {
        const size_t step = gbkStep(bytes, i, end);
        if (step == 0) return false;
        i += step;
    }
    return true;
}

wchar_t wideAt(const unsigned char* bytes, size_t i, Encoding encoding) {
    const bool be = encoding == Encoding::Utf16Be;
    return static_cast<wchar_t>((bytes[i + (be ? 0 : 1)] << 8) | bytes[i + (be ? 1 : 0)]);
}

size_t trimPageEnd(const unsigned char* bytes, size_t begin, size_t end, Encoding encoding) {
    if (wideEncoding(encoding)) {
        end -= (end - begin) % 2;
        if (end > begin && highSurrogate(wideAt(bytes, end - 2, encoding))) end -= 2;
        if (end > begin && wideAt(bytes, end - 2, encoding) == L'\r') end -= 2;
    } else {
        if (encoding == Encoding::Gbk) {
            // Lead/trail byte ranges overlap, so follow the byte pairs from
            // the known start instead of guessing from the last byte.
            for (size_t i = begin; i < end; ++i) {
                if (!gbkLead(bytes[i])) continue;
                if (++i == end) { --end; break; }
            }
        } else if (end > begin) {
            size_t lead = end - 1;
            while (lead > begin && end - lead <= 3 && continuation(bytes[lead])) --lead;
            const auto c = bytes[lead];
            const size_t length = c >= 0xf0 && c <= 0xf4 ? 4 :
                c >= 0xe0 && c <= 0xef ? 3 : c >= 0xc2 && c <= 0xdf ? 2 : 1;
            if (end - lead < length) end = lead;
        }
        if (end > begin && bytes[end - 1] == '\r') --end;
    }
    return end;
}

// Backward paging starts near the end of the same bounded window, with
// enough look-behind to keep a CRLF pair together and avoid split code points.
size_t pageStart(const unsigned char* bytes, uint64_t offset, size_t size, Encoding encoding) {
    if (offset == 0) return bomSize(encoding);
    if (encoding == Encoding::Gbk) {
        // The left edge can be a lead byte or the trail of the preceding
        // character. Use the known right seam to disambiguate. If both
        // parses work, use only their shared, unambiguous suffix.
        const bool aligned = validGbk(bytes, 0, size);
        const bool split = gbkTrail(bytes[0]) && validGbk(bytes, 1, size);
        if (!split) return aligned ? 0 : size;
        if (!aligned) return 1;
        size_t a = 0, b = 1;
        while (a != b) {
            if (a < b) a += gbkStep(bytes, a, size);
            else b += gbkStep(bytes, b, size);
        }
        return a;
    }
    const size_t probe = (std::min)(size, size_t{4});
    size_t start = probe;
    if (wideEncoding(encoding)) {
        start += static_cast<size_t>((offset + start) % 2);
        if (start + 1 < size && lowSurrogate(wideAt(bytes, start, encoding))) start += 2;
        if (start + 1 < size && wideAt(bytes, start, encoding) == L'\n' && wideAt(bytes, start - 2, encoding) == L'\r')
            start -= 2;
    } else {
        while (start < size && continuation(bytes[start])) ++start;
        if (start > 0 && start < size && bytes[start] == '\n' && bytes[start - 1] == '\r') --start;
    }
    return start;
}

bool textUnit(wchar_t ch) {
    return (ch >= L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n') &&
        !(ch >= 0x7f && ch <= 0x9f) && ch != 0xfffe && ch != 0xffff;
}

enum class DecodeResult { Good, BadEncoding, Binary };

DecodeResult decodeText(const unsigned char* bytes, size_t count, Encoding encoding, std::wstring& body,
    LineEnding& lineEnding, size_t& lines) {
    if (count == 0) {
        body.clear();
    } else if (wideEncoding(encoding)) {
        if (count % 2 != 0) return DecodeResult::BadEncoding;
        body.resize(count / 2);
        for (size_t i = 0; i < body.size(); ++i) body[i] = wideAt(bytes, 2 * i, encoding);
    } else {
        // UTF-8 and GBK both produce at most one UTF-16 code unit per input byte.
        if (encoding == Encoding::Gbk && !validGbk(bytes, 0, count)) return DecodeResult::BadEncoding;
        body.resize(count);
        const int chars = MultiByteToWideChar(encoding == Encoding::Gbk ? 936 : CP_UTF8, MB_ERR_INVALID_CHARS,
            reinterpret_cast<const char*>(bytes), static_cast<int>(count), body.data(), static_cast<int>(count));
        if (chars == 0) return DecodeResult::BadEncoding;
        body.resize(static_cast<size_t>(chars));
    }
    lineEnding = LineEnding::Lf;
    lines = 1;
    size_t write = 0;
    for (size_t i = 0; i < body.size(); ++i) {
        const wchar_t ch = body[i];
        if (!textUnit(ch)) return DecodeResult::Binary;
        if (lowSurrogate(ch)) return DecodeResult::BadEncoding;
        if (highSurrogate(ch)) {
            if (i + 1 == body.size() || !lowSurrogate(body[i + 1])) return DecodeResult::BadEncoding;
            body[write++] = ch;
            body[write++] = body[++i];
        } else if (ch == L'\r' || ch == L'\n') {
            if (ch == L'\r' && i + 1 < body.size() && body[i + 1] == L'\n') {
                ++i;
                lineEnding = LineEnding::CrLf;
            }
            body[write++] = L'\n';
            ++lines;
        } else {
            body[write++] = ch;
        }
    }
    body.resize(write);
    return DecodeResult::Good;
}

void highlight(PreviewDocument& doc, size_t lines) {
    if (doc.textBody.size() <= 65536 && lines <= 1500) tokenizeSyntax(doc.textBody, doc.extension, doc.syntaxSpans);
    else doc.syntaxSpans.clear();
}

bool knownText(std::wstring_view ext, std::wstring_view name) {
    return listed(L"txt text md markdown rst adoc org log csv tsv json jsonc jsonl yaml yml toml ini env xml sql css scss less "
        L"c h cpp hpp cs java go rs swift kt vue svelte js mjs cjs ts tsx jsx py ps1 psm1 sh bash zsh "
        L"bat cmd html htm svg reg vbs lua pl rb php", ext) ||
        listed(L"readme license dockerfile makefile .gitignore .gitattributes .env.example", name) ||
        name.starts_with(L".env.");
}

struct TempFile {
    std::wstring path;
    ~TempFile() { if (!path.empty()) DeleteFileW(path.c_str()); }
};

} // namespace

bool canOpenLocalHtml(const std::wstring& input) {
    const auto dot = input.rfind(L'.');
    if (dot == input.npos || (_wcsicmp(input.c_str() + dot, L".html") &&
                              _wcsicmp(input.c_str() + dot, L".htm"))) return false;
    std::wstring path;
    if (!normalizeLocalPath(input, path) || path != input ||
        GetDriveTypeW(path.substr(0, 3).c_str()) != DRIVE_FIXED) return false;
    path = extendedPath(path);
    if (checkParents(path) != PathState::Local) return false;
    const auto attrs = pathAttributes(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & (cloudAttributes | unsafeLeaf));
}

PreviewDocument inspectFile(const std::wstring& input, bool readOnly, bool zh) {
    PreviewDocument doc;
    doc.sourcePath = input;
    doc.displayName = input.substr(input.find_last_of(L"\\/") + 1);
    doc.zh = zh;
    doc.readOnly = readOnly;
    std::wstring path;
    if (!normalizeLocalPath(input, path)) {
        doc.openable = doc.locatable = false;
        status(doc, NoticeKind::Failed, L"file-unavailable");
        return doc;
    }
    doc.sourcePath = path;
    doc.displayName = path.substr(path.find_last_of(L'\\') + 1);
    std::wstring name = doc.displayName;
    std::transform(name.begin(), name.end(), name.begin(), asciiLower);
    const size_t dot = name.find_last_of(L'.');
    if (dot != name.npos) doc.extension = name.substr(dot + 1);
    path = extendedPath(path);

    const PathState parents = checkParents(path);
    const bool linked = parents == PathState::Linked;
    if (linked) {
        doc.readOnly = true;
        doc.readOnlyReason = L"directory-link";
    }
    uint64_t enumeratedSize = 0;
    const DWORD attributes = (parents == PathState::Local || linked) ?
        pathAttributes(path.c_str(), &enumeratedSize) : INVALID_FILE_ATTRIBUTES;
    if (parents == PathState::Cloud || (attributes != INVALID_FILE_ATTRIBUTES && (attributes & cloudAttributes))) {
        doc.openable = false;
        status(doc, NoticeKind::Limit, L"cloud-only");
        return doc;
    }
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) {
        doc.openable = false;
        status(doc, NoticeKind::Failed, L"file-unavailable");
        return doc;
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        doc.locatable = false;
        status(doc, NoticeKind::Unsupported, L"unsupported");
        return doc;
    }

    const bool image = listed(L"jpg jpeg png webp bmp gif ico tif tiff heic heif avif psd", doc.extension);
    const bool archive = listed(L"zip rar tar 7z iso gz tgz bz2 xz", doc.extension);
    const bool office = officeKindForExtension(doc.extension) != OfficeKind::Unknown || isTextPackage(doc.extension);
    const bool audio = listed(L"mp3 wav m4a flac ogg aac wma", doc.extension);
    const bool video = listed(L"mp4 m4v mov webm mkv avi wmv", doc.extension);
    const bool message = listed(L"eml ics vcf rtf", doc.extension);
    const bool details = listed(L"exe cer torrent", doc.extension);
    if (message || details) doc.readOnly = true;
    const bool text = details || message || knownText(doc.extension, name);
    bool writable = false;
    Handle file;
    if (text && enumeratedSize <= textLimit && !doc.readOnly && !(attributes & FILE_ATTRIBUTE_READONLY)) {
        file = openFile(path, GENERIC_READ | FILE_WRITE_DATA, FILE_SHARE_READ | FILE_SHARE_DELETE);
        writable = static_cast<bool>(file);
    }
    if (!file) file = openFile(path, text ? GENERIC_READ : FILE_READ_ATTRIBUTES, shared);
    BY_HANDLE_FILE_INFORMATION info{};
    if (file && GetFileType(file) == FILE_TYPE_DISK) doc.identity = identityOf(file, &info);
    if (info.dwFileAttributes & cloudAttributes) {
        doc.openable = false;
        status(doc, NoticeKind::Limit, L"cloud-only");
        return doc;
    }
    if (!doc.identity.valid || (info.dwFileAttributes & unsafeLeaf) || (linked && !localLinkTarget(file))) {
        doc.openable = false;
        status(doc, NoticeKind::Failed, L"file-unavailable");
        return doc;
    }
    doc.fileSize = doc.identity.size;
    if (archive || office || audio || video) {
        doc.kind = archive ? PreviewKind::Archive : office ? PreviewKind::Office :
            audio ? PreviewKind::Audio : PreviewKind::Video;
        doc.readOnly = true;
        return doc;
    }
    if (image) {
        if (doc.fileSize > imageLimit) status(doc, NoticeKind::Limit, L"too-large");
        else doc.kind = PreviewKind::Image;
        return doc;
    }
    if (!text) {
        status(doc, NoticeKind::Unsupported, L"unsupported");
        return doc;
    }

    const size_t count = static_cast<size_t>((std::min)(doc.fileSize, uint64_t{textLimit}));
    // Read exactly the preview budget into one buffer; never copy or stage the prefix.
    auto bytes = std::make_unique_for_overwrite<unsigned char[]>(count);
    if (!readRange(file, 0, bytes.get(), count) || !sameVersion(doc.identity, identityOf(file))) {
        status(doc, NoticeKind::Failed, L"file-unavailable");
        return doc;
    }
    if (details) {
        if (doc.extension == L"exe") doc.openable = false;
        doc.textBody = fp::info::describe(doc.extension, {reinterpret_cast<const char*>(bytes.get()), count});
        if (doc.textBody.empty()) status(doc, NoticeKind::Unsupported, L"unsupported");
        else doc.kind = PreviewKind::Text;
        return doc;
    }
    Encoding encoding = Encoding::Utf8;
    if (count >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) encoding = Encoding::Utf8Bom;
    else if (count >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe) encoding = Encoding::Utf16Le;
    else if (count >= 2 && bytes[0] == 0xfe && bytes[1] == 0xff) encoding = Encoding::Utf16Be;

    const bool truncated = doc.fileSize > count;
    const size_t begin = bomSize(encoding);
    size_t end = count;
    size_t lines = 0;
    const auto decodeHead = [&] {
        end = truncated ? trimPageEnd(bytes.get(), begin, count, encoding) : count;
        return decodeText(bytes.get() + begin, end - begin, encoding, doc.textBody, doc.lineEnding, lines);
    };
    DecodeResult decoded = decodeHead();
    if (decoded == DecodeResult::BadEncoding && encoding == Encoding::Utf8) {
        encoding = Encoding::Gbk;
        decoded = decodeHead();
    }
    if (decoded != DecodeResult::Good) {
        std::wstring{}.swap(doc.textBody);
        status(doc, NoticeKind::Failed, L"invalid-text");
        return doc;
    }
    doc.kind = PreviewKind::Text;
    doc.encoding = encodingNames[static_cast<size_t>(encoding)];
    doc.hasUtf8Bom = encoding == Encoding::Utf8Bom;
    doc.truncated = truncated;
    if (truncated) doc.textPaging = TextPagingInfo{doc.fileSize, 0, end, false, true};
    doc.editable = !truncated && writable && info.nNumberOfLinks == 1 && !(info.dwFileAttributes & FILE_ATTRIBUTE_READONLY);
    doc.manualSave = doc.editable && (listed(L"json jsonc jsonl yaml yml toml ini xml env reg", doc.extension) ||
        name.starts_with(L".env.") || listed(L"dockerfile makefile .gitignore .gitattributes", name));
    if (doc.extension == L"rtf" && !truncated && doc.textBody.starts_with(L"{\\rtf")) {
        auto plain = fp::info::simpleRtf(doc.textBody);
        if (!plain.empty()) doc.textBody = std::move(plain);
    }
    doc.lineNumbers = !message && !listed(L"txt text md markdown rst adoc org log csv tsv", doc.extension) &&
        !listed(L"readme license", name);
    highlight(doc, lines);
    return doc;
}

bool loadTextChunk(PreviewDocument& doc, TextChunkAction action) {
    if (doc.kind != PreviewKind::Text || !doc.textPaging || !doc.identity.valid) return false;
    std::wstring path;
    if (!normalizeLocalPath(doc.sourcePath, path)) return false;
    path = extendedPath(path);
    const PathState parents = checkParents(path);
    if (parents != PathState::Local && parents != PathState::Linked) return false;
    const DWORD attributes = pathAttributes(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (cloudAttributes | unsafeLeaf))) return false;
    Handle file = openFile(path, GENERIC_READ, shared);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!file || (parents == PathState::Linked && !localLinkTarget(file)) ||
        !sameVersion(doc.identity, identityOf(file, &info)) || (info.dwFileAttributes & (cloudAttributes | unsafeLeaf)))
        return false;

    const uint64_t total = doc.identity.size;
    uint64_t offset = 0;
    uint64_t limit = total;
    bool backward = false;
    switch (action) {
    case TextChunkAction::Head: break;
    case TextChunkAction::Next:
        if (!doc.textPaging->hasNext) return false;
        offset = doc.textPaging->chunkEnd;
        break;
    case TextChunkAction::Prev:
        if (!doc.textPaging->hasPrevious) return false;
        limit = doc.textPaging->chunkStart;
        backward = true;
        break;
    case TextChunkAction::Tail: backward = true; break;
    default: return false;
    }
    if (backward && limit > textLimit) offset = limit - textLimit;
    if (offset >= limit || limit > total) return false;
    const size_t count = static_cast<size_t>((std::min)(limit - offset, uint64_t{textLimit}));
    auto bytes = std::make_unique_for_overwrite<unsigned char[]>(count);
    if (!readRange(file, offset, bytes.get(), count) || !sameVersion(doc.identity, identityOf(file))) return false;
    const auto enc = std::find(std::begin(encodingNames), std::end(encodingNames), std::string_view(doc.encoding));
    if (enc == std::end(encodingNames)) return false;
    const auto encoding = static_cast<Encoding>(enc - std::begin(encodingNames));
    const size_t begin = backward ? pageStart(bytes.get(), offset, count, encoding) : offset ? 0 : bomSize(encoding);
    if (begin >= count) return false;
    const size_t end = !backward && offset + count < total ? trimPageEnd(bytes.get(), begin, count, encoding) : count;
    std::wstring body;
    LineEnding lineEnding;
    size_t lines;
    if (begin >= end || decodeText(bytes.get() + begin, end - begin, encoding, body, lineEnding, lines) !=
        DecodeResult::Good) return false;
    const uint64_t actualStart = offset == 0 ? 0 : offset + begin;
    doc.textBody = std::move(body);
    doc.textPaging = TextPagingInfo{total, actualStart, offset + end, actualStart != 0, offset + end < total};
    highlight(doc, lines);
    return true;
}

PreviewDocument textSaveSnapshot(const PreviewDocument& doc, std::wstring_view draft) {
    PreviewDocument snapshot;
    snapshot.kind = doc.kind;
    snapshot.sourcePath = doc.sourcePath;
    snapshot.identity = doc.identity;
    snapshot.extension = doc.extension;
    snapshot.lineEnding = doc.lineEnding;
    snapshot.hasUtf8Bom = doc.hasUtf8Bom;
    snapshot.readOnly = doc.readOnly;
    snapshot.truncated = doc.truncated;
    snapshot.editable = doc.editable;
    snapshot.manualSave = doc.manualSave;
    snapshot.textBody = draft;
    return snapshot;
}

SaveOutcome saveTextDocument(PreviewDocument& doc, const std::wstring& newBodyLf) {
    if (doc.kind != PreviewKind::Text || doc.readOnly || !doc.identity.valid) return SaveOutcome::Invalid;
    if (doc.truncated || newBodyLf.size() > textLimit) return SaveOutcome::Limit;
    if (!doc.editable) return SaveOutcome::Invalid;

    for (const wchar_t ch : newBodyLf) {
        if (!textUnit(ch) || ch == L'\r') return SaveOutcome::Invalid;
    }
    const int chars = static_cast<int>(newBodyLf.size());
    const int utf8Size = chars == 0 ? 0 : WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        newBodyLf.data(), chars, nullptr, 0, nullptr, nullptr);
    if (chars != 0 && utf8Size == 0) return SaveOutcome::Invalid;
    const size_t extra = doc.lineEnding == LineEnding::CrLf ?
        static_cast<size_t>(std::count(newBodyLf.begin(), newBodyLf.end(), L'\n')) : 0;
    const size_t bom = doc.hasUtf8Bom ? 3 : 0;
    const size_t size = static_cast<size_t>(utf8Size) + bom + extra;
    if (size > textLimit) return SaveOutcome::Limit;
    auto bytes = std::make_unique_for_overwrite<char[]>(size);
    if (bom) std::copy_n("\xef\xbb\xbf", bom, bytes.get());
    if (chars && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, newBodyLf.data(), chars,
        bytes.get() + bom, utf8Size, nullptr, nullptr) != utf8Size) return SaveOutcome::Invalid;
    if (extra) {
        size_t read = bom + static_cast<size_t>(utf8Size);
        size_t write = size;
        while (read > bom) {
            const char ch = bytes[--read];
            bytes[--write] = ch;
            if (ch == '\n') bytes[--write] = '\r';
        }
    }

    std::wstring path;
    if (!normalizeLocalPath(doc.sourcePath, path)) return SaveOutcome::Invalid;
    path = extendedPath(path);
    std::vector<Handle> pins;
    if (checkParents(path, &pins) != PathState::Local) return SaveOutcome::Conflict;
    const DWORD attributes = pathAttributes(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (cloudAttributes | unsafeLeaf))) return SaveOutcome::Conflict;
    // Deny other data writers while checking the snapshot and replacing it.
    constexpr DWORD replaceShare = FILE_SHARE_READ | FILE_SHARE_DELETE;
    Handle original = openFile(path, GENERIC_READ | FILE_WRITE_DATA, replaceShare);
    if (!original) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_SHARING_VIOLATION ?
            SaveOutcome::Conflict : SaveOutcome::Error;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!sameVersion(doc.identity, identityOf(original, &info)) || info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (cloudAttributes | unsafeLeaf | FILE_ATTRIBUTE_READONLY))) return SaveOutcome::Conflict;

    // Apply the source DACL before any bytes are written to the temporary file.
    DWORD securitySize = 0;
    constexpr SECURITY_INFORMATION daclInfo = DACL_SECURITY_INFORMATION;
    GetKernelObjectSecurity(original, daclInfo, nullptr, 0, &securitySize);
    if (securitySize == 0) return SaveOutcome::Error;
    auto sourceSecurity = std::make_unique_for_overwrite<unsigned char[]>(securitySize);
    if (!GetKernelObjectSecurity(original, daclInfo, sourceSecurity.get(), securitySize, &securitySize))
        return SaveOutcome::Error;
    PACL dacl = nullptr;
    BOOL present = FALSE, defaulted = FALSE;
    SECURITY_DESCRIPTOR descriptor{};
    if (!GetSecurityDescriptorDacl(sourceSecurity.get(), &present, &dacl, &defaulted) ||
        !InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&descriptor, present, dacl, FALSE) ||
        !SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) return SaveOutcome::Error;
    SECURITY_ATTRIBUTES security{sizeof(security), &descriptor, FALSE};

    GUID id{};
    wchar_t guid[40]{};
    if (FAILED(CoCreateGuid(&id)) || StringFromGUID2(id, guid, ARRAYSIZE(guid)) == 0) return SaveOutcome::Error;
    const std::wstring tempPath = path.substr(0, path.find_last_of(L'\\') + 1) + L".flashpeek-" + guid;
    TempFile temp;
    {
        Handle output(CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, &security, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!output) return SaveOutcome::Error;
        temp.path = tempPath;
        DWORD written = 0;
        if ((size != 0 && (!WriteFile(output, bytes.get(), static_cast<DWORD>(size), &written, nullptr) ||
            written != size)) || !FlushFileBuffers(output)) return SaveOutcome::Error;
    }
    FileIdentity replacementId;
    {
        Handle replacement = openFile(tempPath, FILE_READ_ATTRIBUTES, shared);
        Handle latest = openFile(path, FILE_READ_ATTRIBUTES, shared);
        if (!latest || !sameVersion(doc.identity, identityOf(latest))) return SaveOutcome::Conflict;
        if (!replacement || !(replacementId = identityOf(replacement)).valid) return SaveOutcome::Error;
    }

    // Keep a recovery name for the original if ReplaceFile cannot complete
    // after renaming it. Never overwrite an intervening file during recovery.
    const std::wstring recovery = tempPath + L".original";
    if (!ReplaceFileW(path.c_str(), tempPath.c_str(), recovery.c_str(), 0, nullptr, nullptr)) {
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            MoveFileExW(recovery.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH);
        return SaveOutcome::Error;
    }
    temp.path.clear();
    DeleteFileW(recovery.c_str());
    Handle saved = openFile(path, FILE_READ_ATTRIBUTES, shared);
    const FileIdentity savedId = saved ? identityOf(saved) : FileIdentity{};
    // Do not adopt another process's snapshot if it replaced our save.
    doc.identity = sameVersion(replacementId, savedId) ? savedId : replacementId;
    doc.fileSize = size;
    if (&doc.textBody != &newBodyLf) doc.textBody = newBodyLf;
    doc.encoding = doc.hasUtf8Bom ? "utf-8-bom" : "utf-8";
    highlight(doc, 1 + static_cast<size_t>(std::count(doc.textBody.begin(), doc.textBody.end(), L'\n')));
    return SaveOutcome::Saved;
}

void tokenizeSyntax(const std::wstring& body, const std::wstring& ext, std::vector<SyntaxSpan>& out) {
    struct Language {
        std::wstring_view extensions, keywords, types;
        bool slash = false, hash = false, sql = false, markup = false;
    };
    static constexpr Language languages[] = {
        {L"c h cpp hpp cs", L"alignas alignof asm async await auto break case catch class concept const consteval constexpr "
            L"constinit continue default delegate delete do else enum explicit export extern false finally fixed for foreach friend "
            L"goto if implicit inline interface internal is lock namespace new noexcept nullptr operator override private protected "
            L"public readonly ref requires return sealed sizeof static struct switch template this throw true try typedef typename "
            L"union unsafe using virtual volatile where while yield", L"bool byte char char8_t char16_t char32_t decimal double dynamic "
            L"float int long object sbyte short signed string uint ulong unsigned ushort var void wchar_t size_t", true},
        {L"js mjs cjs ts tsx jsx vue svelte", L"as async await break case catch class const continue debugger declare default delete "
            L"do else enum export extends false finally for from function if implements import in instanceof interface let new null "
            L"of private protected public readonly return static super switch this throw true try type typeof undefined var void while with yield",
            L"any bigint boolean Date never number Object Promise Record string symbol unknown Array Map Set", true},
        {L"py", L"and as assert async await break class continue def del elif else except False finally for from global if import in "
            L"is lambda match None nonlocal not or pass raise return True try while with yield",
            L"bool bytes bytearray dict float int list object set str tuple", false, true},
        {L"rs", L"as async await break const continue crate dyn else enum extern false fn for if impl in let loop match mod move mut "
            L"pub ref return self Self static struct super trait true type unsafe use where while",
            L"bool char f32 f64 i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize str String Option Result Vec", true},
        {L"go", L"break case chan const continue default defer else fallthrough false for func go goto if import interface map nil "
            L"package range return select struct switch true type var",
            L"any bool byte complex64 complex128 error float32 float64 int int8 int16 int32 int64 rune string uint uint8 uint16 uint32 uint64 uintptr", true},
        {L"json jsonc jsonl", L"false null true", L"", true},
        {L"yaml yml toml ini env", L"false no null off on true yes", L"", false, true},
        {L"sql", L"add all alter and as asc begin between by case commit create default delete desc distinct drop else end exists "
            L"false from group having in index inner insert into is join left like limit not null on or order outer primary references "
            L"right rollback select set table then true union unique update values view when where with",
            L"bigint blob boolean char date decimal double int integer numeric real text timestamp varchar", true, false, true},
        {L"html htm xml svg", L"", L"", false, false, false, true},
        {L"css scss less", L"important inherit initial media none supports unset", L"auto block flex grid inline relative absolute fixed", true},
        {L"ps1 psm1", L"begin break catch class continue do else elseif end enum exit filter finally for foreach function if "
            L"in param process return switch throw trap try until using while", L"bool byte datetime double hashtable int long object string void", false, true},
        {L"sh bash zsh", L"case do done elif else esac export fi for function if in local readonly return select set then trap "
            L"unset until while", L"", false, true},
        {L"java kt swift php", L"as break case catch class const continue default do else enum extends false finally for fun "
            L"func if implements import in interface new null package private protected public return static super switch this "
            L"throw throws true try val var void while", L"boolean bool byte char double float int long short string String", true},
        {L"rb pl dockerfile makefile gitignore gitattributes", L"", L"", false, true},
    };
    out.clear();
    const Language* language = nullptr;
    for (const auto& candidate : languages) {
        if (listed(candidate.extensions, ext)) { language = &candidate; break; }
    }
    if (!language) return;

    const auto digit = [](wchar_t c) { return c >= L'0' && c <= L'9'; };
    const auto identifierStart = [](wchar_t c) {
        return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'_' || c == L'$' || c >= 0x80;
    };
    const size_t limit = (std::min)(body.size(), static_cast<size_t>((std::numeric_limits<uint32_t>::max)()));
    const std::wstring_view source(body.data(), limit);
    const bool powershell = ext == L"ps1" || ext == L"psm1";
    constexpr wchar_t backtick = 0x60;
    bool tagWord = false;
    auto emit = [&](size_t start, size_t end, TokenKind kind) {
        out.push_back({static_cast<uint32_t>(start), static_cast<uint32_t>(end - start), kind});
    };
    for (size_t i = 0; i < limit;) {
        const size_t start = i;
        const wchar_t ch = source[i++];
        const wchar_t next = i < limit ? source[i] : 0;
        if ((language->slash && ch == L'/' && next == L'/') ||
            (language->hash && ch == L'#') || (language->sql && ch == L'-' && next == L'-')) {
            while (i < limit && source[i] != L'\n') ++i;
            emit(start, i, TokenKind::Comment);
        } else if ((language->slash && ch == L'/' && next == L'*') ||
                   (powershell && ch == L'<' && next == L'#') ||
                   (language->markup && ch == L'<' && source.substr(start, 4) == L"<!--")) {
            const auto end = language->markup ? L"-->" : powershell ? L"#>" : L"*/";
            const auto marker = std::wstring_view(end);
            const size_t after = source.find(marker, start + (language->markup ? 4 : 2));
            i = after == source.npos ? limit : after + marker.size();
            emit(start, i, TokenKind::Comment);
        } else if (ch == L'"' || ch == L'\'' || ch == backtick) {
            // Rust lifetimes look like character literals without a closing quote.
            if (ext == L"rs" && ch == L'\'' && identifierStart(next) &&
                (i + 1 >= limit || source[i + 1] != L'\'')) continue;
            while (i < limit) {
                const wchar_t c = source[i++];
                if (c == (powershell && ch == L'"' ? backtick : L'\\') && i < limit) ++i;
                else if (c == ch) {
                    if ((language->sql || powershell) && i < limit && source[i] == ch) ++i;
                    else break;
                } else if (c == L'\n' && ch != backtick && !language->markup) break;
            }
            emit(start, i, TokenKind::String);
        } else if (digit(ch) || (ch == L'.' && digit(next))) {
            const wchar_t base = ch == L'0' ? asciiLower(next) : 0;
            if (base == L'x' || base == L'b' || base == L'o') {
                ++i;
                while (i < limit) {
                    const wchar_t c = asciiLower(source[i]);
                    if (c == L'_' || (digit(c) && (base == L'x' || (base == L'b' ? c < L'2' : c < L'8'))) ||
                        (base == L'x' && c >= L'a' && c <= L'f')) ++i;
                    else break;
                }
            } else {
                while (i < limit && (digit(source[i]) || source[i] == L'_')) ++i;
                if (ch != L'.' && i + 1 < limit && source[i] == L'.' && digit(source[i + 1])) {
                    ++i;
                    while (i < limit && (digit(source[i]) || source[i] == L'_')) ++i;
                }
                if (i < limit && asciiLower(source[i]) == L'e') {
                    size_t exponent = i + 1;
                    if (exponent < limit && (source[exponent] == L'+' || source[exponent] == L'-')) ++exponent;
                    if (exponent < limit && digit(source[exponent])) {
                        i = exponent + 1;
                        while (i < limit && (digit(source[i]) || source[i] == L'_')) ++i;
                    }
                }
            }
            emit(start, i, TokenKind::Number);
        } else if (language->markup && ch == L'<') {
            tagWord = true;
            if (next == L'/' || next == L'!' || next == L'?') ++i;
        } else if (identifierStart(ch)) {
            while (i < limit && (identifierStart(source[i]) || digit(source[i]) ||
                (language->markup && (source[i] == L'-' || source[i] == L':')))) ++i;
            auto word = source.substr(start, i - start);
            wchar_t lower[32];
            if ((language->sql || powershell) && word.size() <= ARRAYSIZE(lower)) {
                std::transform(word.begin(), word.end(), lower, asciiLower);
                word = std::wstring_view(lower, word.size());
            }
            if (tagWord || listed(language->keywords, word)) emit(start, i, TokenKind::Keyword);
            else if (listed(language->types, word)) emit(start, i, TokenKind::Type);
            tagWord = false;
        } else if (ch == L'>') {
            tagWord = false;
        }
    }
}

bool isSystemDarkTheme() {
    DWORD light = 1;
    DWORD size = sizeof(light);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) == ERROR_SUCCESS && light == 0;
}

bool isSystemReducedMotion() {
    BOOL animation = TRUE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animation, 0) && !animation;
}

bool isChineseLocale() { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE; }

} // namespace fp
