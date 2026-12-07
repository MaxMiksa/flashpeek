#pragma once

#include <windows.h>

// Only policy helpers take this lease. Ordinary requests must never wait for
// a prewarm, and each helper samples the tray state only after acquiring it.
class PolicySyncLease {
    HANDLE mutex{};
public:
    bool acquired{};
    explicit PolicySyncLease(bool sync, const wchar_t* name = L"Local\\FlashPeek.ResidencySync", DWORD timeout = 15000) {
        if (!sync) { acquired = true; return; }
        mutex = CreateMutexW(nullptr, FALSE, name);
        if (!mutex) return;
        const auto result = WaitForSingleObject(mutex, timeout);
        acquired = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    }
    ~PolicySyncLease() {
        if (mutex) { if (acquired) ReleaseMutex(mutex); CloseHandle(mutex); }
    }
    PolicySyncLease(const PolicySyncLease&) = delete;
    PolicySyncLease& operator=(const PolicySyncLease&) = delete;
};
