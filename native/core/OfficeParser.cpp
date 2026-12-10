#include "Phase3Models.h"

#include <windows.h>
#include <shlwapi.h>
#include <xmllite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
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
constexpr size_t partLimit = 4 * 1024 * 1024, packageLimit = 16 * 1024 * 1024;
constexpr size_t markdownLimit = 160 * 1024, zipDirectoryLimit = 8 * 1024 * 1024;
constexpr size_t rowLimit = 120, excelColumns = 64, sheetLimit = 16, slideLimit = 150;
enum class OfficeError { Invalid, Limit, Protected, Timeout };
void need(bool valid) { if (!valid) throw OfficeError::Invalid; }
void check(HRESULT hr) {
    if (hr == SC_E_MAXELEMENTDEPTH || hr == SC_E_MAXENTITYEXPANSION) throw OfficeError::Limit;
    need(SUCCEEDED(hr));
}
struct Budget {
    ULONGLONG start = GetTickCount64();
    size_t remaining = packageLimit;
    void time() const { if (GetTickCount64() - start >= 2000) throw OfficeError::Timeout; }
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
        : file_(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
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
    return static_cast<uint16_t>(b[p] | (uint32_t{b[p + 1]} << 8));
}
uint32_t u32(Bytes b, size_t p) { return u16(b, p) | (uint32_t{u16(b, p + 2)} << 16); }
uint64_t u64(Bytes b, size_t p) { return u32(b, p) | (uint64_t{u32(b, p + 4)} << 32); }

constexpr auto crcTable() {
    std::array<uint32_t, 256> table{};
    for (unsigned i = 0; i < table.size(); ++i) {
        uint32_t c = i;
        for (unsigned bit = 0; bit < 8; ++bit) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
        table[i] = c;
    }
    return table;
}
uint32_t crc32(Bytes data) {
    static constexpr auto table = crcTable();
    uint32_t crc = UINT32_MAX;
    for (const auto b : data) crc = table[(crc ^ b) & 255] ^ (crc >> 8);
    return ~crc;
}

// Raw RFC 1951. Canonical codes are read most-significant bit first from
// the bitstream; ordinary numeric fields are packed least-significant first.
class Bits {
public:
    explicit Bits(Bytes input) : input_(input) {}
    uint32_t get(unsigned n) {
        while (held_ < n) {
            need(pos_ < input_.size());
            value_ |= uint32_t{input_[pos_++]} << held_;
            held_ += 8;
        }
        const auto out = value_ & ((uint32_t{1} << n) - 1);
        value_ >>= n;
        held_ -= n;
        return out;
    }
    void align() { get(held_ % 8); }
    Bytes stored(size_t n) {
        need(!held_ && n <= input_.size() - pos_);
        const auto slice = input_.subspan(pos_, n);
        pos_ += n;
        return slice;
    }
    bool atEnd() const { return pos_ == input_.size(); }
private:
    Bytes input_;
    size_t pos_ = 0;
    uint32_t value_ = 0;
    unsigned held_ = 0;
};

struct Huffman {
    std::array<unsigned, 16> count{};
    std::array<uint16_t, 288> symbols{};
    unsigned top = 0;
    Huffman() = default;
    Huffman(Bytes lengths, bool single, bool empty = false) {
        need(lengths.size() <= symbols.size());
        for (const auto len : lengths) {
            need(len < count.size());
            if (len) { ++count[len]; top = std::max(top, unsigned{len}); }
        }
        if (!top) { need(empty); return; }
        int left = 1;
        std::array<unsigned, 16> offsets{};
        for (unsigned len = 1; len <= top; ++len) {
            left = left * 2 - static_cast<int>(count[len]);
            need(left >= 0);
            offsets[len] = offsets[len - 1] + count[len - 1];
        }
        need(left == 0 || (single && top == 1 && count[1] == 1));
        for (size_t symbol = 0; symbol < lengths.size(); ++symbol) {
            const auto len = lengths[symbol];
            if (len) symbols[offsets[len]++] = static_cast<uint16_t>(symbol);
        }
    }
    uint16_t read(Bits& bits) const {
        unsigned code = 0, first = 0, index = 0;
        for (unsigned len = 1; len <= top; ++len) {
            code = (code << 1) | bits.get(1);
            if (code - first < count[len]) return symbols[index + code - first];
            index += count[len];
            first = (first + count[len]) << 1;
        }
        throw OfficeError::Invalid;
    }
};

struct Trees { Huffman literals, distances; };
Trees fixedTrees() {
    std::array<uint8_t, 288> len{};
    std::fill_n(len.begin(), 144, uint8_t{8});
    std::fill_n(len.begin() + 144, 112, uint8_t{9});
    std::fill_n(len.begin() + 256, 24, uint8_t{7});
    std::fill_n(len.begin() + 280, 8, uint8_t{8});
    std::array<uint8_t, 32> dist{};
    dist.fill(5);
    return {Huffman(len, false), Huffman(dist, false)};
}
Trees dynamicTrees(Bits& bits) {
    constexpr unsigned order[] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    const auto nl = bits.get(5) + 257, nd = bits.get(5) + 1, nc = bits.get(4) + 4;
    need(nl <= 286);
    std::array<uint8_t, 19> codeLengths{};
    for (unsigned i = 0; i < nc; ++i) codeLengths[order[i]] = static_cast<uint8_t>(bits.get(3));
    const Huffman codes(codeLengths, false);
    std::array<uint8_t, 318> lengths{};
    for (unsigned i = 0; i < nl + nd;) {
        const auto value = codes.read(bits);
        if (value <= 15) { lengths[i++] = static_cast<uint8_t>(value); continue; }
        unsigned repeat = 0;
        uint8_t len = 0;
        if (value == 16) {
            need(i > 0);
            repeat = bits.get(2) + 3;
            len = lengths[i - 1];
        } else if (value == 17) repeat = bits.get(3) + 3;
        else { need(value == 18); repeat = bits.get(7) + 11; }
        need(repeat <= nl + nd - i);
        std::fill_n(lengths.begin() + i, repeat, len);
        i += repeat;
    }
    need(lengths[256] != 0);
    return {Huffman(Bytes(lengths).first(nl), true), Huffman(Bytes(lengths).subspan(nl, nd), true, true)};
}

std::vector<uint8_t> inflate(Bytes compressed, size_t expected, const Budget& budget) {
    constexpr unsigned lengthBase[] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    constexpr unsigned lengthExtra[] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    constexpr unsigned distanceBase[] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,
        2049,3073,4097,6145,8193,12289,16385,24577};
    Bits bits(compressed);
    std::vector<uint8_t> output;
    output.reserve(expected);
    static const Trees fixed = fixedTrees();
    bool final = false;
    size_t iterations = 0;
    do {
        if ((++iterations & 1023) == 0) budget.time();
        final = bits.get(1) != 0;
        const auto type = bits.get(2);
        if (!type) {
            bits.align();
            const auto size = bits.get(16);
            need((size ^ 0xffff) == bits.get(16) && size <= expected - output.size());
            const auto data = bits.stored(size);
            output.insert(output.end(), data.begin(), data.end());
            continue;
        }
        need(type == 1 || type == 2);
        Trees dynamic;
        if (type == 2) dynamic = dynamicTrees(bits);
        const auto& tree = type == 1 ? fixed : dynamic;
        for (;;) {
            if ((++iterations & 1023) == 0) budget.time();
            const auto symbol = tree.literals.read(bits);
            if (symbol < 256) {
                need(output.size() < expected);
                output.push_back(static_cast<uint8_t>(symbol));
            } else if (symbol == 256) {
                break;
            } else {
                need(symbol <= 285);
                const auto code = symbol - 257;
                const auto count = lengthBase[code] + bits.get(lengthExtra[code]);
                const auto slot = tree.distances.read(bits);
                need(slot < std::size(distanceBase));
                const auto distance = distanceBase[slot] + bits.get(slot < 4 ? 0 : unsigned{slot} / 2 - 1);
                need(distance <= output.size() && count <= expected - output.size());
                // Length/distance copies may overlap; grow one byte at a time.
                size_t p = output.size() - distance;
                for (unsigned i = 0; i < count; ++i) output.push_back(output[p++]);
            }
        }
    } while (!final);
    need(output.size() == expected && bits.atEnd());
    return output;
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
            if (path.ends_with(".xml") || path.ends_with(".rels")) {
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
        need(crc32(plain) == item.crc);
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

// CFB protection probe: root-level stream names and small legacy headers
// only. No embedded objects or COM structured-storage activation.
bool protectedCompound(Source& source, const Budget& budget) {
    if (source.size < 512 || source.size > 32ull * 1024 * 1024) return false;
    std::array<uint8_t, 512> header{};
    source.read(0, header);
    const auto major = u16(header, 26), shift = u16(header, 30);
    if (u16(header, 28) != 0xfffe || !((major == 3 && shift == 9) || (major == 4 && shift == 12))) return false;
    const uint32_t side = 1u << shift;
    if (source.size < side * 2 || source.size % side) return false;
    const auto sectors = static_cast<uint32_t>(source.size / side - 1);
    const auto fats = u32(header, 44);
    if (!fats || fats > sectors || uint64_t{fats} * (side / 4) < sectors) return false;
    const auto readSector = [&](uint32_t id, std::span<uint8_t> out) {
        need(id < sectors);
        source.read((uint64_t{id} + 1) * side, out);
    };
    std::vector<uint32_t> fat;
    fat.reserve(sectors);
    std::vector<uint8_t> block(side), difat(side);
    std::unordered_set<uint32_t> seen;
    auto addFat = [&](uint32_t id) {
        need(seen.insert(id).second);
        readSector(id, block);
        for (size_t i = 0; i < side && fat.size() < sectors; i += 4) fat.push_back(u32(block, i));
    };
    uint32_t loaded = 0;
    for (; loaded < fats && loaded < 109; ++loaded) addFat(u32(header, 76 + 4 * loaded));
    auto dif = u32(header, 68);
    for (uint32_t i = 0; loaded < fats && i < u32(header, 72); ++i) {
        budget.time();
        need(seen.insert(dif).second);
        readSector(dif, difat);
        for (size_t j = 0; j < side - 4 && loaded < fats; j += 4, ++loaded) addFat(u32(difat, j));
        dif = u32(difat, side - 4);
    }
    need(loaded == fats && fat.size() == sectors);
    std::vector<uint8_t> directory;
    uint32_t sid = u32(header, 48);
    for (; sid != 0xfffffffe; sid = fat[sid]) {
        budget.time();
        need(sid < sectors && seen.insert(sid).second && directory.size() < 2 * 1024 * 1024);
        readSector(sid, block);
        directory.insert(directory.end(), block.begin(), block.end());
    }
    if (directory.size() < 128 || directory[66] != 5) return false;
    const auto readChain = [&](uint32_t first, size_t bytes) {
        std::vector<uint8_t> out;
        std::unordered_set<uint32_t> visited;
        for (auto at = first; out.size() < bytes; at = fat[at]) {
            budget.time();
            need(at < sectors && !seen.contains(at) && visited.insert(at).second);
            readSector(at, block);
            const auto n = std::min(bytes - out.size(), size_t{side});
            out.insert(out.end(), block.begin(), block.begin() + static_cast<ptrdiff_t>(n));
        }
        return out;
    };
    std::vector<uint8_t> miniFat, miniStore;
    const auto prefix = [&](uint32_t start, uint64_t length, size_t max) {
        const auto n = static_cast<size_t>(std::min<uint64_t>(length, max));
        if (length >= 4096) return readChain(start, n);
        if (!n) return std::vector<uint8_t>{};
        if (miniFat.empty()) {
            const auto fatLength = uint64_t{u32(header, 64)} * side;
            const auto storeLength = u64(directory, 120);
            if (!fatLength || fatLength > 2 * 1024 * 1024 || !storeLength || storeLength > 2 * 1024 * 1024)
                return std::vector<uint8_t>{};
            miniFat = readChain(u32(header, 60), static_cast<size_t>(fatLength));
            miniStore = readChain(u32(directory, 116), static_cast<size_t>(storeLength));
        }
        std::vector<uint8_t> out;
        std::unordered_set<uint32_t> visited;
        for (auto at = start; out.size() < n; at = u32(miniFat, size_t{at} * 4)) {
            need(at < miniFat.size() / 4 && at <= miniStore.size() / 64 && visited.insert(at).second);
            const auto offset = size_t{at} * 64, used = std::min(n - out.size(), size_t{64});
            need(used <= miniStore.size() - offset);
            auto part = Bytes(miniStore).subspan(offset, used);
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    };
    std::vector<uint32_t> pending{u32(directory, 76)};
    std::unordered_set<uint32_t> dirs;
    while (!pending.empty()) {
        const auto id = pending.back(); pending.pop_back();
        if (id == UINT32_MAX) continue;
        need(id && id < directory.size() / 128 && dirs.insert(id).second);
        const auto entry = Bytes(directory).subspan(size_t{id} * 128, 128);
        pending.push_back(u32(entry, 68));
        pending.push_back(u32(entry, 72));
        if (entry[66] != 2) continue;
        const auto n = u16(entry, 64);
        need(n >= 2 && n <= 64 && n % 2 == 0 && u16(entry, n - 2) == 0);
        std::wstring name;
        for (size_t i = 0; i + 2 < n; i += 2) name += static_cast<wchar_t>(u16(entry, i));
        if (_wcsicmp(name.c_str(), L"EncryptionInfo") == 0 || _wcsicmp(name.c_str(), L"EncryptedPackage") == 0)
            return true;
        const auto start = u32(entry, 116);
        const auto length = u64(entry, 120);
        if (_wcsicmp(name.c_str(), L"WordDocument") == 0) {
            const auto fib = prefix(start, length, 12);
            if (fib.size() == 12 && u16(fib, 0) == 0xa5ec && (u16(fib, 10) & 0x8100)) return true;
        } else if (_wcsicmp(name.c_str(), L"Current User") == 0) {
            const auto current = prefix(start, length, 16);
            if (current.size() == 16 && u32(current, 12) == 0xf3d1c4df) return true;
        } else if (_wcsicmp(name.c_str(), L"Workbook") == 0 || _wcsicmp(name.c_str(), L"Book") == 0) {
            const auto workbook = prefix(start, length, 64 * 1024);
            for (size_t pos = 0; workbook.size() - pos >= 4;) {
                const auto record = u16(workbook, pos), recordBytes = u16(workbook, pos + 2);
                if (!pos && record != 0x0809 && record != 0x0409 && record != 0x0209 && record != 0x0009) break;
                pos += 4;
                if (recordBytes > workbook.size() - pos || record == 0x000a) break;
                if (record == 0x002f) return true; // BIFF FILEPASS
                pos += recordBytes;
            }
        }
        if (_wcsicmp(name.c_str(), L"EncryptedSummary") == 0) return true;
    }
    return false;
}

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
Element readXml(Zip& zip, const std::string& part, Ns ns, View rootName, const Budget& budget) {
    const auto plain = zip.read(part);
    need(!plain.empty());
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(plain.data(), static_cast<UINT>(plain.size())));
    need(stream.Get() != nullptr);
    ComPtr<IXmlReader> xml;
    check(CreateXmlReader(__uuidof(IXmlReader), reinterpret_cast<void**>(xml.GetAddressOf()), nullptr));
    check(xml->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit));
    check(xml->SetProperty(XmlReaderProperty_XmlResolver, 0));
    check(xml->SetProperty(XmlReaderProperty_MaxElementDepth, 64));
    check(xml->SetInput(stream.Get()));
    Element root;
    std::vector<Element*> stack;
    bool sawRoot = false;
    size_t nodes = 0, operations = 0;
    XmlNodeType type{};
    HRESULT hr = S_OK;
    while ((hr = xml->Read(&type)) == S_OK) {
        if ((++operations & 255) == 0) budget.time();
        if (type == XmlNodeType_Element) {
            if (++nodes > 75000) throw OfficeError::Limit;
            Element* e = nullptr;
            if (stack.empty()) {
                need(!sawRoot);
                sawRoot = true;
                e = &root;
            } else e = &stack.back()->children.emplace_back();
            e->name = local(xml.Get());
            e->ns = xmlNs(xml.Get());
            const bool empty = xml->IsEmptyElement() != FALSE;
            HRESULT attrs = xml->MoveToFirstAttribute();
            const bool hasAttrs = attrs == S_OK;
            size_t count = 0;
            while (attrs == S_OK) {
                if (++count > 96) throw OfficeError::Limit;
                const auto attrName = std::wstring(local(xml.Get()));
                const auto attrNs = xmlNs(xml.Get());
                if (attrNs != Ns::Other) {
                    const auto val = xmlValue(xml.Get());
                    if (val.size() > 8192) throw OfficeError::Limit;
                    e->attrs.push_back({attrName, std::wstring(val), attrNs});
                }
                attrs = xml->MoveToNextAttribute();
            }
            check(attrs);
            if (hasAttrs) check(xml->MoveToElement());
            if (!empty) stack.push_back(e);
        } else if (type == XmlNodeType_EndElement) {
            need(!stack.empty());
            stack.pop_back();
        } else if (!stack.empty() && (type == XmlNodeType_Text || type == XmlNodeType_CDATA ||
            type == XmlNodeType_Whitespace)) {
            stack.back()->text.append(xmlValue(xml.Get()));
        }
    }
    check(hr);
    need(sawRoot && stack.empty() && root.is(ns, rootName));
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
    explicit Markdown(OfficePreview& out) : out_(out) {}
    void add(View text) {
        if (sealed_) return;
        const auto bytes = utf8Size(text);
        if (bytes > markdownLimit - used_) { out_.truncated = sealed_ = true; return; }
        out_.markdown.append(text);
        used_ += bytes;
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
            if (View(L"\\`*_{}[]<>()#+-.!|~:&").find(c) != View::npos) result += L'\\';
            result += c;
        }
        return result;
    }
    bool sealed() const { return sealed_; }
private:
    OfficePreview& out_;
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
    const auto doc = readXml(zip, "word/document.xml", w, L"document", budget);
    const auto* body = doc.child(w, L"body");
    need(body != nullptr);
    const auto ordered = wordOrdered(zip, budget);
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
            auto line = std::wstring(depth * 3, L' ') + (ordered.contains((uint64_t{id} << 4) | depth) ? L"1. " : L"- ");
            md.add(line + md.text(source, 8192) + L'\n');
            listed = true;
        } else {
            if (listed) { md.add(L"\n"); listed = false; }
            const auto level = props ? heading(*props) : 0;
            auto line = level ? std::wstring(static_cast<size_t>(level), L'#') + L' ' : std::wstring{};
            if (!source.empty()) md.add(line + md.text(source, 8192) + L"\n\n");
        }
    };
    const auto table = [&](const Element& tbl) {
        if (listed) { md.add(L"\n"); listed = false; }
        std::vector<std::vector<std::wstring>> data;
        size_t columns = 0;
        for (const auto& tr : tbl.children) if (tr.is(w, L"tr")) {
            if (data.size() == rowLimit) { out.truncated = true; break; }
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
        }
        if (!columns) return;
        for (size_t i = 0; i < data.size() && !md.sealed(); ++i) {
            data[i].resize(columns);
            md.add(pipeRow(data[i], md));
            if (!i) md.add(pipeSeparator(columns));
        }
        md.add(L"\n");
    };
    walk(*body, [&](const Element& el) {
        if (md.sealed()) return false;
        if (el.is(w, L"p")) paragraph(el);
        else if (el.is(w, L"tbl")) table(el);
        else return el.is(w, L"sdt") || el.is(w, L"sdtContent") || el.is(w, L"customXml");
        return false;
    });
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

