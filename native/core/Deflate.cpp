#include "Deflate.h"

#include <windows.h>
#include <algorithm>
#include <array>
#include <functional>
#include <cstring>
#include <type_traits>
#include <utility>

namespace fp::compression {
namespace {
using Bytes = std::span<const uint8_t>;
void need(bool valid) { if (!valid) throw InflateError::Invalid; }
// Raw RFC 1951. Canonical codes are read most-significant bit first from
// the bitstream; ordinary numeric fields are packed least-significant first.
class Bits {
public:
    explicit Bits(Bytes input) : input_(input) {}
    using Refill = std::function<Bytes()>;
    explicit Bits(Refill refill) : refill_(std::move(refill)) {}
    void ensure() {
        if (pos_ < input_.size()) return;
        need(bool(refill_));
        input_ = refill_();
        pos_ = 0;
        need(!input_.empty());
    }
    uint32_t get(unsigned n) {
        while (held_ < n) {
            ensure();
            value_ |= uint32_t{input_[pos_++]} << held_;
            held_ += 8;
        }
        const auto out = value_ & ((uint32_t{1} << n) - 1);
        value_ >>= n;
        held_ -= n;
        return out;
    }
    // Peek without consuming a byte from a following block or refill. The
    // ordinary decoder handles short tails (including a final partial byte).
    unsigned prefix() const noexcept {
        if (input_.size() - pos_ < 2) return 512;
        const auto next = unsigned{input_[pos_]} | (unsigned{input_[pos_ + 1]} << 8);
        return (value_ | (next << held_)) & 511u;
    }
    void align() { get(held_ % 8); }
    Bytes stored(size_t n) {
        need(!held_);
        ensure();
        n = std::min(n, input_.size() - pos_);
        const auto slice = input_.subspan(pos_, n);
        pos_ += n;
        return slice;
    }
    bool atEnd() const { return pos_ == input_.size() && (!refill_ || refill_().empty()); }
private:
    Refill refill_;
    Bytes input_;
    size_t pos_ = 0;
    uint32_t value_ = 0;
    unsigned held_ = 0;
};

struct Huffman {
    std::array<unsigned, 16> count{};
    std::array<uint16_t, 288> symbols{};
    std::array<uint16_t, 512> fast{};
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
        // Canonical codes are MSB-first; lookup keys are in wire bit order.
        unsigned first = 0, index = 0;
        for (unsigned len = 1; len <= std::min(9u, top); ++len) {
            for (unsigned j = 0; j < count[len]; ++j) {
                unsigned reversed = 0;
                for (unsigned k = 0; k < len; ++k)
                    reversed = (reversed << 1) | (((first + j) >> k) & 1u);
                const auto entry = static_cast<uint16_t>((symbols[index++] << 4) | len);
                for (unsigned key = reversed; key < fast.size(); key += 1u << len) fast[key] = entry;
            }
            first = (first + count[len]) << 1;
        }
    }
    uint16_t read(Bits& bits) const {
        const unsigned key = bits.prefix();
        if (key < fast.size() && fast[key]) {
            const auto entry = fast[key];
            bits.get(entry & 15);
            return static_cast<uint16_t>(entry >> 4);
        }
        unsigned code = 0, first = 0, index = 0;
        for (unsigned len = 1; len <= top; ++len) {
            code = (code << 1) | bits.get(1);
            if (code - first < count[len]) return symbols[index + code - first];
            index += count[len];
            first = (first + count[len]) << 1;
        }
        throw InflateError::Invalid;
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

} // namespace

template<class Output>
void decode(Bits& bits, Output& output, size_t limit, uint64_t deadlineTick, const std::atomic_bool* cancel) {
    const auto time = [&] {
        if ((cancel && cancel->load()) || (deadlineTick && GetTickCount64() >= deadlineTick)) throw InflateError::Timeout;
    };
    constexpr unsigned lengthBase[] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    constexpr unsigned lengthExtra[] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    constexpr unsigned distanceBase[] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,
        2049,3073,4097,6145,8193,12289,16385,24577};
    static const Trees fixed = fixedTrees();
    bool final = false;
    size_t iterations = 0;
    do {
        if ((++iterations & 1023) == 0) time();
        final = bits.get(1) != 0;
        const auto type = bits.get(2);
        if (!type) {
            bits.align();
            const auto size = bits.get(16);
            need((size ^ 0xffff) == bits.get(16));
            if (size > limit - output.size()) throw InflateError::Limit;
            for (size_t left = size; left;) {
                time();
                const auto data = bits.stored(left);
                if constexpr (std::is_same_v<Output, std::vector<uint8_t>>)
                    output.insert(output.end(), data.begin(), data.end());
                else output.append(data);
                left -= data.size();
            }
            continue;
        }
        need(type == 1 || type == 2);
        Trees dynamic;
        if (type == 2) dynamic = dynamicTrees(bits);
        const auto& tree = type == 1 ? fixed : dynamic;
        for (;;) {
            if ((++iterations & 1023) == 0) time();
            const auto symbol = tree.literals.read(bits);
            if (symbol < 256) {
                if (output.size() == limit) throw InflateError::Limit;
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
                need(distance <= output.size());
                if (count > limit - output.size()) throw InflateError::Limit;
                if constexpr (std::is_same_v<Output, std::vector<uint8_t>>) {
                    const size_t end = output.size();
                    output.resize(end + count);
                    auto* dst = output.data() + end;
                    if (distance == 1) std::memset(dst, dst[-1], count);
                    else {
                        // Each copied prefix doubles the available non-overlapping source.
                        unsigned copied = std::min(count, distance);
                        std::memcpy(dst, dst - distance, copied);
                        while (copied < count) {
                            const unsigned n = std::min(copied, count - copied);
                            std::memcpy(dst + copied, dst, n);
                            copied += n;
                        }
                    }
                } else output.copy(distance, count);
            }
        }
    } while (!final);
    need(bits.atEnd());
    time();
}

std::vector<uint8_t> inflateRaw(Bytes compressed, size_t limit, uint64_t deadlineTick, size_t sizeHint,
    const std::atomic_bool* cancel) {
    Bits bits(compressed);
    std::vector<uint8_t> output;
    output.reserve(std::min(limit, sizeHint));
    decode(bits, output, limit, deadlineTick, cancel);
    return output;
}

template<class Consumer>
void inflateStream(Bits::Refill refill, Consumer consume, size_t limit, uint64_t deadline) {
    // RFC 1951 references at most the preceding 32 KiB, including across blocks.
    struct Window {
        Consumer& sink;
        std::array<uint8_t, 32768> data;
        size_t written = 0;
        size_t size() const { return written; }
        void append(Bytes dataBlock) {
            while (!dataBlock.empty()) {
                const auto at = written % data.size();
                const auto n = std::min(data.size() - at, dataBlock.size());
                std::memcpy(data.data() + at, dataBlock.data(), n);
                dataBlock = dataBlock.subspan(n);
                written += n;
                if (!(written % data.size())) sink(Bytes(data));
            }
        }
        void copy(unsigned distance, unsigned count) {
            if (distance == 1) {
                const auto byte = data[(written - 1) % data.size()];
                while (count) {
                    const auto at = written % data.size();
                    const auto n = std::min<size_t>(count, data.size() - at);
                    std::memset(data.data() + at, byte, n);
                    written += n;
                    count -= static_cast<unsigned>(n);
                    if (!(written % data.size())) sink(Bytes(data));
                }
                return;
            }
            while (count) {
                const size_t src = (written - distance) % data.size(), dst = written % data.size();
                const size_t n = std::min<size_t>({count, distance, data.size() - std::max(src, dst)});
                // Ring offsets can alias even when the logical ranges do not.
                std::memmove(data.data() + dst, data.data() + src, n);
                written += n;
                count -= static_cast<unsigned>(n);
                if (!(written % data.size())) sink(Bytes(data));
            }
        }
        void push_back(uint8_t b) {
            data[written++ % data.size()] = b;
            if (!(written % data.size())) sink(Bytes(data));
        }
    } window{consume, {}};
    Bits bits(std::move(refill));
    decode(bits, window, limit, deadline, nullptr);
    consume(Bytes(window.data).first(window.size() % window.data.size()));
}

} // namespace fp::compression
