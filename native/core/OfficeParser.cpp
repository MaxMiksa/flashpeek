#include "Crc32.h"
#include "OfficeParser.h"
#include "Deflate.h"
#ifdef FP_CODECS
#include <libdeflate.h>
#endif

#include <windows.h>
#include <oleauto.h>
#include <xmllite.h>
#include <wrl.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace fp {
namespace {
using Bytes = std::span<const uint8_t>;
using View = std::wstring_view;
using Microsoft::WRL::ComPtr;
using namespace phase3_detail;
constexpr size_t partLimit = 32 * 1024 * 1024, packageLimit = 48 * 1024 * 1024;
constexpr size_t markdownLimit = 160 * 1024, zipDirectoryLimit = 8 * 1024 * 1024;
constexpr size_t rowLimit = 120, excelColumns = 64, sheetLimit = 16, slideLimit = 150;
enum class OfficeError { Invalid, Limit, Protected, Timeout, Legacy };
void need(bool valid) { if (!valid) throw OfficeError::Invalid; }
void check(HRESULT hr) {
    if (hr == SC_E_MAXELEMENTDEPTH || hr == SC_E_MAXENTITYEXPANSION) throw OfficeError::Limit;
    need(SUCCEEDED(hr));
}
struct Budget {
    ULONGLONG start = GetTickCount64();
    const std::atomic_bool* cancelled = nullptr;
    size_t remaining = packageLimit;
    void time() const { if ((cancelled && cancelled->load()) || GetTickCount64() - start >= 2000) throw OfficeError::Timeout; }
    void part(uint64_t size, uint64_t packed) {
        time();
        if (size > partLimit || packed > partLimit + 65536 || size > remaining) throw OfficeError::Limit;
        remaining -= static_cast<size_t>(size);
    }
};

struct Close { void operator()(void* h) const { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } };
class Source {
public:
    explicit Source(const std::wstring& path)
        : file_(CreateFileW(path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr)) {
        constexpr DWORD excluded = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE |
            FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
        BY_HANDLE_FILE_INFORMATION info{};
        need(file_ && file_.get() != INVALID_HANDLE_VALUE && GetFileType(file_.get()) == FILE_TYPE_DISK &&
            GetFileInformationByHandle(file_.get(), &info) && !(info.dwFileAttributes & excluded));
        size = (uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow;
    }
    void read(uint64_t at, std::span<uint8_t> out) {
        need(at <= size && out.size() <= size - at && out.size() <= UINT32_MAX);
        if (out.empty()) return;
        LARGE_INTEGER offset{};
        offset.QuadPart = static_cast<LONGLONG>(at);
        DWORD got = 0;
        need(SetFilePointerEx(file_.get(), offset, nullptr, FILE_BEGIN) &&
            ReadFile(file_.get(), out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size());
    }
    uint64_t size = 0;
private:
    std::unique_ptr<void, Close> file_;
};
uint16_t u16(Bytes b, size_t p) {
    need(p <= b.size() && b.size() - p >= 2);
    return static_cast<uint16_t>(b[p] | (uint32_t{b[p + 1]} << 8));
}
uint32_t u32(Bytes b, size_t p) { return u16(b, p) | (uint32_t{u16(b, p + 2)} << 16); }
uint64_t u64(Bytes b, size_t p) { return u32(b, p) | (uint64_t{u32(b, p + 4)} << 32); }

uint32_t crc32(Bytes data, const Budget& budget) {
    uint32_t crc = UINT32_MAX;
    while (!data.empty()) {
        budget.time();
        const auto block = data.first(std::min<size_t>(data.size(), 65536));
#ifdef FP_CODECS
        crc = ~libdeflate_crc32(~crc, block.data(), block.size());
#else
        crc = updateCrc32(crc, block);
#endif
        data = data.subspan(block.size());
    }
    return ~crc;
}

std::vector<uint8_t> inflate(Bytes compressed, size_t expected, const Budget& budget) {
#ifdef FP_CODECS
    if (expected >= 32768 && expected <= 8u * 1024 * 1024) {
        budget.time();
        std::unique_ptr<libdeflate_decompressor, decltype(&libdeflate_free_decompressor)> codec(
            libdeflate_alloc_decompressor(), libdeflate_free_decompressor);
        std::vector<uint8_t> result(expected);
        size_t used = 0;
        need(codec && libdeflate_deflate_decompress_ex(codec.get(), compressed.data(), compressed.size(),
            result.data(), expected, &used, nullptr) == LIBDEFLATE_SUCCESS && used == compressed.size());
        budget.time();
        return result;
    }
#endif
    try {
        auto result = compression::inflateRaw(compressed, expected, budget.start + 2000, expected, budget.cancelled);
        need(result.size() == expected);
        return result;
    } catch (compression::InflateError error) {
        throw error == compression::InflateError::Timeout ? OfficeError::Timeout : OfficeError::Invalid;
    }
}

struct ZipItem {
    uint64_t offset = 0, size = 0, packed = 0;
    uint32_t crc = 0;
    uint16_t flags = 0, method = 0;
};

class Zip {
public:
    Zip(Source& source, Budget& budget) : source_(source), budget_(budget) {
        const auto n = static_cast<size_t>(std::min<uint64_t>(source.size, 65535 + 22));
        need(n >= 22);
        std::vector<uint8_t> tail(n);
        source.read(source.size - n, tail);
        size_t eocd = n - 22;
        for (;; --eocd) {
            if (u32(tail, eocd) == 0x06054b50 && u16(tail, eocd + 20) == n - eocd - 22) break;
            need(eocd != 0);
        }
        need(!u16(tail, eocd + 4) && !u16(tail, eocd + 6) && u16(tail, eocd + 8) == u16(tail, eocd + 10));
        uint64_t count = u16(tail, eocd + 10), bytes = u32(tail, eocd + 12), offset = u32(tail, eocd + 16);
        auto boundary = source.size - n + eocd;
        if (count == 0xffff || bytes == UINT32_MAX || offset == UINT32_MAX ||
            (offset <= boundary && bytes != boundary - offset)) {
            need(boundary >= 76);
            std::array<uint8_t, 20> locator{};
            source.read(boundary - 20, locator);
            const auto at = u64(locator, 8);
            need(u32(locator, 0) == 0x07064b50 && !u32(locator, 4) && u32(locator, 16) == 1 && at <= boundary - 76);
            std::array<uint8_t, 56> z64{};
            source.read(at, z64);
            need(u32(z64, 0) == 0x06064b50 && u64(z64, 4) == boundary - 32 - at &&
                !u32(z64, 16) && !u32(z64, 20) && u64(z64, 24) == u64(z64, 32));
            need((count == 0xffff || count == u64(z64, 32)) && (bytes == UINT32_MAX || bytes == u64(z64, 40)) &&
                (offset == UINT32_MAX || offset == u64(z64, 48)));
            count = u64(z64, 32); bytes = u64(z64, 40); offset = u64(z64, 48); boundary = at;
        }
        need(offset <= boundary && bytes == boundary - offset);
        if (bytes > zipDirectoryLimit || count > 50000) throw OfficeError::Limit;
        central_ = offset;
        std::vector<uint8_t> directory(static_cast<size_t>(bytes));
        source.read(offset, directory);
        size_t pos = 0;
        for (uint64_t i = 0; i < count; ++i) {
            if ((i & 255) == 0) budget_.time();
            need(directory.size() - pos >= 46);
            const auto h = Bytes(directory).subspan(pos, 46);
            need(u32(h, 0) == 0x02014b50 && !u16(h, 34));
            const auto nameBytes = u16(h, 28), extra = u16(h, 30), comment = u16(h, 32);
            pos += 46;
            const auto variable = size_t{nameBytes} + extra + comment;
            need(nameBytes && variable <= directory.size() - pos);
            const auto* name = reinterpret_cast<const char*>(directory.data() + pos);
            const std::string_view path(name, nameBytes);
            ZipItem item{u32(h, 42), u32(h, 24), u32(h, 20), u32(h, 16), u16(h, 8), u16(h, 10)};
            if (item.size == UINT32_MAX || item.packed == UINT32_MAX || item.offset == UINT32_MAX)
                zip64Extra(Bytes(directory).subspan(pos + nameBytes, extra), item);
            need(item.offset <= central_ && central_ - item.offset >= 30 && item.packed <= central_ - item.offset - 30);
            if (item.flags & 0x2041) throw OfficeError::Protected;
            // Only XML parts can be read later. Nothing is extracted to disk.
            if (path.ends_with(".xml") || path.ends_with(".rels") || path.ends_with(".xhtml")) {
                need(path.find('\0') == path.npos);
                need(parts_.emplace(std::string(path), item).second);
            }
            pos += variable;
        }
        need(pos == directory.size());
    }
    bool has(const std::string& name) const { return parts_.contains(name); }
    const auto& parts() const { return parts_; }
    std::vector<uint8_t> read(const std::string& name) {
        const auto it = parts_.find(name);
        need(it != parts_.end());
        const auto& item = it->second;
        budget_.part(item.size, item.packed);
        std::array<uint8_t, 30> local{};
        source_.read(item.offset, local);
        need(u32(local, 0) == 0x04034b50 && u16(local, 6) == item.flags && u16(local, 8) == item.method);
        if (!(item.flags & 8)) {
            need(u32(local, 14) == item.crc &&
                (u32(local, 18) == UINT32_MAX || item.packed == u32(local, 18)) &&
                (u32(local, 22) == UINT32_MAX || item.size == u32(local, 22)));
        }
        const auto nameSize = u16(local, 26), extra = u16(local, 28);
        const auto offset = item.offset + local.size() + nameSize + extra;
        need(nameSize == name.size() && offset <= central_ && item.packed <= central_ - offset);
        std::vector<uint8_t> localName(nameSize);
        source_.read(item.offset + local.size(), localName);
        need(std::memcmp(localName.data(), name.data(), nameSize) == 0);
        std::vector<uint8_t> compressed(static_cast<size_t>(item.packed));
        source_.read(offset, compressed);
        std::vector<uint8_t> plain;
        if (item.method == 0) {
            need(item.size == item.packed);
            plain = std::move(compressed);
        } else {
            need(item.method == 8);
            plain = inflate(compressed, static_cast<size_t>(item.size), budget_);
        }
        need(crc32(plain, budget_) == item.crc);
        return plain;
    }
private:
    static void zip64Extra(Bytes extra, ZipItem& item) {
        for (size_t at = 0; extra.size() - at >= 4;) {
            const auto id = u16(extra, at), len = u16(extra, at + 2);
            at += 4;
            need(len <= extra.size() - at);
            if (id == 1) {
                size_t pos = 0;
                for (auto* v : {&item.size, &item.packed, &item.offset}) {
                    if (*v != UINT32_MAX) continue;
                    need(len - pos >= 8);
                    *v = u64(extra, at + pos);
                    pos += 8;
                }
                return;
            }
            at += len;
        }
        throw OfficeError::Invalid;
    }
    Source& source_;
    Budget& budget_;
    uint64_t central_ = 0;
    std::unordered_map<std::string, ZipItem> parts_;
};

// Read only root-level CFB streams. The shared ownership maps reject cycles
// and cross-linked sectors; embedded storages are never opened.
class Compound {
public:
    Compound(Source& source, const Budget& budget) : source_(source), budget_(budget) {
        if (source.size > 32ull * 1024 * 1024) throw OfficeError::Limit;
        std::array<uint8_t, 512> header{};
        source.read(0, header);
        major_ = u16(header, 26);
        const auto shift = u16(header, 30);
        need(u16(header, 28) == 0xfffe && ((major_ == 3 && shift == 9) || (major_ == 4 && shift == 12)) &&
            u16(header, 32) == 6 && u32(header, 56) == 4096);
        side_ = 1u << shift;
        need(source.size >= 2ull * side_ && source.size % side_ == 0);
        sectors_ = static_cast<uint32_t>(source.size / side_ - 1);
        used_.resize(sectors_);
        const auto count = u32(header, 44), difCount = u32(header, 72);
        need(count && count <= sectors_ && uint64_t{count} * (side_ / 4) >= sectors_ && difCount <= sectors_);
        std::vector<uint8_t> block(side_), difBlock(side_);
        std::vector<uint32_t> fatIds, difIds;
        fat_.reserve(sectors_);
        const auto load = [&](uint32_t id) {
            claim(id);
            fatIds.push_back(id);
            readSector(id, block);
            for (size_t i = 0; i < side_ && fat_.size() < sectors_; i += 4) fat_.push_back(u32(block, i));
        };
        for (size_t i = 0; i < std::min(count, 109u); ++i) load(u32(header, 76 + 4 * i));
        auto dif = u32(header, 68);
        for (uint32_t i = 0; i < difCount; ++i) {
            claim(dif);
            difIds.push_back(dif);
            readSector(dif, difBlock);
            for (size_t p = 0; p < side_ - 4 && fatIds.size() < count; p += 4) load(u32(difBlock, p));
            dif = u32(difBlock, side_ - 4);
        }
        need(fatIds.size() == count && fat_.size() == sectors_ && dif == end);
        for (const auto id : fatIds) need(fat_[id] == 0xfffffffd);
        for (const auto id : difIds) need(fat_[id] == 0xfffffffc);
        const auto dirs = u32(header, 40);
        const auto directory = chain(u32(header, 48), major_ == 4 ?
            std::optional<uint64_t>{uint64_t{dirs} * side_} : std::nullopt, 2 * 1024 * 1024);
        need(directory.size() >= 128 && directory[66] == 5);
        root_ = entry(directory);
        miniStart_ = u32(header, 60);
        miniBytes_ = uint64_t{u32(header, 64)} * side_;
        std::vector<uint32_t> pending{u32(directory, 76)};
        std::vector<bool> seen(directory.size() / 128);
        while (!pending.empty()) {
            budget_.time();
            const auto id = pending.back();
            pending.pop_back();
            if (id == UINT32_MAX) continue;
            need(id && id < seen.size() && !seen[id]);
            seen[id] = true;
            const auto record = Bytes(directory).subspan(size_t{id} * 128, 128);
            const auto type = record[66];
            need(type == 1 || type == 2);
            pending.push_back(u32(record, 68));
            pending.push_back(u32(record, 72));
            if (type != 2) continue;
            const auto n = u16(record, 64);
            need(n >= 4 && n <= 64 && n % 2 == 0 && u16(record, n - 2) == 0);
            std::wstring name;
            for (size_t i = 0; i + 2 < n; i += 2) {
                auto c = static_cast<wchar_t>(u16(record, i));
                need(c != 0);
                if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
                name += c;
            }
            need(streams_.emplace(std::move(name), entry(record)).second);
        }
    }

    bool has(View name) const { return streams_.contains(std::wstring(name)); }
    std::vector<uint8_t> get(View name) {
        const auto it = streams_.find(std::wstring(name));
        if (it == streams_.end()) throw OfficeError::Legacy;
        const auto [start, size] = it->second;
        if (size >= 4096) return chain(start, size, 16 * 1024 * 1024);
        if (!size) return {};
        if (miniFat_.empty()) {
            miniFat_ = chain(miniStart_, miniBytes_, 2 * 1024 * 1024);
            miniStore_ = chain(root_.start, root_.size, 16 * 1024 * 1024);
            usedMini_.resize(miniFat_.size() / 4);
        }
        std::vector<uint8_t> out(static_cast<size_t>(size));
        uint32_t id = start;
        for (size_t pos = 0; pos < out.size();) {
            budget_.time();
            need(id < usedMini_.size() && !usedMini_[id]);
            usedMini_[id] = true;
            const auto offset = size_t{id} * 64, n = std::min(size_t{64}, out.size() - pos);
            need(offset <= miniStore_.size() && n <= miniStore_.size() - offset);
            std::copy_n(miniStore_.data() + offset, n, out.data() + pos);
            id = u32(miniFat_, size_t{id} * 4);
            pos += n;
        }
        need(id == end);
        return out;
    }
private:
    static constexpr uint32_t end = 0xfffffffe;
    struct Stream { uint32_t start = end; uint64_t size = 0; };
    Stream entry(Bytes row) const {
        return {u32(row, 116), major_ == 3 ? u32(row, 120) : u64(row, 120)};
    }
    void claim(uint32_t id) {
        budget_.time();
        need(id < sectors_ && !used_[id]);
        used_[id] = true;
    }
    void readSector(uint32_t id, std::span<uint8_t> out) {
        need(id < sectors_ && out.size() <= side_);
        source_.read((uint64_t{id} + 1) * side_, out);
    }
    std::vector<uint8_t> chain(uint32_t id, std::optional<uint64_t> size, size_t limit) {
        if (size && *size > limit) throw OfficeError::Limit;
        if (size) need(*size <= source_.size);
        std::vector<uint8_t> out;
        if (size) out.reserve(static_cast<size_t>(*size));
        while (id != end) {
            claim(id);
            if (size) need(out.size() < *size);
            const auto n = size ? std::min<size_t>(side_, static_cast<size_t>(*size) - out.size()) : side_;
            if (n > limit - out.size()) throw OfficeError::Limit;
            const auto pos = out.size();
            out.resize(pos + n);
            readSector(id, std::span(out).subspan(pos));
            id = fat_[id];
        }
        need(!size || out.size() == *size);
        return out;
    }

    Source& source_;
    const Budget& budget_;
    uint32_t major_ = 0, side_ = 0, sectors_ = 0, miniStart_ = end;
    uint64_t miniBytes_ = 0;
    Stream root_;
    std::vector<uint32_t> fat_;
    std::vector<bool> used_, usedMini_;
    std::vector<uint8_t> miniFat_, miniStore_;
    std::unordered_map<std::wstring, Stream> streams_;
};

enum class Ns { None, Other, Word, Excel, Present, Drawing, Package, Relationship };
Ns nameSpace(View s) {
    constexpr View transitional = L"http://schemas.openxmlformats.org/";
    constexpr View strict = L"http://purl.oclc.org/ooxml/";
    if (s.empty()) return Ns::None;
    if (s == L"http://schemas.openxmlformats.org/package/2006/relationships" ||
        s == L"http://purl.oclc.org/ooxml/package/relationships") return Ns::Package;
    if (s.starts_with(transitional)) s.remove_prefix(transitional.size());
    else if (s.starts_with(strict)) s.remove_prefix(strict.size());
    else return Ns::Other;
    if (s.ends_with(L"/2006/main")) s.remove_suffix(10);
    else if (s.ends_with(L"/main")) s.remove_suffix(5);
    if (s == L"wordprocessingml") return Ns::Word;
    if (s == L"spreadsheetml") return Ns::Excel;
    if (s == L"presentationml") return Ns::Present;
    if (s == L"drawingml") return Ns::Drawing;
    if (s == L"officeDocument/2006/relationships" || s == L"officeDocument/relationships") return Ns::Relationship;
    return Ns::Other;
}
struct Attribute { std::wstring name, value; Ns ns = Ns::None; };
struct Element {
    std::wstring name, text;
    Ns ns = Ns::None;
    std::vector<Attribute> attrs;
    std::vector<Element> children;
    bool is(Ns n, View key) const { return ns == n && name == key; }
    const Element* child(Ns n, View key) const {
        const auto it = std::find_if(children.begin(), children.end(), [&](const auto& item) { return item.is(n, key); });
        return it != children.end() ? &*it : nullptr;
    }
    View attr(View key, Ns n = Ns::None) const {
        for (const auto& a : attrs) if (a.name == key && a.ns == n) return a.value;
        return {};
    }
};
View local(IXmlReader* xml) {
    const wchar_t* ptr = nullptr;
    UINT n = 0;
    check(xml->GetLocalName(&ptr, &n));
    return {ptr, n};
}
View xmlValue(IXmlReader* xml) {
    const wchar_t* ptr = nullptr;
    UINT n = 0;
    check(xml->GetValue(&ptr, &n));
    return {ptr, n};
}
Ns xmlNs(IXmlReader* xml) {
    const wchar_t* ptr = nullptr;
    UINT n = 0;
    check(xml->GetNamespaceUri(&ptr, &n));
    return n ? nameSpace(View(ptr, n)) : Ns::None;
}
// Give XmlLite ownership of the inflated buffer without a second full-size
// memory-stream copy. XmlLite pulls bytes as it walks the preview prefix.
class XmlInput final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, ISequentialStream> {
public:
    explicit XmlInput(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
    HRESULT STDMETHODCALLTYPE Read(void* destination, ULONG count, ULONG* read) override {
        const auto n = static_cast<ULONG>(std::min<size_t>(count, bytes_.size() - pos_));
        if (read) *read = n;
        if (n) {
            if (!destination) return STG_E_INVALIDPOINTER;
            std::memcpy(destination, bytes_.data() + pos_, n);
            pos_ += n;
        }
        return n == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG* written) override {
        if (written) *written = 0;
        return STG_E_ACCESSDENIED;
    }
private:
    std::vector<uint8_t> bytes_;
    size_t pos_ = 0;
};

class Xml {
public:
    Xml(Zip& zip, const std::string& part, const Budget& budget) : budget_(budget) {
        auto plain = zip.read(part);
        need(!plain.empty());
        const auto stream = Microsoft::WRL::Make<XmlInput>(std::move(plain));
        need(stream.Get() != nullptr);
        check(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(xml_.GetAddressOf()), nullptr));
        check(xml_->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit));
        check(xml_->SetProperty(XmlReaderProperty_XmlResolver, 0));
        check(xml_->SetProperty(XmlReaderProperty_MaxElementDepth, 64));
        check(xml_->SetInput(stream.Get()));
    }
    bool next() {
        if ((++operations_ & 255) == 0) budget_.time();
        const auto hr = xml_->Read(&type_);
        check(hr);
        return hr == S_OK;
    }
    View tag() const { return local(xml_.Get()); }
    bool end() const { return type_ == XmlNodeType_EndElement; }
    View characters() const {
        return type_ == XmlNodeType_Text || type_ == XmlNodeType_CDATA ? xmlValue(xml_.Get()) : View{};
    }
    bool start() const { return type_ == XmlNodeType_Element; }
    bool is(Ns ns, View name) const { return start() && local(xml_.Get()) == name && xmlNs(xml_.Get()) == ns; }
    bool empty() const { return xml_->IsEmptyElement() != FALSE; }
    UINT depth() const {
        UINT value = 0;
        check(xml_->GetDepth(&value));
        return value;
    }
    std::wstring attr(const wchar_t* name) {
        const auto hr = xml_->MoveToAttributeByName(name, nullptr);
        check(hr);
        if (hr != S_OK) return {};
        const auto value = xmlValue(xml_.Get());
        if (value.size() > 8192) throw OfficeError::Limit;
        std::wstring copy(value);
        check(xml_->MoveToElement());
        return copy;
    }
    void root(Ns ns, View name) {
        while (next() && !start()) {}
        need(is(ns, name) && depth() == 0);
    }
    void finish() { while (next()) {} }
    // Visits descendants without building a tree. Visitors can consume an
    // element with capture()/descendants(), or stop at a preview boundary.
    template<class F> bool descendants(F&& visit) {
        if (empty()) return true;
        const auto endDepth = depth() + 1; // XmlLite reports depth before popping an end tag.
        while (next()) {
            if (type_ == XmlNodeType_EndElement && depth() == endDepth) return true;
            if (start() && !visit()) return false;
        }
        throw OfficeError::Invalid;
    }
    Element capture(size_t maxText = partLimit, bool* clipped = nullptr) {
        size_t nodes = 0;
        return capture(nodes, maxText, clipped);
    }
private:
    Element capture(size_t& nodes, size_t maxText, bool* clipped) {
        if (++nodes > 75000) throw OfficeError::Limit;
        Element out;
        out.name = local(xml_.Get());
        out.ns = xmlNs(xml_.Get());
        const auto shortTag = empty();
        HRESULT hr = xml_->MoveToFirstAttribute();
        const bool attrs = hr == S_OK;
        for (size_t count = 0; hr == S_OK; hr = xml_->MoveToNextAttribute()) {
            if (++count > 96) throw OfficeError::Limit;
            const auto ns = xmlNs(xml_.Get());
            if (ns == Ns::Other) continue;
            const auto value = xmlValue(xml_.Get());
            if (value.size() > 8192) throw OfficeError::Limit;
            out.attrs.push_back({std::wstring(local(xml_.Get())), std::wstring(value), ns});
        }
        check(hr);
        if (attrs) check(xml_->MoveToElement());
        if (shortTag) return out;
        while (next()) {
            if (type_ == XmlNodeType_EndElement) return out;
            if (start()) out.children.push_back(capture(nodes, maxText, clipped));
            else if (type_ == XmlNodeType_Text || type_ == XmlNodeType_CDATA || type_ == XmlNodeType_Whitespace) {
                const auto value = xmlValue(xml_.Get());
                const auto take = std::min(maxText - out.text.size(), value.size());
                if (clipped && out.name == L"t") *clipped |= take < value.size();
                out.text.append(value.substr(0, take));
            }
        }
        throw OfficeError::Invalid;
    }

    const Budget& budget_;
    ComPtr<IXmlReader> xml_;
    XmlNodeType type_{};
    size_t operations_ = 0;
};

Element readXml(Zip& zip, const std::string& part, Ns ns, View rootName, const Budget& budget) {
    Xml xml(zip, part, budget);
    xml.root(ns, rootName);
    auto root = xml.capture();
    xml.finish();
    return root;
}

std::optional<uint32_t> number(View s) {
    if (s.empty() || s.size() > 10) return {};
    uint64_t value = 0;
    for (const auto c : s) {
        if (c < L'0' || c > L'9') return {};
        value = value * 10 + static_cast<unsigned>(c - L'0');
    }
    return value <= UINT32_MAX ? std::optional<uint32_t>(static_cast<uint32_t>(value)) : std::nullopt;
}
std::string zipPath(View target, std::string_view owner) {
    if (target.empty() || target.find_first_of(L"\\:#?") != target.npos || target.find(L'\0') != target.npos ||
        target.starts_with(L"//")) return {};
    if (target.size() > 1024) return {};
    const auto n = static_cast<int>(target.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, target.data(), n, nullptr, 0, nullptr, nullptr);
    if (!bytes) return {};
    std::string rel(static_cast<size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, target.data(), n, rel.data(), bytes, nullptr, nullptr) != bytes)
        return {};
    std::string decoded;
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < rel.size(); ++i) {
        auto c = rel[i];
        if (c == '%') {
            if (rel.size() - i < 3) return {};
            const int a = hexVal(rel[i + 1]), b = hexVal(rel[i + 2]);
            if (a < 0 || b < 0) return {};
            c = static_cast<char>(a * 16 + b);
            if (c == '/' || c == '\\' || c == '#' || c == '?' || c == ':') return {};
            i += 2;
        }
        if (static_cast<unsigned char>(c) < 32) return {};
        decoded += c;
    }
    std::string path;
    if (decoded.starts_with('/')) decoded.erase(0, 1);
    else {
        const auto slash = owner.rfind('/');
        if (slash != owner.npos) path = owner.substr(0, slash + 1);
    }
    path += decoded;
    std::vector<std::string_view> components;
    for (size_t pos = 0; pos < path.size();) {
        const auto end = path.find('/', pos);
        const auto part = std::string_view(path).substr(pos, end - pos);
        if (part == "..") {
            if (components.empty()) return {};
            components.pop_back();
        } else if (part.empty()) return {};
        else if (part != ".") components.push_back(part);
        if (end == path.npos) break;
        pos = end + 1;
    }
    std::string out;
    for (const auto part : components) {
        if (!out.empty()) out += '/';
        out += part;
    }
    return out;
}