OfficeSheet sheet(Zip& zip, const Budget& budget, const std::string& path, View name,
    const std::vector<std::wstring>& shared, size_t& textBudget) {
    constexpr Ns x = Ns::Excel;
    const auto doc = readXml(zip, path, x, L"worksheet", budget);
    OfficeSheet out;
    out.name = clipText(name, 120);
    out.truncated = name.size() > 120;
    const auto* data = doc.child(x, L"sheetData");
    if (!data) return out;
    uint32_t prevRow = 0;
    for (const auto& raw : data->children) if (raw.is(x, L"row")) {
        const auto r = number(raw.attr(L"r")).value_or(prevRow + 1);
        need(r && r <= 1048576 && r > prevRow);
        prevRow = r;
        uint32_t prevCol = 0;
        for (const auto& cell : raw.children) if (cell.is(x, L"c")) {
            const auto ref = cell.attr(L"r");
            const auto [y, xPos] = ref.empty() ? std::pair{r, prevCol + 1} : coordinate(ref);
            need(y == r && xPos > prevCol && xPos <= 16384);
            prevCol = xPos;
            const auto kind = cell.attr(L"t");
            const auto* cached = cell.child(x, L"v");
            const auto* inlineValue = cell.child(x, L"is");
            if (!cached && !(kind == L"inlineStr" && inlineValue)) continue;
            if (r > rowLimit || xPos > excelColumns) { out.truncated = true; continue; }
            std::wstring text;
            View value = cached ? View(cached->text) : View{};
            if (kind == L"s") {
                const auto index = number(value);
                need(index && *index < shared.size());
                value = shared[*index];
            } else if (kind == L"inlineStr" && inlineValue) {
                text = runs(*inlineValue, x, 120, out.truncated);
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
            auto& row = out.rows[r - 1];
            if (row.size() < xPos) row.resize(xPos);
            row[xPos - 1] = std::move(display);
        }
    }
    return out;
}

void excel(Zip& zip, const Budget& budget, OfficePreview& out, Markdown& md) {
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
    std::vector<std::wstring> shared;
    if (!stringPath.empty()) {
        const auto strings = readXml(zip, stringPath, x, L"sst", budget);
        for (const auto& item : strings.children) if (item.is(x, L"si")) {
            if (shared.size() == 50000) throw OfficeError::Limit;
            shared.push_back(runs(item, x, 121, out.truncated));
        }
    }
    const auto numbered = rels.byId.empty() && !zip.has("xl/_rels/workbook.xml.rels") ?
        numberedParts(zip, "xl/worksheets/sheet") : std::vector<std::pair<uint32_t, std::string>>{};
    size_t order = 0, textBudget = 512 * 1024;
    for (const auto& def : definitions->children) if (def.is(x, L"sheet")) {
        if (order >= sheetLimit) { out.truncated = true; break; }
        const auto name = def.attr(L"name");
        need(!name.empty());
        const auto* rel = relation(rels, def.attr(L"id", Ns::Relationship), L"worksheet", "xl/worksheets/");
        std::string part;
        if (rel) part = rel->target;
        else if (!numbered.empty() && order < numbered.size()) part = numbered[order].second;
        ++order;
        OfficeSheet content;
        if (part.empty()) { // Keep the sheet name even if this is a chart sheet.
            content.name = clipText(name, 120);
            content.truncated = true;
        } else content = sheet(zip, budget, part, name, shared, textBudget);
        out.truncated |= content.truncated;
        md.add(L"## " + md.text(content.name, 120) + L"\n\n");
        size_t columns = 0;
        for (const auto& row : content.rows) columns = std::max(columns, row.size());
        if (columns) {
            std::vector<std::wstring> labels;
            for (size_t c = 0; c < columns; ++c) {
                std::wstring label;
                if (c >= 26) label += static_cast<wchar_t>(L'A' + c / 26 - 1);
                label += static_cast<wchar_t>(L'A' + c % 26);
                labels.push_back(std::move(label));
            }
            md.add(pipeRow(labels, md));
            md.add(pipeSeparator(columns));
            for (const auto& row : content.rows) {
                if (md.sealed()) break;
                auto padded = row;
                padded.resize(columns);
                md.add(pipeRow(padded, md));
            }
            md.add(L"\n");
        }
        out.sheets.push_back(std::move(content));
    }
}

void powerpoint(Zip& zip, const Budget& budget, OfficePreview& out, Markdown& md) {
    constexpr Ns p = Ns::Present, a = Ns::Drawing;
    constexpr auto path = "ppt/presentation.xml";
    std::vector<std::string> slides;
    if (zip.has(path)) {
        const auto doc = readXml(zip, path, p, L"presentation", budget);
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
        const auto doc = readXml(zip, part, p, L"sld", budget);
        std::wstring title;
        std::vector<std::wstring> paragraphs;
        walk(doc, [&](const Element& el) {
            if (el.is(p, L"sp")) {
                const auto* props = el.child(p, L"nvSpPr");
                const auto* nv = props ? props->child(p, L"nvPr") : nullptr;
                const auto* placeholder = nv ? nv->child(p, L"ph") : nullptr;
                const auto kind = placeholder ? placeholder->attr(L"type") : View{};
                const auto* body = el.child(p, L"txBody");
                if (!body) return false;
                for (const auto& para : body->children) if (para.is(a, L"p")) {
                    auto value = runs(para, a, 8192, out.truncated);
                    if (value.empty()) continue;
                    if (title.empty() && (kind == L"title" || kind == L"ctrTitle")) title = std::move(value);
                    else paragraphs.push_back(std::move(value));
                }
                return false;
            }
            // DrawingML table cells and text runs in grouped shapes.
            if (el.is(a, L"p")) {
                auto value = runs(el, a, 8192, out.truncated);
                if (!value.empty()) paragraphs.push_back(std::move(value));
                return false;
            }
            return true;
        });
        if (title.empty() && !paragraphs.empty()) {
            title = std::move(paragraphs.front());
            paragraphs.erase(paragraphs.begin());
        }
        const auto index = static_cast<uint32_t>(out.slides.size() + 1);
        out.truncated |= title.size() > 160;
        out.slides.push_back({index, clipText(title, 160)});
        md.add(L"## Slide " + std::to_wstring(index) + (title.empty() ? L"" : L": " + md.text(title, 160)) + L"\n\n");
        for (const auto& para : paragraphs) if (!md.sealed()) md.add(md.text(para, 8192) + L"\n\n");
    }
}

} // namespace

