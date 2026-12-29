#pragma once
#include <windows.h>
#include <array>

namespace hotkey {
struct Gesture {
    std::array<bool, 256> held{};
    int captured{};
    bool cancelled{};

    void cancel() { cancelled = true; }
    void releaseCapture() { captured = 0; }

    template <class Capture>
    bool down(int key, Capture capture) {
        if (!held[key] && !captured && capture()) {
            captured = key;
            cancelled = false;
        }
        held[key] = true;
        return captured == key;
    }

    template <class Publish>
    bool up(int key, Publish publish) {
        held[key] = false;
        if (captured != key) return false;
        releaseCapture();
        if (!cancelled) publish();
        return true;
    }
};

struct Delivery {
    enum Action { None, Wake, Start, Restore };
    LONG ticket{};
    unsigned attempts{};

    Action next(LONG sequence, LONG acknowledged, bool workerAlive) {
        if (!sequence || (sequence & 1) || sequence == acknowledged) return None;
        if (sequence != ticket) { ticket = sequence; attempts = 0; }
        if (workerAlive) return Wake;
        // A host can exit before claiming a ticket (including during startup).
        // Give that same ticket a fresh host before replaying the original key.
        return attempts++ < 2 ? Start : Restore;
    }
};
}
