#pragma once

#include <cstdint>

namespace residency {
enum class Mode { Instant, LowMemory, Smart };
constexpr unsigned cooldownMs = 5000;
constexpr unsigned recheckIntervalMs = 20, recheckLimitMs = 1000;

enum class Foreground { Other, Explorer, Recheck };

// One pending event at a time. Duplicate notifications cannot extend the bound;
// a newer window supersedes the old event immediately.
template <typename Window> class ForegroundRetry {
    Window target{};
    std::uint64_t deadline{};
public:
    void begin(Window window, std::uint64_t now) {
        if (!window) { cancel(); return; }
        if (target != window || !deadline) { target = window; deadline = now + recheckLimitMs; }
    }
    void cancel() { target = Window{}; deadline = 0; }
    Window pending() const { return target; }
    bool retry(std::uint64_t now) const { return target && now < deadline; }
};

template <typename Window, typename ReadForeground, typename IsExplorer, typename IsPendingExplorer>
Foreground classifyForeground(Window eventWindow, ReadForeground readForeground, IsExplorer isExplorer, IsPendingExplorer isPendingExplorer) {
    const auto window = readForeground();
    // A foreground event can arrive before the new window is visible to the query.
    if (eventWindow && window != eventWindow) return Foreground::Recheck;
    const bool explorer = isExplorer(window);
    if ((eventWindow || explorer) && window != readForeground())
        return eventWindow ? Foreground::Recheck : Foreground::Other;
    if (!explorer && eventWindow && isPendingExplorer(window)) return Foreground::Recheck;
    return explorer ? Foreground::Explorer : Foreground::Other;
}

template <typename Window, typename ReadForeground, typename IsExplorer>
Foreground classifyForeground(Window eventWindow, ReadForeground readForeground, IsExplorer isExplorer) {
    return classifyForeground(eventWindow, readForeground, isExplorer, [](Window) { return false; });
}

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
