#include "SmartResidency.h"

#include <cstdio>

using residency::Mode;
using residency::Policy;

namespace {
bool delayedForeground() {
    using residency::Foreground;
    constexpr int other = 1, explorer = 2, superseded = 3;
    int current = other;
    auto read = [&] { return current; };
    auto isExplorer = [=](int window) { return window == explorer; };
    auto classify = [&](int event) { return residency::classifyForeground(event, read, isExplorer); };

    Policy policy;
    policy.select(Mode::Smart);
    // The event arrives first; the single recheck reads Explorer without another event.
    if (classify(explorer) != Foreground::Recheck) return false;
    current = explorer;
    if (!policy.observe(classify(0) == Foreground::Explorer, true, 300) || policy.remaining(300)) return false;
    if (classify(explorer) != Foreground::Explorer) return false;

    // Departure can lead the query too. Start grace when the recheck sees the new window.
    if (classify(other) != Foreground::Recheck) return false;
    current = other;
    if (!policy.observe(classify(0) == Foreground::Explorer, true, 600) || policy.remaining(600) != 5000) return false;
    if (policy.observe(classify(0) == Foreground::Explorer, true, 5600)) return false;

    // A stale Explorer event must not warm another window or request a second retry.
    if (classify(explorer) != Foreground::Recheck) return false;
    current = superseded;
    if (classify(0) != Foreground::Other) return false;

    current = explorer;
    auto switchesDuringCheck = [&](int window) { current = other; return isExplorer(window); };
    return residency::classifyForeground(explorer, read, switchesDuringCheck) == Foreground::Recheck &&
        classify(0) == Foreground::Other;
}

bool foreground() {
    Policy policy;
    policy.select(Mode::Smart);
    if (policy.observe(false, true, 100) || policy.remaining(100)) return false;
    if (!policy.observe(true, true, 101) || policy.remaining(101)) return false;
    if (!policy.observe(true, true, 102) || policy.remaining(102)) return false;

    // Duplicate departure signals and early timer messages cannot extend grace.
    if (!policy.observe(false, true, 200) || policy.remaining(200) != 5000) return false;
    if (!policy.observe(false, true, 1000) || policy.remaining(1000) != 4200) return false;
    if (!policy.observe(false, true, 5199) || policy.remaining(5199) != 1) return false;
    if (policy.observe(false, true, 5200) || policy.remaining(5200)) return false;
    return !policy.observe(false, true, 10000) && !policy.remaining(10000);
}

bool returning() {
    Policy policy;
    policy.select(Mode::Smart);
    if (!policy.observe(true, true, 20) || !policy.observe(false, true, 30)) return false;
    // Rechecking the actual foreground at expiry wins over an obsolete timer.
    if (!policy.observe(true, true, 5030) || policy.remaining(5030)) return false;
    if (!policy.observe(false, true, 7000) || policy.remaining(7000) != 5000) return false;
    if (!policy.observe(false, true, 8000) || policy.remaining(8000) != 4000) return false;
    if (!policy.observe(true, true, 9000) || policy.remaining(9000)) return false;
    return policy.observe(true, true, 16000);
}

bool overrides() {
    Policy policy;
    if (policy.observe(true, true, 10)) return false;
    policy.select(Mode::Instant);
    if (!policy.observe(false, false, 20) || policy.remaining(20)) return false;
    policy.select(Mode::Smart);
    if (policy.observe(false, true, 30)) return false; // No inherited grace from manual Instant.
    if (policy.observe(true, false, 40)) return false; // WinEvent unavailable, fail to low memory.
    if (!policy.observe(true, true, 50) || !policy.observe(false, true, 60)) return false;
    if (policy.observe(false, false, 70) || policy.remaining(70)) return false; // Timer unavailable.
    if (!policy.observe(true, true, 80)) return false;
    policy.select(Mode::LowMemory);
    return !policy.observe(true, true, 90) && !policy.remaining(90);
}
}

int main() {
    if (!delayedForeground() || !foreground() || !returning() || !overrides()) {
        std::fputs("Smart residency policy failed.\n", stderr);
        return 1;
    }
    std::puts("Smart residency foreground race, activation, grace, recovery and manual override tests passed.");
}