struct Relation { std::string target; std::wstring type; };
struct Relationships {
    std::unordered_map<std::wstring, Relation> byId;
};
Relationships relationships(Zip& zip, std::string_view owner, const Budget& budget) {
    const auto slash = owner.rfind('/');
    const auto root = slash == owner.npos ? std::string_view{} : owner.substr(0, slash + 1);
    const auto basename = slash == owner.npos ? owner : owner.substr(slash + 1);
    const auto name = std::string(root) + "_rels/" + std::string(basename) + ".rels";
    Relationships out;
    if (!zip.has(name)) return out;
    const auto xml = readXml(zip, name, Ns::Package, L"Relationships", budget);
    for (const auto& rel : xml.children) {
        if (!rel.is(Ns::Package, L"Relationship")) continue;
        if (out.byId.size() == 8192) throw OfficeError::Limit;
        const auto mode = rel.attr(L"TargetMode");
        const auto id = rel.attr(L"Id"), type = rel.attr(L"Type");
        if (!mode.empty() && mode != L"Internal") continue;
        if (!type.starts_with(L"http://schemas.openxmlformats.org/officeDocument/2006/relationships/") &&
            !type.starts_with(L"http://purl.oclc.org/ooxml/officeDocument/relationships/")) continue;
        auto target = zipPath(rel.attr(L"Target"), owner);
        need(!id.empty() && !target.empty() &&
            out.byId.emplace(std::wstring(id), Relation{std::move(target),
                std::wstring(type.substr(type.rfind(L'/') + 1))}).second);
    }
    return out;
}
const Relation* relation(const Relationships& rels, View id, View type, std::string_view folder) {
    const auto it = rels.byId.find(std::wstring(id));
    return it != rels.byId.end() && it->second.type == type && it->second.target.starts_with(folder) &&
        it->second.target.ends_with(".xml") ? &it->second : nullptr;
}

