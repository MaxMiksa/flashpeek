#include "SmartResidency.h"

#include <cstdio>

using residency::Mode;
using residency::Policy;

namespace {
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
    if (!foreground() || !returning() || !overrides()) {
        std::fputs("Smart residency policy failed.\n", stderr);
        return 1;
    }
    std::puts("Smart residency activation, grace, recovery and manual override tests passed.");
}