OfficePreview readOfficePreview(const std::wstring& path) {
    OfficePreview out;
    const auto dot = path.rfind(L'.');
    if (dot != path.npos) {
        const auto ext = path.c_str() + dot;
        if (!_wcsicmp(ext, L".docx") || !_wcsicmp(ext, L".doc")) out.kind = OfficeKind::Word;
        else if (!_wcsicmp(ext, L".xlsx") || !_wcsicmp(ext, L".xls")) out.kind = OfficeKind::Excel;
        else if (!_wcsicmp(ext, L".pptx") || !_wcsicmp(ext, L".ppt")) out.kind = OfficeKind::PowerPoint;
    }
    try {
        need(!path.empty() && path.find(L'\0') == path.npos);
        Budget budget;
        Source source(path);
        std::array<uint8_t, 8> magic{};
        source.read(0, magic);
        constexpr std::array<uint8_t, 8> compound{0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};
        if (magic == compound) {
            bool encrypted = false;
            try { encrypted = protectedCompound(source, budget); }
            catch (OfficeError e) { if (e == OfficeError::Timeout) throw; }
            out.noticeCode = encrypted ? L"office-protected" : L"office-legacy";
            return out;
        }
        need(out.kind != OfficeKind::Unknown && u32(magic, 0) == 0x04034b50);
        Zip zip(source, budget);
        Markdown markdown(out);
        if (out.kind == OfficeKind::Word) word(zip, budget, out, markdown);
        else if (out.kind == OfficeKind::Excel) excel(zip, budget, out, markdown);
        else powerpoint(zip, budget, out, markdown);
    } catch (OfficeError e) {
        const auto kind = out.kind;
        out = {};
        out.kind = kind;
        switch (e) {
        case OfficeError::Protected: out.noticeCode = L"office-protected"; break;
        case OfficeError::Limit: out.noticeCode = L"office-limit"; break;
        case OfficeError::Timeout: out.noticeCode = L"timeout"; break;
        default: out.noticeCode = L"invalid-office"; break;
        }
    }
    return out;
}
} // namespace fp