class Markdown {
public:
    Markdown(OfficePreview& out, MarkdownDocument* model) : out_(out), model_(model) {}
    bool direct() const { return model_ != nullptr; }
    void slideSize(uint32_t w, uint32_t h) {
        if (model_ && w && h) model_->slideRatio = std::clamp(static_cast<float>(w) / h, .5f, 3.f);
    }
    void paragraph(View raw, int level, bool list = false, bool ordered = false) {
        MarkdownBlock b;
        b.kind = list ? MarkdownBlockKind::ListItem :
            level ? MarkdownBlockKind::Heading : MarkdownBlockKind::Paragraph;
        b.level = level;
        b.ordered = ordered;
        b.listNumber = ordered ? 1 : 0;
        b.text = text(raw, 8192);
        if (!charge(utf8Size(b.text) + 2)) return;
        if (b.kind == MarkdownBlockKind::Heading) {
            model_->outline.push_back({level, static_cast<int>(model_->blocks.size()), b.text});
            sample(std::wstring(level, L'#') + L" ");
        }
        if (list) {
            sample(std::wstring(static_cast<size_t>(level) * 3, L' '));
            sample(ordered ? L"1. " : L"- ");
        }
        sampleLiteral(b.text);
        sample(list ? L"\n" : L"\n\n");
        model_->blocks.push_back(std::move(b));
    }
    void table(std::vector<std::vector<std::wstring>>& data, size_t columns) {
        MarkdownBlock b;
        b.kind = MarkdownBlockKind::Table;
        for (auto& row : data) {
            row.resize(columns);
            size_t bytes = columns * 3 + 2;
            for (auto& cell : row) {
                cell = text(cell, 120);
                bytes += utf8Size(cell);
            }
            if (!charge(bytes)) break;
            if (out_.markdown.size() < sampleLimit) {
                for (const auto& cell : row) { sample(L"| "); sampleLiteral(cell); sample(L" "); }
                sample(L"|\n");
                if (b.tableHeaders.empty()) {
                    for (size_t i = 0; i < columns; ++i) sample(L"| --- ");
                    sample(L"|\n");
                }
            }
            if (b.tableHeaders.empty()) b.tableHeaders = std::move(row);
            else b.tableRows.push_back(std::move(row));
        }
        sample(L"\n");
        if (!b.tableHeaders.empty()) model_->blocks.push_back(std::move(b));
    }
    void add(View text) {
        if (sealed_) return;
        if (direct()) { sample(text); return; }
        const auto bytes = utf8Size(text);
        if (bytes > markdownLimit - used_) { out_.truncated = sealed_ = true; return; }
        out_.markdown.append(text);
        used_ += bytes;
        if (used_ == markdownLimit) out_.truncated = sealed_ = true;
    }
    std::wstring text(View raw, size_t cap) {
        out_.truncated |= raw.size() > cap;
        const auto shortText = clipText(raw, cap);
        std::wstring result;
        for (const auto c : shortText) {
            if (c < 32 || (c >= 0x7f && c <= 0x9f) || (c >= 0x2028 && c <= 0x202e) ||
                (c >= 0x2066 && c <= 0x2069)) {
                result += L' ';
                continue;
            }
            // Escaped source text cannot introduce Markdown links, HTML,
            // images, code blocks, list markers, or pipe-table structure.
            if (!direct() && View(L"\\`*_{}[]<>()#+-.!|~:&").find(c) != View::npos) result += L'\\';
            result += c;
        }
        return result;
    }
    bool sealed() const { return sealed_; }
    size_t remaining() const { return markdownLimit - used_; }
private:
    bool charge(size_t bytes) {
        if (bytes > remaining() || model_->blocks.size() >= 16384) {
            out_.truncated = sealed_ = true;
            return false;
        }
        used_ += bytes;
        return true;
    }
    // Match PreviewLayout::sampleLines' 8192-byte sizing prefix only. Literal
    // blocks never consume this prefix; they must not be parsed as markup.
    static constexpr size_t sampleLimit = 8192 / sizeof(wchar_t);
    void sample(View s) {
        if (out_.markdown.size() < sampleLimit) out_.markdown.append(s.substr(0, sampleLimit - out_.markdown.size()));
    }
    void sampleLiteral(View s) {
        for (const auto ch : s) {
            if (out_.markdown.size() >= sampleLimit) break;
            if (View(L"\\`*_{}[]<>()#+-.!|~:&").find(ch) != View::npos) sample(L"\\");
            sample(View(&ch, 1));
        }
    }
    OfficePreview& out_;
    MarkdownDocument* model_;
    size_t used_ = 0;
    bool sealed_ = false;
};

