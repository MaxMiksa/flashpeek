#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <atomic>
#include <vector>

namespace fp::compression {
enum class InflateError { Invalid, Limit, Timeout };
// One raw RFC 1951 stream; limit is a hard output bound, not an expected size.
std::vector<uint8_t> inflateRaw(std::span<const uint8_t> compressed, size_t limit, uint64_t deadlineTick = 0,
    size_t sizeHint = 64 * 1024, const std::atomic_bool* cancel = nullptr);
} // namespace fp::compression
