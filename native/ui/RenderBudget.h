#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <windows.h>

namespace fp::ui {
inline constexpr size_t measureRows = 32;
inline size_t sampleRow(size_t sample, size_t count) noexcept {
    // Always measure the first viewport, then spread remaining samples over the tail.
    return count <= measureRows || sample < 16 ? sample : 16 + (sample - 16) * (count - 17) / 15;
}

inline std::pair<size_t, size_t> bandLines(float viewportTop, float viewportBottom, float scroll,
        float lineHeight, float bandTop, float bandBottom, size_t count) noexcept {
    const float top = std::max(viewportTop, bandTop), bottom = std::min(viewportBottom, bandBottom);
    if (bottom <= top || lineHeight <= 0) return {};
    const auto first = static_cast<size_t>((top - viewportTop + scroll) / lineHeight);
    const auto end = static_cast<size_t>(std::ceil((bottom - viewportTop + scroll) / lineHeight));
    return {std::min(first, count), std::min(end, count)};
}

template<class Buffer>
bool ensureFrameBuffer(Buffer& buffer, size_t& capacity, size_t size) {
    if (capacity >= size) return true;
    buffer.reset();
    buffer.reset(static_cast<typename Buffer::pointer>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));
    capacity = buffer ? size : 0;
    return !!buffer;
}

inline UINT reuseDelay(size_t bytes, UINT normal) noexcept {
    return bytes >= 8 * 1024 * 1024 ? 180 : bytes >= 2 * 1024 * 1024 ? 500 :
        bytes >= 512 * 1024 ? 1000 : normal;
}
} // namespace fp::ui
