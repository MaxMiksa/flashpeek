#pragma once

#include <cstdint>

namespace residency {
enum class Mode { Instant, LowMemory, Smart };
constexpr unsigned cooldownMs = 5000;

// Deliberately based on the foreground window, not every open Explorer window.
// The tray supplies a monotonic clock and only schedules a timer during cooldown.
class Policy {
    Mode setting = Mode::LowMemory;
    bool warm{};
    std::uint64_t deadline{};

public:
    Mode mode() const { return setting; }

    void select(Mode next) {
        if (setting == next) return;
        setting = next;
        // A manual warm setting does not carry a grace period into Smart mode.
        warm = false;
        deadline = 0;
    }

    bool observe(bool explorerForeground, bool canWatch, std::uint64_t now) {
        if (setting != Mode::Smart || !canWatch) {
            deadline = 0;
            return warm = setting == Mode::Instant;
        }
        if (explorerForeground) {
            deadline = 0;
            return warm = true;
        }
        if (warm) {
            if (!deadline) deadline = now + cooldownMs;
            else if (now >= deadline) {
                deadline = 0;
                warm = false;
            }
        }
        return warm;
    }

    unsigned remaining(std::uint64_t now) const {
        return deadline > now ? static_cast<unsigned>(deadline - now) : 0;
    }
};
}
