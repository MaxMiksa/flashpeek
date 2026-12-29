#pragma once
#include "../core/PreviewModel.h"
#include <atomic>
#include <algorithm>

namespace fp::ui {
inline bool documentFrameFits(LONG width, LONG height) noexcept {
    return width > 0 && height > 0 && static_cast<uint64_t>(width) * height <= 4u * 1024 * 1024;
}

// Only the UI thread issues/retires tickets. Workers own their token, never a window pointer.
class DocumentRequests {
public:
    struct Ticket {
        uint64_t id;
        std::shared_ptr<std::atomic_bool> cancelled;
    };
    void cancel() noexcept {
        if (active_) active_->store(true);
        active_.reset();
        ++serial_;
    }
    Ticket begin(std::shared_ptr<std::atomic_bool> started = {}) {
        cancel();
        active_ = started ? std::move(started) : std::make_shared<std::atomic_bool>(false);
        return {serial_, active_};
    }
    bool current(const Ticket& t) const noexcept {
        return t.id == serial_ && t.cancelled == active_ && !t.cancelled->load();
    }
    bool pending() const noexcept { return !!active_; }
private:
    uint64_t serial_ = 0;
    std::shared_ptr<std::atomic_bool> active_;
};

// Cache only literal Word blocks. Never keep layout, font handles or source buffers.
struct WordCache {
    FileIdentity identity{};
    std::wstring path, sample;
    MarkdownDocument model;
    static bool fits(const MarkdownDocument& doc) noexcept {
        if (doc.truncated || doc.blocks.empty()) return false;
        // Include spare capacities and a conservative per-allocation allowance.
        size_t cost = doc.blocks.capacity() * sizeof(MarkdownBlock) +
                      doc.outline.capacity() * sizeof(MarkdownHeading);
        const auto string = [&](const std::wstring& s) { cost += 32 + (s.capacity() + 1) * sizeof(wchar_t); };
        const auto cells = [&](const auto& row) {
            cost += 32 + row.capacity() * sizeof(std::wstring);
            for (const auto& s : row) string(s);
        };
        for (const auto& b : doc.blocks) {
            string(b.text);
            cells(b.tableHeaders);
            cost += 32 + b.tableRows.capacity() * sizeof(std::vector<std::wstring>);
            for (const auto& row : b.tableRows) cells(row);
        }
        for (const auto& h : doc.outline) string(h.text);
        // Reserve space below 512 KiB for the longest Win32 path and size prefix.
        return cost <= 432 * 1024;
    }
    bool matches(const PreviewDocument& d) const noexcept {
        const auto& b = d.identity;
        return identity.valid && b.valid && !d.truncated && path == d.sourcePath &&
            identity.size == b.size && identity.lastWriteTime == b.lastWriteTime &&
            identity.volumeSerial == b.volumeSerial && identity.fileIndex == b.fileIndex;
    }
};
} // namespace fp::ui
