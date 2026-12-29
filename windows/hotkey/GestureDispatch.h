#pragma once
#include <windows.h>

namespace hotkey {
struct Gesture {
    bool spaceHeld{}, escapeHeld{};
    int captured{};

    template <class Capture>
    bool down(int key, Capture capture) {
        auto& held = key == VK_SPACE ? spaceHeld : escapeHeld;
        if (!held && !captured && capture()) captured = key;
        held = true;
        return captured == key;
    }

    template <class Publish>
    bool up(int key, Publish publish) {
        (key == VK_SPACE ? spaceHeld : escapeHeld) = false;
        if (captured != key) return false;
        captured = 0;
        publish();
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