template<class F>
void walk(const Element& parent, F&& visit) {
    for (const auto& child : parent.children) if (visit(child)) walk(child, visit);
}
std::wstring runs(const Element& parent, Ns ns, size_t limit, bool& clipped) {
    std::wstring result;
    walk(parent, [&](const Element& el) {
        if (el.is(ns, L"t")) {
            const auto tail = limit - result.size();
            const auto n = std::min(tail, el.text.size());
            clipped |= n < el.text.size();
            auto keep = n;
            if (keep && keep < el.text.size() && el.text[keep - 1] >= 0xd800 && el.text[keep - 1] <= 0xdbff) --keep;
            result.append(el.text, 0, keep);
            return false;
        }
        if (el.is(ns, L"tab") || el.is(ns, L"br")) {
            if (result.size() < limit) result += L' ';
            else clipped = true;
        }
        // Phonetics, deleted text, and Word field instructions are not visible values.
        return !el.is(ns, L"rPh") && !el.is(ns, L"del") && !el.is(ns, L"instrText") &&
            !el.is(ns, L"drawing") && !el.is(ns, L"object");
    });
    return result;
}
int heading(const Element& properties) {
    if (const auto* s = properties.child(Ns::Word, L"pStyle")) {
        auto key = std::wstring(s->attr(L"val", Ns::Word));
        for (auto& c : key) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        if (key == L"title") return 1;
        if (key == L"subtitle") return 2;
        if (key.starts_with(L"heading")) {
            const auto n = number(View(key).substr(7));
            if (n && *n >= 1 && *n <= 9) return static_cast<int>(std::min(*n, 6u));
        }
    }
    if (const auto* l = properties.child(Ns::Word, L"outlineLvl")) {
        const auto n = number(l->attr(L"val", Ns::Word));
        if (n && *n <= 8) return static_cast<int>(std::min(*n + 1, 6u));
    }
    return 0;
}
std::unordered_set<uint64_t> wordOrdered(Zip& zip, const Budget& budget) {
    std::unordered_set<uint64_t> result;
    constexpr Ns w = Ns::Word;
    if (!zip.has("word/numbering.xml")) return result;
    const auto doc = readXml(zip, "word/numbering.xml", w, L"numbering", budget);
    std::unordered_map<uint32_t, unsigned> definitions;
    for (const auto& el : doc.children) if (el.is(w, L"abstractNum")) {
        const auto id = number(el.attr(L"abstractNumId", w));
        if (!id) continue;
        unsigned levels = 0;
        for (const auto& lvl : el.children) if (lvl.is(w, L"lvl")) {
            const auto n = number(lvl.attr(L"ilvl", w));
            const auto* fmt = lvl.child(w, L"numFmt");
            if (n && *n < 9 && fmt && fmt->attr(L"val", w) != L"bullet" && fmt->attr(L"val", w) != L"none")
                levels |= 1u << *n;
        }
        definitions[*id] = levels;
    }
    for (const auto& el : doc.children) if (el.is(w, L"num")) {
        const auto id = number(el.attr(L"numId", w));
        const auto* abs = el.child(w, L"abstractNumId");
        if (!id || !abs) continue;
        const auto n = number(abs->attr(L"val", w));
        if (!n) continue;
        const auto d = definitions.find(*n);
        if (d != definitions.end()) for (unsigned lvl = 0; lvl < 9; ++lvl)
            if (d->second & (1u << lvl)) result.insert((uint64_t{*id} << 4) | lvl);
    }
    return result;
}
std::wstring pipeRow(const std::vector<std::wstring>& row, Markdown& md) {
    std::wstring out = L"|";
    for (const auto& cell : row) out += L" " + md.text(cell, 120) + L" |";
    out += L'\n';
    return out;
}
std::wstring pipeSeparator(size_t columns) {
    std::wstring out = L"|";
    for (size_t i = 0; i < columns; ++i) out += L" --- |";
    out += L'\n';
    return out;
}
void word(Zip& zip, const Budget& budget, OfficePreview& out, Markdown& md) {
    constexpr Ns w = Ns::Word;
    const auto ordered = wordOrdered(zip, budget);
    Xml xml(zip, "word/document.xml", budget);
    xml.root(w, L"document");
    bool listed = false;
    const auto paragraph = [&](const Element& p) {
        const auto source = runs(p, w, 8192, out.truncated);
        const auto* props = p.child(w, L"pPr");
        const auto* list = props ? props->child(w, L"numPr") : nullptr;
        const auto* ni = list ? list->child(w, L"numId") : nullptr;
        const auto id = ni ? number(ni->attr(L"val", w)).value_or(0) : 0u;
        if (list && id) {
            const auto* lvl = list->child(w, L"ilvl");
            const auto depth = lvl ? std::min(8u, number(lvl->attr(L"val", w)).value_or(0)) : 0u;
            if (md.direct()) {
                listed = true;
                md.paragraph(source, static_cast<int>(depth), true, ordered.contains((uint64_t{id} << 4) | depth));
                return;
            }
            auto line = std::wstring(depth * 3, L' ') + (ordered.contains((uint64_t{id} << 4) | depth) ? L"1. " : L"- ");
            md.add(line + md.text(source, 8192) + L'\n');
            listed = true;
        } else {
            if (listed) { md.add(L"\n"); listed = false; }
            const auto level = props ? heading(*props) : 0;
            if (md.direct()) {
                if (!source.empty()) md.paragraph(source, level);
                return;
            }
            auto line = level ? std::wstring(static_cast<size_t>(level), L'#') + L' ' : std::wstring{};
            if (!source.empty()) md.add(line + md.text(source, 8192) + L"\n\n");
        }
    };
    const auto table = [&] {
        if (listed) { md.add(L"\n"); listed = false; }
        std::vector<std::vector<std::wstring>> data;
        size_t columns = 0;
        const auto rowDepth = xml.depth() + 1;
        const bool complete = xml.descendants([&] {
            if (xml.depth() != rowDepth || !xml.is(w, L"tr")) return true;
            if (data.size() == rowLimit) return false;
            const auto tr = xml.capture(121, &out.truncated);
            auto& row = data.emplace_back();
            for (const auto& tc : tr.children) if (tc.is(w, L"tc")) {
                if (row.size() == 24) { out.truncated = true; break; }
                std::wstring text;
                for (const auto& p : tc.children) if (p.is(w, L"p")) {
                    if (text.size() >= 120) { out.truncated = true; break; }
                    if (!text.empty()) text += L' ';
                    text += runs(p, w, 120 - text.size(), out.truncated);
                }
                row.push_back(std::move(text));
            }
            columns = std::max(columns, row.size());
            return true;
        });
        if (!columns) return complete;
        if (md.direct()) {
            md.table(data, columns);
            return complete && !md.sealed();
        }
        for (size_t i = 0; i < data.size() && !md.sealed(); ++i) {
            data[i].resize(columns);
            md.add(pipeRow(data[i], md));
            if (!i) md.add(pipeSeparator(columns));
        }
        md.add(L"\n");
        return complete && !md.sealed();
    };
    const auto blocks = [&](const auto& self) -> bool {
        const auto depth = xml.depth() + 1;
        return xml.descendants([&] {
            if (xml.depth() != depth) return true;
            if (xml.is(w, L"p")) paragraph(xml.capture(8193, &out.truncated));
            else if (xml.is(w, L"tbl")) return table();
            else if (xml.is(w, L"sdt") || xml.is(w, L"sdtContent") || xml.is(w, L"customXml"))
                return self(self);
            return !md.sealed();
        });
    };
    bool body = false;
    const bool complete = xml.descendants([&] {
        if (xml.depth() != 1 || !xml.is(w, L"body")) return true;
        need(!body);
        body = true;
        return blocks(blocks);
    });
    need(body);
    if (complete) xml.finish();
    else out.truncated = true;
}

