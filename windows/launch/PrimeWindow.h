#pragma once

#include <windows.h>
#include <cstdint>
#include <string>

// The caller must verify the runner's executable and HWND ownership before
// invoking this helper. A failed operation must never fall through to delivery.
namespace prime_window {
inline constexpr wchar_t ownerName[] = L"FlashPeek.PrimeOwner";
inline constexpr wchar_t styleName[] = L"FlashPeek.PrimeOrigExStyle";
inline constexpr wchar_t claimedName[] = L"FlashPeek.PrimeClaimed";
inline constexpr DWORD temporaryStyles = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;

class Lock {
    HANDLE handle{};
    bool acquired{};
public:
    explicit Lock(DWORD pid) {
        if (!pid) return;
        const auto name = L"Local\\FlashPeek.PrimeWindow." + std::to_wstring(pid);
        handle = CreateMutexW(nullptr, FALSE, name.c_str());
        if (!handle) return;
        const auto result = WaitForSingleObject(handle, 2000);
        acquired = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    }
    ~Lock() { if (acquired) ReleaseMutex(handle); if (handle) CloseHandle(handle); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    explicit operator bool() const { return acquired; }
};

inline bool owns(HWND window, DWORD pid) {
    DWORD actual = 0;
    return window && pid && GetWindowThreadProcessId(window, &actual) && actual == pid;
}

// Store style+1 so that an original zero style remains distinguishable from
// a missing property. Both packaged processes are x64.
static_assert(sizeof(uintptr_t) > sizeof(DWORD), "The shared style encoding requires x64");
inline HANDLE encode(DWORD style) { return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(style) + 1); }
inline DWORD decode(HANDLE value) { return static_cast<DWORD>(reinterpret_cast<uintptr_t>(value) - 1); }

inline bool setStyle(HWND window, DWORD style) {
    SetLastError(ERROR_SUCCESS);
    return SetWindowLongPtrW(window, GWL_EXSTYLE, static_cast<LONG_PTR>(style)) != 0 || GetLastError() == ERROR_SUCCESS;
}

// Must be called while holding Lock. Hide before removing alpha so the
// unrequested priming shell cannot flash during handoff or rollback.
inline bool restore(HWND window) {
    const auto saved = GetPropW(window, styleName);
    if (!saved) return true;
    const auto encoded = reinterpret_cast<uintptr_t>(saved);
    if (encoded > static_cast<uintptr_t>(UINT32_MAX) + 1) return false;
    ShowWindow(window, SW_HIDE);
    if (IsWindowVisible(window) || !setStyle(window, decode(saved)) ||
        !SetWindowPos(window, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED)) return false;
    RemovePropW(window, styleName);
    return true;
}

inline bool claim(HWND window, DWORD pid) {
    Lock lock(pid);
    if (!lock || !owns(window, pid) || !SetPropW(window, claimedName, ULongToHandle(1))) return false;
    // Keep the owner until restoration succeeds. On failure, retained state
    // allows a later request to retry instead of exposing a transparent window.
    if (!restore(window)) return false;
    RemovePropW(window, ownerName);
    return true;
}

inline bool begin(HWND window, DWORD pid, DWORD owner) {
    Lock lock(pid);
    if (!lock || !owns(window, pid) || !owner || IsWindowVisible(window) ||
        GetPropW(window, claimedName) || GetPropW(window, ownerName) || GetPropW(window, styleName)) return false;
    SetLastError(ERROR_SUCCESS);
    const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (!style && GetLastError() != ERROR_SUCCESS) return false;
    if (!SetPropW(window, styleName, encode(static_cast<DWORD>(style)))) return false;
    if (!SetPropW(window, ownerName, ULongToHandle(owner)) ||
        !setStyle(window, static_cast<DWORD>(style) | temporaryStyles) ||
        !SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA)) {
        if (restore(window)) RemovePropW(window, ownerName);
        return false;
    }
    ShowWindow(window, SW_SHOWNOACTIVATE);
    if (IsWindowVisible(window)) return true;
    if (restore(window)) RemovePropW(window, ownerName);
    return false;
}

inline bool finish(HWND window, DWORD pid, DWORD owner) {
    Lock lock(pid);
    if (!lock || !owns(window, pid)) return false;
    if (GetPropW(window, claimedName) || GetPropW(window, ownerName) != ULongToHandle(owner)) return true;
    if (!restore(window)) return false;
    RemovePropW(window, ownerName);
    return true;
}
}