std::vector<std::pair<uint32_t, std::string>> numberedParts(const Zip& zip, std::string_view stem) {
    std::vector<std::pair<uint32_t, std::string>> out;
    for (const auto& [name, item] : zip.parts()) {
        (void)item;
        if (!name.starts_with(stem) || !name.ends_with(".xml") || name.size() <= stem.size() + 4) continue;
        const auto digits = std::string_view(name).substr(stem.size(), name.size() - stem.size() - 4);
        if (digits.size() > 9) continue;
        uint32_t index = 0;
        bool valid = true;
        for (const auto c : digits) {
            if (c < '0' || c > '9') { valid = false; break; }
            index = index * 10 + static_cast<unsigned>(c - '0');
        }
        if (valid && index) out.emplace_back(index, name);
    }
    std::sort(out.begin(), out.end());
    return out;
}
std::pair<uint32_t, uint32_t> coordinate(View ref) {
    uint32_t column = 0;
    size_t pos = 0;
    while (pos < ref.size() && ref[pos] >= L'A' && ref[pos] <= L'Z') {
        if (pos == 3) return {};
        column = column * 26 + static_cast<unsigned>(ref[pos++] - L'A' + 1);
    }
    const auto row = number(ref.substr(pos));
    return row && *row && *row <= 1048576 && column && column <= 16384 ? std::pair{*row, column} :
        std::pair<uint32_t, uint32_t>{};
}

struct StringCell { uint32_t row, column, index; };

OfficeSheet sheet(Zip& zip, const Budget& budget, const std::string& path, View name,
                  std::vector<StringCell>& references, size_t& textBudget) {
    constexpr Ns x = Ns::Excel;
    Xml xml(zip, path, budget);
    xml.root(x, L"worksheet");
    OfficeSheet out;
    out.name = clipText(name, 120);
    out.truncated = name.size() > 120;
    uint32_t prevRow = 0;
    bool data = false;
    const auto row = [&] {
        const auto r = number(xml.attr(L"r")).value_or(prevRow + 1);
        need(r && r <= 1048576 && r > prevRow);
        prevRow = r;
        if (r > rowLimit || !textBudget) return false;
        uint32_t prevCol = 0;
        const auto depth = xml.depth() + 1;
        const bool complete = xml.descendants([&] {
            if (xml.depth() != depth || !xml.is(x, L"c")) return true;
            const auto ref = xml.attr(L"r");
            const auto [y, col] = ref.empty() ? std::pair{r, prevCol + 1} : coordinate(ref);
            need(y == r && col > prevCol && col <= 16384);
            prevCol = col;
            if (col > excelColumns) { out.truncated = true; return true; }
            const auto cell = xml.capture(121, &out.truncated);
            const auto kind = cell.attr(L"t");
            const auto* cached = cell.child(x, L"v");
            const auto* inlineValue = cell.child(x, L"is");
            if (!cached && !(kind == L"inlineStr" && inlineValue)) return true;
            std::wstring text;
            View value = cached ? View(cached->text) : View{};
            if (kind == L"s") {
                const auto index = number(value);
                need(index.has_value());
                references.push_back({r, col, *index});
                value = {};
            } else if (kind == L"inlineStr" && inlineValue) {
                text = runs(*inlineValue, x, 121, out.truncated);
                value = text;
            } else if (kind == L"b") {
                if (value == L"1") value = L"TRUE";
                else if (value == L"0") value = L"FALSE";
            }
            const auto cap = std::min<size_t>(120, textBudget);
            out.truncated |= value.size() > cap;
            auto display = clipText(value, cap);
            textBudget -= display.size();
            if (out.rows.size() < r) out.rows.resize(r);
            auto& cells = out.rows[r - 1];
            if (cells.size() < col) cells.resize(col);
            cells[col - 1] = std::move(display);
            return textBudget != 0;
        });
        return complete && r < rowLimit;
    };
    try {
        const bool complete = xml.descendants([&] {
            if (xml.depth() != 1 || !xml.is(x, L"sheetData")) return true;
            need(!data);
            data = true;
            return xml.descendants([&] { return xml.depth() != 2 || !xml.is(x, L"row") || row(); });
        });
        if (complete) xml.finish();
        else out.truncated = true;
    } catch (OfficeError e) {
        if (e != OfficeError::Limit || out.rows.empty()) throw;
        out.truncated = true;
    }
    return out;
}

void excel(Zip& zip, const Budget& budget, OfficePreview& out, size_t selected) {
    constexpr Ns x = Ns::Excel;
    constexpr auto path = "xl/workbook.xml";
    const auto doc = readXml(zip, path, x, L"workbook", budget);
    const auto* definitions = doc.child(x, L"sheets");
    need(definitions != nullptr);
    const auto rels = relationships(zip, path, budget);
    std::string stringPath;
    for (const auto& [id, rel] : rels.byId) {
        (void)id;
        if (rel.type == L"sharedStrings") {
            need(stringPath.empty() && rel.target.starts_with("xl/") && rel.target.ends_with(".xml"));
            stringPath = rel.target;
        }
    }
    if (stringPath.empty() && zip.has("xl/sharedStrings.xml")) stringPath = "xl/sharedStrings.xml";
    const auto numbered = rels.byId.empty() && !zip.has("xl/_rels/workbook.xml.rels") ?
        numberedParts(zip, "xl/worksheets/sheet") : std::vector<std::pair<uint32_t, std::string>>{};
    std::vector<std::vector<StringCell>> references;
    size_t textBudget = 512 * 1024;
    for (const auto& def : definitions->children) if (def.is(x, L"sheet")) {
        const auto order = out.sheets.size();
        if (order >= sheetLimit || !textBudget) { out.truncated = true; break; }
        const auto name = def.attr(L"name");
        need(!name.empty());
        const auto* rel = relation(rels, def.attr(L"id", Ns::Relationship), L"worksheet", "xl/worksheets/");
        std::string part;
        if (rel) part = rel->target;
        else if (order < numbered.size()) part = numbered[order].second;
        auto& refs = references.emplace_back();
        OfficeSheet content;
        if (selected != SIZE_MAX && order != selected) {
            content.name = clipText(name, 120);
        } else if (part.empty()) {
            content.name = clipText(name, 120);
            content.truncated = true;
        } else {
            try { content = sheet(zip, budget, part, name, refs, textBudget); }
            catch (OfficeError e) {
                if (selected != SIZE_MAX || e != OfficeError::Limit || out.sheets.empty()) throw;
                references.pop_back();
                out.truncated = true;
                break;
            }
        }
        out.truncated |= content.truncated;
        out.sheets.push_back(std::move(content));
    }

    // Resolve only strings actually referenced by retained cells. Shared string
    // indices can be in any order, including high indices in otherwise tiny sheets.
    std::unordered_map<uint32_t, std::wstring> strings;
    for (const auto& refs : references) for (const auto& ref : refs) strings.try_emplace(ref.index);
    if (!strings.empty()) {
        need(!stringPath.empty());
        Xml xml(zip, stringPath, budget);
        xml.root(x, L"sst");
        uint32_t index = 0;
        size_t pending = strings.size();
        xml.descendants([&] {
            if (xml.depth() != 1 || !xml.is(x, L"si")) return true;
            const auto it = strings.find(index++);
            if (it != strings.end()) {
                it->second = runs(xml.capture(121, &out.truncated), x, 121, out.truncated);
                --pending;
            }
            return pending != 0;
        });
        need(!pending);
    }
    for (size_t i = 0; i < out.sheets.size(); ++i) {
        auto& content = out.sheets[i];
        for (const auto& ref : references[i]) {
            const auto& value = strings.at(ref.index);
            const auto cap = std::min<size_t>(120, textBudget);
            content.truncated |= value.size() > cap;
            auto display = clipText(value, cap);
            textBudget -= display.size();
            content.rows[ref.row - 1][ref.column - 1] = std::move(display);
        }
        out.truncated |= content.truncated;
    }
}

void slideMarkdown(OfficePreview& out, Markdown& md, View title, const std::vector<std::wstring>& paras) {
    const auto index = static_cast<uint32_t>(out.slides.size() + 1);
    out.truncated |= title.size() > 160;
    out.slides.push_back({index, clipText(title, 160)});
    if (md.direct()) {
        md.paragraph(title.empty() ? L"Slide " + std::to_wstring(index) : clipText(title, 160), 1);
        for (const auto& para : paras) {
            if (md.sealed()) break;
            md.paragraph(para, 0);
        }
        return;
    }
    md.add(L"## Slide " + std::to_wstring(index) + (title.empty() ? L"" : L": " + md.text(title, 160)) + L"\n\n");
    for (const auto& para : paras) {
        if (md.sealed()) break;
        md.add(md.text(para, 8192) + L"\n\n");
    }
}

void powerpoint(Zip& zip, const Budget& budget, OfficePreview& out, Markdown& md) {
    constexpr Ns p = Ns::Present, a = Ns::Drawing;
    constexpr auto path = "ppt/presentation.xml";
    md.slideSize(4, 3);
    std::vector<std::string> slides;
    if (zip.has(path)) {
        const auto doc = readXml(zip, path, p, L"presentation", budget);
        if (const auto* size = doc.child(p, L"sldSz"))
            md.slideSize(number(size->attr(L"cx")).value_or(0), number(size->attr(L"cy")).value_or(0));
        const auto* list = doc.child(p, L"sldIdLst");
        if (!list) return;
        const auto rels = relationships(zip, path, budget);
        if (!rels.byId.empty() || zip.has("ppt/_rels/presentation.xml.rels")) {
            for (const auto& item : list->children) if (item.is(p, L"sldId")) {
                if (slides.size() == slideLimit) { out.truncated = true; break; }
                const auto* rel = relation(rels, item.attr(L"id", Ns::Relationship), L"slide", "ppt/slides/");
                if (!rel) { out.truncated = true; continue; }
                slides.push_back(rel->target);
            }
        }
    }
    if (slides.empty() && !zip.has("ppt/_rels/presentation.xml.rels")) {
        for (const auto& [index, name] : numberedParts(zip, "ppt/slides/slide")) {
            (void)index;
            if (slides.size() == slideLimit) { out.truncated = true; break; }
            slides.push_back(name);
        }
    }
    need(!slides.empty() || zip.has(path));
    for (const auto& part : slides) {
        if (md.sealed()) { out.truncated = true; break; }
        Xml xml(zip, part, budget);
        xml.root(p, L"sld");
        std::wstring title;
        std::vector<std::wstring> paragraphs;
        size_t collected = 0;
        const auto para = [&](bool headingText) {
            auto value = runs(xml.capture(8193, &out.truncated), a, 8192, out.truncated);
            if (value.empty()) return true;
            if (title.empty() && headingText) title = std::move(value);
            else {
                collected += utf8Size(value) + 2;
                paragraphs.push_back(std::move(value));
            }
            return collected < md.remaining();
        };
        const bool complete = xml.descendants([&] {
            if (xml.is(p, L"sp")) {
                const auto depth = xml.depth();
                bool headingText = false;
                return xml.descendants([&] {
                    if (xml.depth() == depth + 3 && xml.is(p, L"ph")) {
                        const auto kind = xml.attr(L"type");
                        headingText = kind == L"title" || kind == L"ctrTitle";
                    } else if (xml.depth() == depth + 1 && xml.is(p, L"txBody"))
                        return xml.descendants([&] {
                            return xml.depth() != depth + 2 || !xml.is(a, L"p") || para(headingText);
                        });
                    return true;
                });
            }
            if (xml.is(a, L"p")) return para(false);
            return true;
        });
        if (complete) xml.finish();
        else out.truncated = true;
        if (title.empty() && !paragraphs.empty()) {
            title = std::move(paragraphs.front());
            paragraphs.erase(paragraphs.begin());
        }
        slideMarkdown(out, md, title, paragraphs);
        if (!complete) break;
    }
}

Bytes slice(Bytes bytes, size_t pos, size_t size) {
    need(pos <= bytes.size() && size <= bytes.size() - pos);
    return bytes.subspan(pos, size);
}

std::wstring binaryText(Bytes bytes, bool wide, UINT codePage = 0) {
    if (bytes.empty()) return {};
    if (wide) {
        need(bytes.size() % 2 == 0);
        std::wstring out(bytes.size() / 2, L'\0');
        for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<wchar_t>(u16(bytes, i * 2));
        return out;
    }
    std::wstring out(bytes.size(), L'\0');
    if (codePage) {
        const auto n = static_cast<int>(bytes.size());
        need(MultiByteToWideChar(codePage, 0, reinterpret_cast<const char*>(bytes.data()), n, out.data(), n) == n);
    } else {
        std::copy(bytes.begin(), bytes.end(), out.begin());
    }
    return out;
}

std::optional<size_t> runIndex(Bytes positions, size_t count, uint32_t fc) {
    if (!count || fc < u32(positions, 0) || fc >= u32(positions, 4 * count)) return {};
    size_t lo = 0, hi = count;
    while (lo + 1 < hi) {
        const auto mid = (lo + hi) / 2;
        if (fc < u32(positions, mid * 4)) hi = mid;
        else lo = mid;
    }
    return lo;
}
unsigned wordHeading(Bytes word, Bytes table, size_t pairs, uint32_t fc) {
    const auto pair = pairs + 2 + 13 * 8;
    const auto n = u32(word, pair + 4);
    if (!n) return 0;
    need(n >= 4 && (n - 4) % 8 == 0);
    const auto bx = slice(table, u32(word, pair), n);
    const auto count = (n - 4) / 8;
    const auto index = runIndex(bx, count, fc);
    if (!index) return 0;
    const auto pageId = u32(bx, (count + 1 + *index) * 4);
    need(pageId < word.size() / 512);
    const auto page = word.subspan(size_t{pageId} * 512, 512);
    const auto runs = page[511];
    need(runs >= 1 && runs <= 29);
    const auto run = runIndex(page, runs, fc);
    if (!run) return 0;
    const auto props = 2u * page[4 * (static_cast<size_t>(runs) + 1) + 13 * *run];
    if (!props) return 0;
    need(props >= 4u * (runs + 1u) + 13u * runs && props <= 507);
    const auto style = u16(page, props + (page[props] ? 1u : 2u));
    return style >= 1 && style <= 9 ? std::min<unsigned>(6, style) : 0;
}

void binaryWord(Compound& storage, const Budget& budget, OfficePreview& out, Markdown& md) {
    const auto file = storage.get(L"worddocument");
    const Bytes word(file);
    need(u16(word, 0) == 0xa5ec);
    const auto flags = u16(word, 10);
    if (flags & 0x8100) throw OfficeError::Protected;
    if (u16(word, 2) < 0xc1) throw OfficeError::Legacy;
    const auto tableBytes = storage.get(flags & 0x200 ? L"1table" : L"0table");
    const Bytes table(tableBytes);
    const size_t lw = 34u + 2u * u16(word, 32), pairs = lw + 2u + 4u * u16(word, lw);
    need(u16(word, lw) >= 4 && u16(word, pairs) >= 34);
    const auto main = u32(word, lw + 14);
    const size_t fc = pairs + 2 + 33 * 8;
    auto clx = slice(table, u32(word, fc), u32(word, fc + 4));
    while (!clx.empty() && clx.front() == 1) {
        budget.time();
        const size_t skip = 3u + u16(clx, 1);
        clx = slice(clx, skip, clx.size() >= skip ? clx.size() - skip : 0);
    }
    need(!clx.empty() && clx.front() == 2);
    const auto len = u32(clx, 1);
    need(len == clx.size() - 5 && len >= 4 && (len - 4) % 12 == 0);
    const auto plc = clx.subspan(5);
    const auto pieces = (len - 4) / 12, desc = 4 * (pieces + 1);
    need(u32(plc, 0) == 0 && u32(plc, 4 * pieces) >= main);

    std::wstring para;
    const auto flush = [&](unsigned level) {
        if (para.empty()) return;
        if (md.direct()) {
            md.paragraph(para, static_cast<int>(level));
            para.clear();
            return;
        }
        const auto prefix = level ? std::wstring(level, L'#') + L" " : std::wstring{};
        md.add(prefix + md.text(para, 8192) + L"\n\n");
        para.clear();
    };
    std::array<bool, 32> fields{};
    size_t fieldDepth = 0, hidden = 0, consumed = 0;
    for (uint32_t i = 0; i < pieces && !md.sealed(); ++i) {
        budget.time();
        const auto start = u32(plc, i * 4), next = u32(plc, (i + 1) * 4);
        need(next >= start);
        if (start >= main) break;
        const auto count = std::min(next, main) - start;
        const auto addr = u32(plc, desc + i * 8 + 2);
        need(!(addr & 0x80000000u));
        const bool ansi = (addr & 0x40000000u) != 0;
        const auto width = ansi ? 1u : 2u;
        const auto pos = (addr & 0x3fffffffu) / (ansi ? 2u : 1u);
        need(pos <= word.size() && count <= (word.size() - pos) / width);
        const auto take = std::min<size_t>(count, markdownLimit - consumed);
        const auto text = binaryText(word.subspan(pos, take * width), !ansi, ansi ? 1252u : 0u);
        for (size_t j = 0; j < text.size() && !md.sealed(); ++j) {
            if ((j & 255) == 0) budget.time();
            const auto c = text[j];
            if (c == 19) {
                need(fieldDepth < fields.size());
                fields[fieldDepth++] = false;
                ++hidden;
            } else if (c == 20 && fieldDepth) {
                if (!fields[fieldDepth - 1]) { fields[fieldDepth - 1] = true; --hidden; }
            } else if (c == 21 && fieldDepth) {
                if (!fields[--fieldDepth]) --hidden;
            } else if (!hidden) {
                if (c == L'\r' || c == L'\v' || c == L'\f' || c == 7)
                    flush(c == L'\r' && !para.empty() ?
                        wordHeading(word, table, pairs, pos + static_cast<uint32_t>(j) * width) : 0);
                else if (c >= L' ' || c == L'\t') {
                    if (para.size() < 8192) para += c;
                    else out.truncated = true;
                }
            }
        }
        consumed += take;
        if (take < count) { out.truncated = true; break; }
    }
    flush(0);
}

class Biff {
public:
    explicit Biff(Bytes bytes) : bytes_(bytes) { record(0); }
    void record(size_t offset) {
        id = u16(bytes_, offset);
        const auto n = u16(bytes_, offset + 2);
        pos = offset + 4;
        slice(bytes_, pos, n);
        end = pos + n;
    }
    Bytes payload() const { return bytes_.subspan(pos, end - pos); }
    uint8_t byte() {
        if (pos == end) continuation();
        return bytes_[pos++];
    }
    uint16_t word() {
        const auto lo = byte();
        return static_cast<uint16_t>(lo | (uint32_t{byte()} << 8));
    }
    uint32_t dword() {
        const auto lo = word();
        return lo | (uint32_t{word()} << 16);
    }
    std::wstring string(size_t count) {
        const auto flags = byte();
        const size_t runs = flags & 8 ? word() : 0;
        const size_t ext = flags & 4 ? dword() : 0;
        bool wide = (flags & 1) != 0;
        std::wstring text;
        text.reserve(std::min<size_t>(count, 121));
        for (size_t i = 0; i < count; ++i) {
            if (pos == end) { continuation(); wide = (byte() & 1) != 0; }
            need(end - pos >= (wide ? 2u : 1u));
            const auto c = wide ? word() : byte();
            if (i < 121) text += static_cast<wchar_t>(c);
        }
        skip(runs * 4);
        skip(ext);
        return text;
    }
    uint16_t id = 0;
    size_t pos = 0, end = 0;
private:
    void continuation() { record(end); need(id == 0x3c && pos < end); }
    void skip(size_t count) {
        need(count <= bytes_.size() - pos);
        while (count) {
            if (pos == end) continuation();
            const auto n = std::min(count, end - pos);
            pos += n;
            count -= n;
        }
    }
    Bytes bytes_;
};

double rkValue(uint32_t rk) {
    const double value = rk & 2 ? static_cast<double>(std::bit_cast<int32_t>(rk) >> 2) :
        std::bit_cast<double>(uint64_t{rk & ~3u} << 32);
    return rk & 1 ? value / 100 : value;
}
std::wstring biffNumber(double value, uint16_t format, bool epoch1904) {
    if (!std::isfinite(value)) return L"#ERROR";
    const double serial = epoch1904 ? value + 1462 : value < 60 ? value + 1 : value;
    if (((format >= 14 && format <= 22) || (format >= 45 && format <= 47)) && serial >= 0 && serial < 2958465) {
        SYSTEMTIME date{};
        if (VariantTimeToSystemTime(serial, &date)) {
            if (!epoch1904 && value >= 60 && value < 61) { date.wMonth = 2; date.wDay = 29; }
            wchar_t text[32]{};
            swprintf_s(text, L"%04u-%02u-%02u %02u:%02u:%02u", static_cast<unsigned>(date.wYear),
                static_cast<unsigned>(date.wMonth), static_cast<unsigned>(date.wDay), static_cast<unsigned>(date.wHour),
                static_cast<unsigned>(date.wMinute), static_cast<unsigned>(date.wSecond));
            return text;
        }
    }
    char text[48]{};
    const auto result = std::to_chars(text, text + sizeof(text), value, std::chars_format::general, 15);
    return result.ec == std::errc{} ? std::wstring(text, result.ptr) : L"#ERROR";
}

void binaryExcel(Compound& storage, const Budget& budget, OfficePreview& out) {
    const auto bytes = storage.get(storage.has(L"workbook") ? L"workbook" : L"book");
    Biff record(bytes);
    if (record.id != 0x0809 || u16(record.payload(), 0) != 0x0600) throw OfficeError::Legacy;
    need(u16(record.payload(), 2) == 5);
    std::vector<std::pair<size_t, std::wstring>> sheets;
    std::vector<std::wstring> strings;
    std::vector<uint16_t> formats;
    bool epoch1904 = false, sst = false, stringsLimited = false;
    for (; record.id != 0x0a; record.record(record.end)) {
        budget.time();
        const auto p = record.payload();
        switch (record.id) {
        case 0x2f: throw OfficeError::Protected;
        case 0x22: need(p.size() == 2); epoch1904 = u16(p, 0) != 0; break;
        case 0xe0:
            if (formats.size() == 8192) throw OfficeError::Limit;
            formats.push_back(u16(p, 2));
            break;
        case 0x85: {
            need(p.size() >= 8);
            if (p[5] != 0) break;
            if (sheets.size() == sheetLimit) { out.truncated = true; break; }
            record.pos += 6;
            const auto chars = record.byte();
            need(chars > 0 && chars <= 31);
            sheets.emplace_back(u32(p, 0), record.string(chars));
            break;
        }
        case 0xfc: {
            need(!sst && p.size() >= 8);
            sst = true;
            const auto total = record.dword(), unique = record.dword();
            need(unique <= total);
            constexpr uint32_t cap = 50000;
            for (uint32_t i = 0; i < std::min(unique, cap); ++i) {
                budget.time();
                const auto n = record.word();
                strings.push_back(record.string(n));
            }
            stringsLimited = unique > cap;
            out.truncated |= stringsLimited;
            break;
        }
        default: break;
        }
    }

    size_t textBudget = 512 * 1024;
    for (const auto& [offset, name] : sheets) {
        OfficeSheet sheet;
        sheet.name = name;
        record.record(offset);
        need(record.id == 0x0809 && u16(record.payload(), 0) == 0x0600 && u16(record.payload(), 2) == 0x10);
        size_t records = 0;
        for (record.record(record.end); record.id != 0x0a; record.record(record.end)) {
            budget.time();
            if (++records > 65536 || !textBudget) { sheet.truncated = true; break; }
            const auto id = record.id;
            const auto p = record.payload();
            if (id == 0x0200) {
                need(p.size() >= 12);
                sheet.truncated |= u32(p, 4) > rowLimit || u16(p, 10) > excelColumns;
                continue;
            }
            if (id != 0xfd && id != 0x0203 && id != 0x027e && id != 0xbd &&
                id != 0x0205 && id != 6 && id != 0x0204) continue;
            need(p.size() >= 6);
            const size_t row = u16(p, 0), col = u16(p, 2);
            const size_t cells = id == 0xbd ? (p.size() - 6) / 6 : 1;
            need(col < 256 && cells && cells <= 256 - col);
            if (id == 0xbd) need(p.size() == 6 + 6 * cells && u16(p, p.size() - 2) == col + cells - 1);
            if (row >= rowLimit || col + cells > excelColumns) sheet.truncated = true;
            if (row >= rowLimit || col >= excelColumns) continue; // BIFF cells need not be row-sorted.
            if (sheet.rows.size() <= row) sheet.rows.resize(row + 1);
            auto& values = sheet.rows[row];
            const auto keep = std::min(cells, excelColumns - col);
            if (values.size() < col + keep) values.resize(col + keep);
            for (size_t i = 0; i < keep; ++i) {
                const auto xf = u16(p, 4 + 6 * i);
                const auto v = 6 + 6 * i;
                std::wstring value;
                if (id == 0xfd) {
                    need(p.size() == 10);
                    const auto index = u32(p, v);
                    need(index < strings.size() || stringsLimited);
                    value = index < strings.size() ? strings[index] : L"…";
                } else if (id == 0x0204) {
                    record.pos += v;
                    const auto n = record.word();
                    value = record.string(n);
                } else if (id == 0x0205) {
                    need(p.size() == 8);
                    value = p[v + 1] ? L"#ERROR" : p[v] ? L"TRUE" : L"FALSE";
                } else if (id == 6 && u16(p, v + 6) == 0xffff) {
                    need(p[v] <= 3);
                    if (p[v] == 0) {
                        record.record(record.end);
                        need(record.id == 0x0207);
                        const auto n = record.word();
                        value = record.string(n);
                    } else if (p[v] == 1) value = p[v + 2] ? L"TRUE" : L"FALSE";
                    else if (p[v] == 2) value = L"#ERROR";
                } else {
                    const auto number = id == 0x027e || id == 0xbd ? rkValue(u32(p, v)) :
                        std::bit_cast<double>(u64(p, v));
                    value = biffNumber(number, xf < formats.size() ? formats[xf] : 0, epoch1904);
                }
                const auto cap = std::min<size_t>(120, textBudget);
                sheet.truncated |= value.size() > cap;
                values[col + i] = clipText(value, cap);
                textBudget -= values[col + i].size();
            }
        }
        out.truncated |= sheet.truncated;
        out.sheets.push_back(std::move(sheet));
    }
}

struct Atom {
    uint16_t type;
    unsigned version, instance;
    Bytes data;
    size_t end;
};
Atom atom(Bytes bytes, size_t pos) {
    const auto flags = u16(bytes, pos), type = u16(bytes, pos + 2);
    const auto size = u32(bytes, pos + 4);
    return {type, flags & 15u, static_cast<unsigned>(flags) >> 4, slice(bytes, pos + 8, size), pos + 8 + size};
}
bool slideText(const Atom& item, const Budget& budget, OfficePreview& out,
               std::vector<std::wstring>& text, size_t& left, unsigned depth = 0) {
    budget.time();
    if (depth > 48) throw OfficeError::Limit;
    if (item.type == 4000 || item.type == 4008) {
        const bool wide = item.type == 4000;
        const unsigned width = wide ? 2u : 1u;
        need(item.data.size() % width == 0);
        const auto available = item.data.size() / width;
        const auto n = std::min({left, available, size_t{8192}});
        if (n) text.push_back(binaryText(item.data.first(n * width), wide));
        out.truncated |= n < available;
        left -= n;
    } else if (item.version == 15) {
        for (size_t pos = 0; pos < item.data.size();) {
            const auto child = atom(item.data, pos);
            if (!slideText(child, budget, out, text, left, depth + 1)) return false;
            pos = child.end;
        }
    }
    return left != 0;
}

void binarySlides(Compound& storage, const Budget& budget, OfficePreview& out, Markdown& md) {
    const auto userBytes = storage.get(L"current user");
    const auto user = atom(userBytes, 0);
    need(user.type == 4086 && user.data.size() >= 12);
    const auto token = u32(user.data, 4);
    if (token == 0xf3d1c4df) throw OfficeError::Protected;
    need(token == 0xe391c05f);
    const auto bytes = storage.get(L"powerpoint document");
    auto edit = u32(user.data, 8);
    std::optional<uint32_t> document;
    std::unordered_set<uint32_t> edits;
    std::unordered_map<uint32_t, uint32_t> persisted;
    do {
        budget.time();
        need(edits.insert(edit).second);
        const auto item = atom(bytes, edit);
        need(item.type == 4085 && item.data.size() >= 28);
        if (item.data.size() >= 32 && u32(item.data, 28)) throw OfficeError::Protected;
        if (!document) document = u32(item.data, 16);
        const auto dir = atom(bytes, u32(item.data, 12));
        need(dir.type == 6002 || dir.type == 6001);
        for (size_t p = 0; p < dir.data.size();) {
            budget.time();
            const auto h = u32(dir.data, p);
            const auto id = h & 0xfffffu, count = h >> 20;
            p += 4;
            need(count && count <= (dir.data.size() - p) / 4);
            for (uint32_t i = 0; i < count; ++i, p += 4) {
                if (persisted.size() == 65536) throw OfficeError::Limit;
                persisted.try_emplace(id + i, u32(dir.data, p)); // latest edit wins
            }
        }
        edit = u32(item.data, 8);
    } while (edit);
    const auto lookup = [&](uint32_t id) {
        const auto it = persisted.find(id);
        need(it != persisted.end());
        return atom(bytes, it->second);
    };
    const auto doc = lookup(*document);
    need(doc.type == 1000);
    for (size_t p = 0; p < doc.data.size();) {
        budget.time();
        const auto list = atom(doc.data, p);
        p = list.end;
        if (list.type != 4080 || list.instance != 0) continue;
        std::vector<std::wstring> text;
        bool page = false;
        size_t left = md.remaining();
        const auto emit = [&] {
            if (!page) return;
            std::wstring title;
            if (!text.empty()) { title = std::move(text.front()); text.erase(text.begin()); }
            slideMarkdown(out, md, title, text);
            text.clear();
        };
        for (size_t j = 0; j < list.data.size();) {
            budget.time();
            const auto item = atom(list.data, j);
            j = item.end;
            bool complete = true;
            if (item.type == 1011) {
                emit();
                if (out.slides.size() >= slideLimit || md.sealed()) { out.truncated = true; return; }
                const auto slide = lookup(u32(item.data, 0));
                need(slide.type == 1006);
                page = true;
                left = md.remaining();
                complete = slideText(slide, budget, out, text, left);
            } else if (page) complete = slideText(item, budget, out, text, left);
            if (!complete) { emit(); out.truncated = true; return; }
        }
        emit();
    }
}

void legacyOffice(Source& source, const Budget& budget, OfficePreview& out, Markdown& md) {
    Compound storage(source, budget);
    if (storage.has(L"encryptioninfo") || storage.has(L"encryptedpackage") || storage.has(L"encryptedsummary"))
        throw OfficeError::Protected;
    if (out.kind == OfficeKind::Word) binaryWord(storage, budget, out, md);
    else if (out.kind == OfficeKind::Excel) binaryExcel(storage, budget, out);
    else if (out.kind == OfficeKind::PowerPoint) binarySlides(storage, budget, out, md);
    else throw OfficeError::Legacy;
}

} // namespace

MarkdownDocument readPackageText(const std::wstring& path, bool epub, CancelToken cancel) {
    MarkdownDocument model;
    try {
        Budget budget;
        budget.cancelled = cancel;
        budget.remaining = 8 * 1024 * 1024;
        Source source(path);
        Zip zip(source, budget);
        OfficePreview out;
        Markdown md(out, &model);
        std::vector<std::string> parts;
        if (epub) {
            for (const auto& entry : zip.parts())
                if (entry.first.ends_with(".xhtml")) parts.push_back(entry.first);
            std::sort(parts.begin(), parts.end());
        } else parts.emplace_back("content.xml");
        // Static paragraphs and tables only: no CSS, scripts, images, links or external entities.
        for (const auto& part : parts) {
            if (md.sealed() || model.blocks.size() >= 2048) { model.truncated = true; break; }
            Xml xml(zip, part, budget);
            std::wstring line;
            int level = 0;
            bool active = false;
            UINT depth = 0;
            std::vector<std::vector<std::wstring>> grid;
            bool inTable = false, inCell = false;
            size_t columns = 0;
            while (xml.next()) {
                if (md.sealed() || model.blocks.size() >= 2048) { model.truncated = true; break; }
                if (!active && (xml.start() || xml.end())) {
                    const auto key = xml.tag();
                    if (key == L"table" && xml.start() && !xml.empty()) {
                        if (inTable) throw OfficeError::Limit;
                        inTable = true;
                        columns = 0;
                        grid.clear();
                    } else if (inTable && key == L"table" && xml.end()) {
                        if (columns) md.table(grid, columns);
                        inTable = inCell = false;
                    } else if (inTable && xml.start() && (key == L"table-row" || key == L"tr")) {
                        if (grid.size() >= 120) { model.truncated = true; break; }
                        grid.emplace_back();
                        inCell = false;
                    } else if (inTable && !grid.empty() &&
                               (key == L"table-cell" || key == L"covered-table-cell" || key == L"th" || key == L"td")) {
                        inCell = xml.start() && !xml.empty();
                        if (xml.start()) {
                            if (grid.back().size() >= 64) { model.truncated = true; break; }
                            grid.back().emplace_back();
                            columns = std::max(columns, grid.back().size());
                        }
                    }
                }
                if (inCell) {
                    auto& cell = grid.back().back();
                    if (xml.end() && xml.tag() == L"p" && !cell.empty() && cell.size() < 120) cell += L' ';
                    const auto value = xml.characters();
                    if (value.size() > 120 - cell.size()) model.truncated = true;
                    cell.append(value.substr(0, 120 - cell.size()));
                    continue;
                }
                if (active) {
                    if (xml.end() && xml.depth() == depth + 1) {
                        if (!line.empty()) md.paragraph(line, level);
                        active = false;
                        if (md.sealed() || model.blocks.size() >= 2048) { model.truncated = true; break; }
                    } else {
                        auto value = xml.characters();
                        const size_t room = 8192 - line.size();
                        if (value.size() > room) model.truncated = true;
                        line.append(value.substr(0, room));
                    }
                } else if (xml.start() && !xml.empty()) {
                    auto name = xml.tag();
                    level = name == L"h" ? 1 : name.size() == 2 && name[0] == L'h' &&
                        name[1] >= L'1' && name[1] <= L'6' ? name[1] - L'0' : 0;
                    if (name != L"p" && !level) continue;
                    active = true;
                    depth = xml.depth();
                    line.clear();
                }
            }
            if (inTable && columns && !md.sealed() && model.blocks.size() < 2048) md.table(grid, columns);
        }
        model.truncated |= out.truncated;
    } catch (OfficeError) { model.truncated = true; }
    return model;
}

static OfficePreview readOffice(const std::wstring& path, MarkdownDocument* model, const std::atomic_bool* cancel,
                                size_t selected = SIZE_MAX) {
    OfficePreview out;
    const auto dot = path.rfind(L'.');
    if (dot != path.npos) {
        auto ext = path.substr(dot + 1);
        for (auto& c : ext) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        out.kind = officeKindForExtension(ext);
    }
    try {
        need(!path.empty() && path.find(L'\0') == path.npos);
        Budget budget;
        budget.cancelled = cancel;
        budget.time();
        Source source(path);
        std::array<uint8_t, 8> magic{};
        source.read(0, magic);
        constexpr std::array<uint8_t, 8> compound{0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};
        Markdown markdown(out, model);
        if (magic == compound) {
            legacyOffice(source, budget, out, markdown);
            return out;
        }
        need(out.kind != OfficeKind::Unknown && u32(magic, 0) == 0x04034b50);
        Zip zip(source, budget);
        if (out.kind == OfficeKind::Word) word(zip, budget, out, markdown);
        else if (out.kind == OfficeKind::Excel) excel(zip, budget, out, selected);
        else powerpoint(zip, budget, out, markdown);
    } catch (OfficeError e) {
        if (e == OfficeError::Limit && (!out.markdown.empty() || !out.slides.empty() ||
            std::any_of(out.sheets.begin(), out.sheets.end(), [](const auto& sheet) { return !sheet.rows.empty(); }))) {
            out.truncated = true;
            return out;
        }
        const auto kind = out.kind;
        out = {};
        out.kind = kind;
        switch (e) {
        case OfficeError::Protected: out.noticeCode = L"office-protected"; break;
        case OfficeError::Limit: out.noticeCode = L"office-limit"; break;
        case OfficeError::Timeout: out.noticeCode = L"timeout"; break;
        case OfficeError::Legacy: out.noticeCode = L"office-legacy"; break;
        default: out.noticeCode = L"invalid-office"; break;
        }
    }
    return out;
}
OfficePreview readOfficeTab(const std::wstring& path, size_t selected, CancelToken cancel) {
    return readOffice(path, nullptr, cancel, selected);
}
OfficePreview readOfficePreview(const std::wstring& path, CancelToken cancel) {
    return readOffice(path, nullptr, cancel);
}

OfficePreview readWordModel(const std::wstring& path, MarkdownDocument& model, const std::atomic_bool* cancel) {
    model = {};
    auto out = readOffice(path, &model, cancel);
    if (!out.noticeCode.empty()) model = {};
    model.truncated = out.truncated;
    return out;
}
} // namespace fp
