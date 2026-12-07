#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cwchar>
#include <memory>
#include <string>
#include "../PreviewIcon.h"
#include "../ShellIconTheme.h"
#include "GestureDispatch.h"
#include "ClipboardPreview.h"
#include "Preferences.h"
#include "ShortcutDialog.h"
#include "TrayMenu.h"
#include "UpdateState.h"

namespace {
#ifdef PREVIEW_TEST_LISTENER
constexpr wchar_t instance[] = L"Local\\FlashPeek.Hotkey.Test";
constexpr wchar_t stopName[] = L"Local\\FlashPeek.Hotkey.Test.Stop";
constexpr wchar_t trayClass[] = L"FlashPeek.Hotkey.Tray.Test";
#else
constexpr wchar_t instance[] = L"Local\\FlashPeek.Hotkey";
constexpr wchar_t stopName[] = L"Local\\FlashPeek.Hotkey.Stop";
constexpr wchar_t trayClass[] = L"FlashPeek.Hotkey.Tray";
#endif
constexpr wchar_t runKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t runName[] = L"FlashPeekHotkey";
constexpr UINT trayCallback = WM_APP + 1, duplicateNotice = WM_APP + 2, iconAppearanceChanged = WM_APP + 3;
constexpr UINT residencyForegroundChanged = WM_APP + 4;
constexpr UINT clipboardFinished = WM_APP + 5;
constexpr int clipboardHotkeyId = 2;

struct Handle {
    HANDLE value{};
    explicit Handle(HANDLE value = nullptr) : value(value) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void reset(HANDLE next = nullptr) { if (value) CloseHandle(value); value = next; }
};

// Only opaque Win32 handles and one latest gesture cross the inherited mapping.
// Keep this ABI in sync with PreviewRequestHost.cs. Odd sequence = being written.
struct Shared {
    LONG sequence, acknowledged;
    HWND volatile root, view, focus;
    volatile LONG key, scan;
    PVOID volatile dismissView;
    LONG resident, watchFocus;
};
static_assert(sizeof(Shared) == 56 && FIELD_OFFSET(Shared, dismissView) == 40);
struct View { HWND root, view, focus; };
Shared* state;
HANDLE dispatch, hostWake;
// WinEvent delivers on the hook's message thread, which also owns the tray.
HWND residencyWindow, residencyEventWindow;
bool residencyCheckPosted;
hotkey::Gesture gesture;
int capturedScan;
unsigned capturedModifiers;
View captured;
preferences::ShortcutConfig shortcutConfig{hotkey::DefaultShortcut, false};
bool shortcutConflict, ctrlSelecting;

unsigned modifiers() {
    return (GetAsyncKeyState(VK_CONTROL) < 0 ? hotkey::Ctrl : 0u) |
        (GetAsyncKeyState(VK_SHIFT) < 0 ? hotkey::Shift : 0u) |
        (GetAsyncKeyState(VK_MENU) < 0 ? hotkey::Alt : 0u) |
        (GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0 ? hotkey::Win : 0u);
}

unsigned modifierKey(int key) {
    switch (key) {
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return hotkey::Ctrl;
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return hotkey::Shift;
    case VK_MENU: case VK_LMENU: case VK_RMENU: return hotkey::Alt;
    case VK_LWIN: case VK_RWIN: return hotkey::Win;
    default: return 0;
    }
}

bool occupied(hotkey::Shortcut chord) {
    // Probe only during configuration. Keeping a registered global hotkey
    // would eat the shortcut even in editors, where the hook must pass it on.
    constexpr int probeId = 1;
    const UINT flags = (chord.modifiers & hotkey::Ctrl ? MOD_CONTROL : 0) |
        (chord.modifiers & hotkey::Shift ? MOD_SHIFT : 0) |
        (chord.modifiers & hotkey::Alt ? MOD_ALT : 0);
    if (!RegisterHotKey(nullptr, probeId, flags, chord.key)) return true;
    return !UnregisterHotKey(nullptr, probeId);
}

bool named(HWND window, const wchar_t* expected) {
    wchar_t name[64];
    return GetClassNameW(window, name, ARRAYSIZE(name)) && wcscmp(name, expected) == 0;
}

bool isExplorerWindow(HWND window) {
    // Desktop shell views and standard Open/Save dialogs are intentionally not triggers.
    if (!window || GetAncestor(window, GA_ROOT) != window || !IsWindowVisible(window) || IsIconic(window) ||
        !IsWindowEnabled(window) ||
        !(named(window, L"CabinetWClass") || named(window, L"ExploreWClass"))) return false;
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(window, &pid) || !pid) return false;
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    wchar_t image[MAX_PATH], system[MAX_PATH];
    DWORD imageLength = ARRAYSIZE(image);
    const auto systemLength = GetSystemWindowsDirectoryW(system, ARRAYSIZE(system));
    if (!process.value || !QueryFullProcessImageNameW(process.value, 0, image, &imageLength) ||
        !systemLength || systemLength >= ARRAYSIZE(system)) return false;
    std::wstring explorer(system, systemLength);
    if (explorer.back() != L'\\') explorer += L'\\';
    explorer += L"explorer.exe";
    return CompareStringOrdinal(image, static_cast<int>(imageLength), explorer.c_str(),
        static_cast<int>(explorer.size()), TRUE) == CSTR_EQUAL && !IsIconic(window);
}

bool pendingExplorerWindow(HWND window) {
    // Explorer can become foreground before its top-level window is made visible.
    // Never treat this as trusted Explorer: retry the complete validation instead.
    return window && GetAncestor(window, GA_ROOT) == window && !IsWindowVisible(window) &&
        !IsIconic(window) && IsWindowEnabled(window) &&
        (named(window, L"CabinetWClass") || named(window, L"ExploreWClass"));
}

bool capture(View& out) {
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    if (!GetGUIThreadInfo(0, &info) || !info.hwndFocus || info.hwndCapture || info.hwndCaret || (info.flags & 0x1e))
        return false;
    const HWND root = GetAncestor(info.hwndFocus, GA_ROOT);
    if (root != GetForegroundWindow() || !(named(root, L"Progman") || named(root, L"WorkerW") ||
        named(root, L"CabinetWClass") || named(root, L"ExploreWClass"))) return false;
    if (!(named(info.hwndFocus, L"DirectUIHWND") || named(info.hwndFocus, L"SysListView32") ||
        named(info.hwndFocus, L"SHELLDLL_DefView"))) return false;
    for (HWND parent = info.hwndFocus; parent && parent != root; parent = GetParent(parent)) {
        if (!named(parent, L"SHELLDLL_DefView")) continue;
        out = {root, parent, info.hwndFocus};
        return true;
    }
    return false;
}

bool focused(View view) {
    View now{};
    return capture(now) && now.root == view.root && now.view == view.view && now.focus == view.focus;
}

void CALLBACK focusChanged(HWINEVENTHOOK, DWORD event, HWND window, LONG, LONG, DWORD, DWORD) {
    if (InterlockedCompareExchange(&state->watchFocus, 0, 0)) SetEvent(hostWake);
    if (event == EVENT_SYSTEM_FOREGROUND && residencyWindow) {
        residencyEventWindow = window;
        if (!residencyCheckPosted)
            residencyCheckPosted = !!PostMessageW(residencyWindow, residencyForegroundChanged, 0, 0);
    }
}

LRESULT CALLBACK keyboard(int code, WPARAM kind, LPARAM data) {
    if (code == HC_ACTION) {
        const auto& input = *reinterpret_cast<KBDLLHOOKSTRUCT*>(data);
        const int key = static_cast<int>(input.vkCode);
        const bool down = kind == WM_KEYDOWN || kind == WM_SYSKEYDOWN;
        if (!(input.flags & LLKHF_INJECTED)) {
            const unsigned modifier = modifierKey(key);
            // Preserve Explorer's Ctrl+Arrow, then Space method of growing a
            // selection within the same Ctrl hold, even if Ctrl+Space is set.
            if (!down && modifier == hotkey::Ctrl) ctrlSelecting = false;
            if (down && key >= VK_LEFT && key <= VK_DOWN && GetAsyncKeyState(VK_CONTROL) < 0)
                ctrlSelecting = true;
            if (down && gesture.captured && key != gesture.captured &&
                !(modifier & capturedModifiers)) gesture.cancel();
            if (!hotkey::triggerKey(key) && key != VK_ESCAPE) return CallNextHookEx(nullptr, code, kind, data);
            const auto currentModifiers = [&] { return modifiers() | (input.flags & LLKHF_ALTDOWN ? hotkey::Alt : 0u); };
            // Never swallow repeats or a release in a different control.
            if (gesture.captured == key && !focused(captured)) gesture.releaseCapture();
            if (down) {
                if (gesture.down(key, [&] {
                    if (!shortcutConfig.enabled || shortcutConflict) return false;
                    const auto chord = shortcutConfig.shortcut;
                    if (key != VK_ESCAPE && key != chord.key) return false;
                    const unsigned current = currentModifiers();
                    if (key == VK_ESCAPE ? current != 0 : current != chord.modifiers) return false;
                    if (key == VK_SPACE && current == hotkey::Ctrl && ctrlSelecting) return false;
                    if (!capture(captured) || (key == VK_ESCAPE &&
                        captured.view != InterlockedCompareExchangePointer(&state->dismissView, nullptr, nullptr))) return false;
                    capturedModifiers = current;
                    capturedScan = key == VK_ESCAPE || chord == hotkey::DefaultShortcut ?
                        static_cast<int>(input.scanCode) : hotkey::NoReplay;
                    return true;
                })) return 1;
            } else if (kind == WM_KEYUP || kind == WM_SYSKEYUP) {
                if (gesture.up(key, [&] {
                    if (currentModifiers() & ~capturedModifiers) return;
                    // Commit before waking the broker. A cold host starts for a
                    // complete release, never for a speculative key-down.
                    // The wire key is the action (preview/dismiss), not the chord.
                    InterlockedIncrement(&state->sequence);
                    state->root = captured.root; state->view = captured.view; state->focus = captured.focus;
                    state->key = key == VK_ESCAPE ? VK_ESCAPE : VK_SPACE;
                    state->scan = capturedScan;
                    InterlockedIncrement(&state->sequence);
                    SetEvent(dispatch);
                })) return 1;
            }
        }
    }
    return CallNextHookEx(nullptr, code, kind, data);
}

std::wstring modulePath() {
    wchar_t shortPath[MAX_PATH];
    const DWORD count = GetModuleFileNameW(nullptr, shortPath, ARRAYSIZE(shortPath));
    if (!count) return {};
    if (count < ARRAYSIZE(shortPath)) return std::wstring(shortPath, count);
    std::wstring path(32768, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    return path;
}

bool exists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

LONG setAutostart(const std::wstring& exe, bool enable) {
    if (!enable) {
        const LONG result = RegDeleteKeyValueW(HKEY_CURRENT_USER, runKey, runName);
        return result == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : result;
    }
    const auto command = L"\"" + exe + L"\"";
    return RegSetKeyValueW(HKEY_CURRENT_USER, runKey, runName, REG_SZ, command.c_str(),
        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
}

bool autostart(const std::wstring& exe) {
    const auto command = L"\"" + exe + L"\"";
    std::wstring stored(command.size() + 1, L'\0');
    DWORD size = static_cast<DWORD>(stored.size() * sizeof(wchar_t));
    return RegGetValueW(HKEY_CURRENT_USER, runKey, runName, RRF_RT_REG_SZ, nullptr, stored.data(), &size) == ERROR_SUCCESS &&
        size == (command.size() + 1) * sizeof(wchar_t) && !_wcsicmp(stored.c_str(), command.c_str());
}

struct Tray {
    enum class Action { None, Background, Check, Update };
    enum : UINT { ToggleStartup = 1, ToggleFont, SetInstant, CheckUpdate, Exit, UpdateTimer, IconRetry,
        SetLowMemory, SetSmart, ResidencyCooldown, ForegroundRecheck, EditShortcut, ToggleShortcut, ResetShortcut,
        PreviewClipboard };
    using Mode = residency::Mode;
    const std::wstring& exe;
    const std::wstring& folder;
    const HANDLE stop;
    const bool watchesForeground;
    const bool chinese = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
    const std::wstring updater = folder + L"FlashPeekUpdater.exe";
    std::wstring statePath, preferencesPath, pending, lastShown;
    HWND window{};
    residency::Policy residencyPolicy;
    residency::ForegroundRetry<HWND> foregroundRetry;
    bool cooldownTimer{}, foregroundRecheckTimer{};
    HICON icon{};
    UINT taskbarCreated{}, iconDpi{};
    shell_icon::Theme iconTheme = shell_icon::Theme::Dark;
    DWORD rightButtonTime{};
    bool added{}, version4{}, installed{}, sawRightButton{};
    bool clipboardRegistered{}, clipboardPending{};
    tray_menu::Popup* activeMenu{};
    hotkey::ShortcutDialog* activeShortcutDialog{};
    Action action = Action::None;
    Handle child;

    Tray(const std::wstring& exe, const std::wstring& folder, HANDLE stop, bool watchesForeground) :
        exe(exe), folder(folder), stop(stop), watchesForeground(watchesForeground) {}
    ~Tray() {
        if (clipboardRegistered) UnregisterHotKey(window, clipboardHotkeyId);
        if (added) { auto info = iconData(); Shell_NotifyIconW(NIM_DELETE, &info); }
        if (window) DestroyWindow(window);
        if (icon) DestroyIcon(icon);
    }

    const wchar_t* label(const wchar_t* zh, const wchar_t* en) const { return chinese ? zh : en; }

    NOTIFYICONDATAW iconData() const {
        NOTIFYICONDATAW d{};
        d.cbSize = sizeof(d);
        d.hWnd = window;
        d.uID = 1;
        return d;
    }

    std::wstring shortcutStatus() const {
        const auto key = hotkey::formatShortcut(shortcutConfig.shortcut);
        auto display = std::wstring(key.begin(), key.end());
        if (shortcutConflict) return display + label(L"（快捷键已被占用）", L" (shortcut in use)");
        if (!shortcutConfig.enabled) return display + label(L"（预览快捷键已暂停）", L" (preview shortcut paused)");
        return label(L"预览快捷键：", L"Preview shortcut: ") + display;
    }

    std::wstring tip() const {
        if (action == Action::Update) return label(L"FlashPeek · 正在更新", L"FlashPeek · Updating");
        if (action == Action::Check) return label(L"FlashPeek · 正在检查更新", L"FlashPeek · Checking for updates");
        if (!pending.empty()) return label(L"FlashPeek · 有新版本可更新", L"FlashPeek · Update available");
        return L"FlashPeek · " + shortcutStatus();
    }

    bool iconRect(RECT& rect) const {
        NOTIFYICONIDENTIFIER id{sizeof(id), window, 1, {}};
        return added && SUCCEEDED(Shell_NotifyIconGetRect(&id, &rect));
    }

    void syncIcon(bool initialize = false) {
        RECT bounds{};
        const auto monitor = iconRect(bounds) ? MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST) :
            MonitorFromWindow(FindWindowW(L"Shell_TrayWnd", nullptr), MONITOR_DEFAULTTOPRIMARY);
        if (monitor != MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)) {
            MONITORINFO info{sizeof(info)};
            if (GetMonitorInfoW(monitor, &info)) SetWindowPos(window, nullptr, info.rcMonitor.left, info.rcMonitor.top,
                0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        const UINT dpi = tray_menu::windowDpi(window);
        const auto theme = shell_icon::systemTheme();
        const bool needsSync = initialize || !icon || theme != iconTheme;
        const auto status = needsSync ? shell_icon::synchronize(folder, theme) : shell_icon::Sync::Unchanged;
        if (icon && dpi == iconDpi && !initialize && (!needsSync || status == shell_icon::Sync::Unavailable)) return;
        static const auto metrics = tray_menu::entryPoint<decltype(&GetSystemMetricsForDpi)>(
            GetModuleHandleW(L"user32.dll"), "GetSystemMetricsForDpi");
        const int width = metrics ? metrics(SM_CXSMICON, dpi) : GetSystemMetrics(SM_CXSMICON);
        const int height = metrics ? metrics(SM_CYSMICON, dpi) : GetSystemMetrics(SM_CYSMICON);
        const auto active = folder + shell_icon::activeName;
        auto next = static_cast<HICON>(LoadImageW(nullptr, active.c_str(), IMAGE_ICON, width, height, LR_LOADFROMFILE));
        if (!next) next = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON),
            IMAGE_ICON, width, height, 0));
        if (!next) next = CopyIcon(LoadIcon(nullptr, IDI_APPLICATION));
        if (!next) return;
        if (added) {
            auto info = iconData();
            info.uFlags = NIF_ICON;
            info.hIcon = next;
            if (!Shell_NotifyIconW(NIM_MODIFY, &info)) { DestroyIcon(next); return; }
        }
        if (icon) DestroyIcon(icon);
        icon = next;
        iconDpi = dpi;
        if (status != shell_icon::Sync::Unavailable) iconTheme = theme;
    }

    void addIcon() {
        syncIcon(true);
        auto info = iconData();
        info.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
        info.hIcon = icon;
        info.uCallbackMessage = trayCallback;
        wcscpy_s(info.szTip, tip().c_str());
        added = !!Shell_NotifyIconW(NIM_ADD, &info);
        if (added) {
            info.uVersion = NOTIFYICON_VERSION_4;
            version4 = !!Shell_NotifyIconW(NIM_SETVERSION, &info);
            KillTimer(window, IconRetry);
            syncIcon();
        } else SetTimer(window, IconRetry, 5000, nullptr);
    }

    void updateTip() const {
        if (!added) return;
        auto info = iconData();
        info.uFlags = NIF_TIP | NIF_SHOWTIP;
        wcscpy_s(info.szTip, tip().c_str());
        Shell_NotifyIconW(NIM_MODIFY, &info);
    }

    bool balloon(const wchar_t* message, bool quiet = false) const {
        if (!added) return false;
        auto info = iconData();
        info.uFlags = NIF_INFO | NIF_REALTIME;
        info.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND | (quiet ? NIIF_RESPECT_QUIET_TIME : 0);
        wcscpy_s(info.szInfoTitle, L"FlashPeek");
        wcsncpy_s(info.szInfo, message, _TRUNCATE);
        return !!Shell_NotifyIconW(NIM_MODIFY, &info);
    }

    void refresh() {
        update_state::Installation installation;
        installed = exists(updater) && installation.load(folder);
        auto current = installed ? installation.pending(statePath) : std::wstring();
        if (current != pending) { pending = std::move(current); updateTip(); }
    }

    void announce() {
        if (!added || pending.empty() || pending == lastShown) return;
        constexpr auto key = L"Software\\dev.flashpeek.windows\\UpdateNotifications";
        DWORD notified = 0, size = sizeof(notified);
        if (RegGetValueW(HKEY_CURRENT_USER, key, pending.c_str(), RRF_RT_REG_DWORD, nullptr, &notified, &size) == ERROR_SUCCESS && notified) {
            lastShown = pending;
            return;
        }
        const auto message = label(L"有新版本可更新：", L"An update is available: ") + pending;
        if (balloon(message.c_str(), true)) {
            notified = 1;
            RegSetKeyValueW(HKEY_CURRENT_USER, key, pending.c_str(), REG_DWORD, &notified, sizeof(notified));
            lastShown = pending;
        }
    }

    void start(Action next) {
        if (!installed || child.value) return;
        const auto args = next == Action::Background ? L" --check-background" : next == Action::Check ? L" --check" : L" --update";
        auto command = L"\"" + updater + L"\"" + args;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (CreateProcessW(updater.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, folder.c_str(), &startup, &process)) {
            CloseHandle(process.hThread);
            child.reset(process.hProcess);
            action = next;
            if (next != Action::Background) updateTip();
        } else if (next != Action::Background) {
            balloon(label(L"无法启动更新器。", L"Could not start the updater."));
        }
    }

    void finished() {
        DWORD result = 1;
        GetExitCodeProcess(child.value, &result);
        child.reset();
        const auto previous = action;
        action = Action::None;
        refresh();
        if (previous != Action::Background) updateTip();
        if (previous == Action::Background) announce();
        if (previous == Action::Check) {
            if (result != 0) balloon(label(L"无法检查更新，请稍后重试。", L"Could not check for updates. Try again later."));
            else if (pending.empty()) balloon(label(L"FlashPeek 已是最新版本。", L"FlashPeek is up to date."));
            else announce();
        } else if (previous == Action::Update && result != 0) {
            balloon(label(L"未能启动安装，请关闭预览窗口或检查网络后重试。", L"Could not start the installation. Close any preview window or check your connection and try again."));
        }
    }

    void syncResident(bool enabled) {
        if ((InterlockedCompareExchange(&state->resident, 0, 0) != 0) == enabled) return;
        // Publish before waking the host: the launcher consults this property.
        if (enabled) {
            if (!SetPropW(window, L"FlashPeek.InstantResident", ULongToHandle(GetCurrentProcessId()))) return;
        } else RemovePropW(window, L"FlashPeek.InstantResident");
        InterlockedExchange(&state->resident, enabled);
        SetEvent(dispatch);
        SetEvent(hostWake);
        const auto launcher = folder + L"FlashPeek.exe";
        auto command = L"\"" + launcher + L"\" --internal-resident";
        STARTUPINFOW startup{sizeof(STARTUPINFOW)};
        PROCESS_INFORMATION helper{};
        if (CreateProcessW(launcher.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, folder.c_str(), &startup, &helper)) {
            CloseHandle(helper.hThread);
            CloseHandle(helper.hProcess);
        }
    }

    void cancelCooldown() {
        if (cooldownTimer) KillTimer(window, ResidencyCooldown);
        cooldownTimer = false;
    }

    void cancelForegroundRecheck() {
        if (foregroundRecheckTimer) KillTimer(window, ForegroundRecheck);
        foregroundRecheckTimer = false;
        foregroundRetry.cancel();
    }

    void updateResidency(HWND eventWindow = nullptr) {
        using residency::Foreground;
        auto foreground = Foreground::Other;
        const auto now = GetTickCount64();
        if (residencyWindow) {
            if (!eventWindow && !foregroundRetry.pending()) {
                const auto current = GetForegroundWindow();
                if (pendingExplorerWindow(current)) eventWindow = current;
            }
            if (eventWindow) foregroundRetry.begin(eventWindow, now);
            else if (foregroundRetry.pending()) eventWindow = foregroundRetry.pending();
            foreground = residency::classifyForeground(eventWindow, GetForegroundWindow, isExplorerWindow, pendingExplorerWindow);
            if (foreground == Foreground::Recheck) {
                if (foregroundRetry.retry(now)) {
                    if (!foregroundRecheckTimer)
                        foregroundRecheckTimer = SetTimer(window, ForegroundRecheck, residency::recheckIntervalMs, nullptr) != 0;
                    if (foregroundRecheckTimer) return;
                }
                foreground = residency::classifyForeground(HWND{}, GetForegroundWindow, isExplorerWindow);
            }
        }
        cancelForegroundRecheck();
        bool warm = residencyPolicy.observe(foreground == Foreground::Explorer, watchesForeground, now);
        if (const auto remaining = residencyPolicy.remaining(now)) {
            if (!cooldownTimer) {
                cooldownTimer = SetTimer(window, ResidencyCooldown, remaining, nullptr) != 0;
                // If Windows cannot give us a timer, don't leave Smart warm indefinitely.
                if (!cooldownTimer) warm = residencyPolicy.observe(false, false, now);
            }
        } else cancelCooldown();
        syncResident(warm);
    }

    void selectMode(Mode mode) {
        cancelForegroundRecheck();
        residencyEventWindow = nullptr;
        residencyPolicy.select(mode);
        residencyWindow = mode == Mode::Smart && watchesForeground ? window : nullptr;
        updateResidency();
    }

    void changeMode(Mode mode) {
        if (mode == residencyPolicy.mode()) return;
        if (preferences::setMode(preferencesPath, mode)) selectMode(mode);
        else balloon(label(L"无法保存常驻模式。", L"Could not save the residency mode."));
    }

    void syncShortcut() {
        const auto next = preferences::shortcut(preferencesPath);
        if (window && next.enabled && !clipboardRegistered)
            clipboardRegistered = !!RegisterHotKey(window, clipboardHotkeyId, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'P');
        if (!next.enabled && clipboardRegistered) {
            UnregisterHotKey(window, clipboardHotkeyId);
            clipboardRegistered = false;
        }
        const bool conflict = next.enabled && hotkey::validateShortcut(next.shortcut, occupied) != hotkey::ShortcutError::None;
        if (next.shortcut == shortcutConfig.shortcut && next.enabled == shortcutConfig.enabled && conflict == shortcutConflict)
            return;
        gesture.cancel();
        shortcutConfig = next;
        shortcutConflict = conflict;
        updateTip();
    }

    struct ClipboardJob { std::wstring folder; HWND window; DWORD sequence; };
    static DWORD WINAPI clipboardWorker(void* raw) {
        std::unique_ptr<ClipboardJob> job(static_cast<ClipboardJob*>(raw));
        auto result = clipboard_preview::Result::Failed;
        try { result = clipboard_preview::preview(job->folder, job->sequence); } catch (...) {}
        PostMessageW(job->window, clipboardFinished, static_cast<WPARAM>(result), 0);
        return 0;
    }

    void previewClipboard() {
        if (clipboardPending) return;
        // Clipboard owners can delay rendering. Keep them off the keyboard hook thread.
        auto job = new ClipboardJob{folder, window, GetClipboardSequenceNumber()};
        if (QueueUserWorkItem(clipboardWorker, job, WT_EXECUTELONGFUNCTION)) clipboardPending = true;
        else {
            delete job;
            balloon(label(L"无法启动预览，请重试。", L"Could not start the preview. Try again."));
        }
    }

    void changeShortcut(UINT command) {
        if (command == EditShortcut) {
            hotkey::ShortcutDialog dialog(chinese, preferencesPath, occupied);
            activeShortcutDialog = &dialog;
            const auto result = dialog.open(window);
            activeShortcutDialog = nullptr;
            if (added) { auto info = iconData(); Shell_NotifyIconW(NIM_SETFOCUS, &info); }
            if (result == IDOK) syncShortcut();
            else if (result == -1) balloon(label(L"无法打开快捷键设置。", L"Could not open shortcut settings."));
            return;
        }
        const auto current = preferences::shortcut(preferencesPath);
        const bool reset = command == ResetShortcut;
        if ((reset || !current.enabled) && hotkey::validateShortcut(
            reset ? hotkey::DefaultShortcut : current.shortcut, occupied) != hotkey::ShortcutError::None) {
            balloon(label(L"该快捷键已被占用，请换一个。", L"This shortcut is already in use. Choose another."));
            return;
        }
        const bool saved = reset ? preferences::resetShortcut(preferencesPath) :
            preferences::setShortcutEnabled(preferencesPath, !current.enabled);
        if (saved) syncShortcut();
        else balloon(label(L"无法保存快捷键设置，请重试。", L"Could not save shortcut settings. Try again."));
    }

    void menu(POINT point, bool keyboard) {
        if (activeMenu || activeShortcutDialog || WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return;
        refresh();
        syncShortcut();
        const bool on = autostart(exe);
        const auto mode = residencyPolicy.mode();
        const std::wstring updateLabel = child.value && action != Action::Background ? tip() : pending.empty() ?
            label(L"检查更新", L"Check for updates") : label(L"有新版本可更新", L"Update available");
        const auto shortcutLabel = shortcutStatus();
        const tray_menu::Rows rows{{
            {0, shortcutLabel.c_str()},
            {PreviewClipboard, clipboardRegistered ?
                label(L"预览复制的路径  Ctrl+Alt+Shift+P", L"Preview copied path  Ctrl+Alt+Shift+P") :
                shortcutConfig.enabled ? label(L"预览复制的路径（快捷键被占用）", L"Preview copied path (shortcut in use)") :
                    label(L"预览复制的路径", L"Preview copied path"), !clipboardPending},
            {},
            {EditShortcut, label(L"更改预览快捷键…", L"Change preview shortcut…"), true},
            {ToggleShortcut, shortcutConfig.enabled ? label(L"暂停预览快捷键", L"Pause preview shortcut") :
                label(L"启用预览快捷键", L"Enable preview shortcut"), true},
            {ResetShortcut, label(L"恢复默认空格键", L"Restore default (Space)"),
                !shortcutConfig.enabled || shortcutConflict || shortcutConfig.shortcut != hotkey::DefaultShortcut},
            {},
            {ToggleStartup, label(L"开机自启动", L"Start at sign-in"), true, on},
            {SetInstant, label(L"极速常驻", L"Instant resident"), true, mode == Mode::Instant},
            {SetLowMemory, label(L"低内存模式", L"Low-memory mode"), true, mode == Mode::LowMemory},
            {SetSmart, label(L"智能模式（打开资源管理器时预热）", L"Smart mode (prewarm in File Explorer)"), true, mode == Mode::Smart},
            {ToggleFont, label(L"字体文件预览（默认关闭）", L"Font preview (off by default)"), true, preferences::enabled(preferencesPath, preferences::Setting::Font)},
            {CheckUpdate, updateLabel.c_str(), installed && !child.value},
            {},
            {Exit, label(L"退出监听", L"Exit listener"), true},
        }};
        UINT selected;
        bool restoreFocus;
        {
            tray_menu::Popup popup(rows, chinese);
            activeMenu = &popup;
            selected = popup.show(window, point, keyboard, stop);
            restoreFocus = popup.cancelledWithEscape();
        }
        activeMenu = nullptr;
        PostMessageW(window, WM_NULL, 0, 0);
        if (WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return;
        if (added && restoreFocus) { auto info = iconData(); Shell_NotifyIconW(NIM_SETFOCUS, &info); }
        if (selected == ToggleStartup && setAutostart(exe, !on) != ERROR_SUCCESS)
            balloon(label(L"无法更改开机自启动。", L"Could not change the sign-in setting."));
        if (selected == ToggleFont && !preferences::toggle(preferencesPath, preferences::Setting::Font))
            balloon(label(L"无法保存字体预览设置。", L"Could not save the font preview setting."));
        if (selected == SetInstant) changeMode(Mode::Instant);
        if (selected == SetLowMemory) changeMode(Mode::LowMemory);
        if (selected == SetSmart) changeMode(Mode::Smart);
        if (selected == EditShortcut || selected == ToggleShortcut || selected == ResetShortcut) changeShortcut(selected);
        if (selected == CheckUpdate) { refresh(); start(pending.empty() ? Action::Check : Action::Update); }
        if (selected == PreviewClipboard) previewClipboard();
        if (selected == Exit) SetEvent(stop);
    }

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) try {
        if (message == WM_NCCREATE) {
            auto self = static_cast<Tray*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto self = reinterpret_cast<Tray*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!self) return DefWindowProcW(window, message, wParam, lParam);
        if (message == self->taskbarCreated && self->taskbarCreated) {
            self->added = self->version4 = self->sawRightButton = false;
            self->addIcon(); self->refresh(); self->announce();
            if (residencyWindow) self->updateResidency();
        } else if (message == WM_HOTKEY && wParam == clipboardHotkeyId && self->clipboardRegistered) {
            if (!self->activeMenu && !self->activeShortcutDialog) self->previewClipboard();
        } else if (message == clipboardFinished) {
            using Result = clipboard_preview::Result;
            self->clipboardPending = false;
            if (wParam == static_cast<WPARAM>(Result::Invalid))
                self->balloon(self->label(L"请先复制一个本机文件或文件夹的完整路径。", L"Copy the full path of one local file or folder first."));
            else if (wParam == static_cast<WPARAM>(Result::Busy))
                self->balloon(self->label(L"剪贴板已变化或正忙，请重试。", L"The clipboard changed or is busy. Try again."));
            else if (wParam == static_cast<WPARAM>(Result::Failed))
                self->balloon(self->label(L"无法预览，请确认本机路径存在且可以访问。", L"Could not preview. Check that the local path exists and is accessible."));
        } else if (message == WM_TIMER && wParam == UpdateTimer) {
            self->refresh(); self->announce(); self->start(Action::Background);
        } else if (message == WM_TIMER && wParam == IconRetry) {
            self->addIcon(); self->announce();
        } else if (message == WM_TIMER && wParam == ResidencyCooldown) {
            self->cancelCooldown();
            self->updateResidency();
        } else if (message == WM_TIMER && wParam == ForegroundRecheck) {
            if (self->foregroundRecheckTimer) {
                self->updateResidency();
            }
        } else if (message == residencyForegroundChanged) {
            const auto eventWindow = residencyEventWindow;
            residencyEventWindow = nullptr;
            residencyCheckPosted = false;
            if (residencyWindow) self->updateResidency(eventWindow);
        } else if (message == duplicateNotice) {
            if (!self->added) self->addIcon();
            self->balloon(self->label(L"FlashPeek 已在后台运行", L"FlashPeek is already running in the background."));
        } else if (message == trayCallback) {
            const UINT event = self->version4 ? LOWORD(lParam) : static_cast<UINT>(lParam);
            if (event == WM_RBUTTONDOWN || event == WM_RBUTTONUP) {
                if (self->version4) {
                    self->rightButtonTime = static_cast<DWORD>(GetMessageTime());
                    self->sawRightButton = !self->activeMenu;
                } else if (event == WM_RBUTTONUP) {
                    POINT point{};
                    if (GetCursorPos(&point)) self->menu(point, false);
                }
            } else if (self->version4 && event == WM_CONTEXTMENU) {
                POINT point{GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam)};
                const bool mouse = self->sawRightButton && static_cast<DWORD>(GetMessageTime()) - self->rightButtonTime <= 250;
                self->sawRightButton = false;
                const bool missing = (point.x == -1 && point.y == -1) || (point.x == 0 && point.y == 0);
                POINT cursor{};
                if ((mouse || missing) && GetCursorPos(&cursor)) point = cursor;
                else if (missing) {
                    RECT rect{};
                    if (!self->iconRect(rect)) return 0;
                    point = {rect.left + (rect.right - rect.left) / 2, rect.top + (rect.bottom - rect.top) / 2};
                }
                self->menu(point, !mouse && !missing);
            } else if (event == NIN_POPUPOPEN) {
                self->syncIcon();
            }
        } else if (message == WM_CANCELMODE) {
            if (self->activeMenu) self->activeMenu->cancel();
            if (self->activeShortcutDialog && self->activeShortcutDialog->window &&
                WaitForSingleObject(self->stop, 0) != WAIT_TIMEOUT)
                PostMessageW(self->activeShortcutDialog->window, WM_COMMAND, IDCANCEL, 0);
        }
        else if (message == WM_DPICHANGED || message == WM_DISPLAYCHANGE || message == WM_THEMECHANGED ||
            (message == WM_SETTINGCHANGE && (!lParam ||
                wcscmp(reinterpret_cast<const wchar_t*>(lParam), L"ImmersiveColorSet") == 0))) {
            PostMessageW(window, iconAppearanceChanged, 0, 0);
        } else if (message == iconAppearanceChanged) {
            self->syncIcon();
        } else if (message == WM_CLOSE) SetEvent(self->stop);
        else return DefWindowProcW(window, message, wParam, lParam);
        return 0;
    } catch (...) { return 0; }

    void initialize() {
        wchar_t local[MAX_PATH];
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, local))) {
            const auto data = std::wstring(local) + L"\\FlashPeek\\";
            statePath = data + L"update-state.json";
            preferencesPath = data + L"preferences.json";
        }
        refresh();
        const auto module = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.lpfnWndProc = procedure;
        wc.hInstance = module;
        wc.lpszClassName = trayClass;
        taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        if (RegisterClassW(&wc)) window = CreateWindowExW(WS_EX_TOOLWINDOW, trayClass, L"FlashPeek", WS_POPUP,
            0, 0, 1, 1, nullptr, nullptr, module, this);
        if (window) {
            syncShortcut();
            selectMode(preferences::mode(preferencesPath));
            addIcon();
            if (installed) SetTimer(window, UpdateTimer, 60 * 60 * 1000, nullptr);
            announce();
        }
        start(Action::Background);
    }
};

LONG value(volatile LONG& field) { return InterlockedCompareExchange(&field, 0, 0); }

void allowForGesture(DWORD pid, LONG seq) {
    const View view{state->root, state->view, state->focus};
    if (pid && state->key == VK_SPACE && (state->scan == hotkey::NoReplay || !modifiers()) &&
        focused(view) && value(state->sequence) == seq)
        AllowSetForegroundWindow(pid);
}

struct Broker {
    const std::wstring& folder;
    HANDLE map, wake, stop;

    HANDLE start(LONG seq) const {
        Handle owner;
        if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &owner.value,
                SYNCHRONIZE, TRUE, 0)) return nullptr;
        HANDLE inherited[] = {map, wake, stop, owner.value};
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        auto attributes = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, bytes));
        if (!attributes) return nullptr;
        HANDLE result = nullptr;
        if (InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) {
            if (UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                inherited, sizeof(inherited), nullptr, nullptr)) {
                const auto worker = folder + L"FlashPeekRequestHost.exe";
                auto handleText = [](HANDLE handle) { return std::to_wstring(reinterpret_cast<UINT_PTR>(handle)); };
                auto args = L"\"" + worker + L"\" " + handleText(map) + L" " + handleText(wake) + L" " + handleText(stop) + L" " + handleText(owner.value);
                STARTUPINFOEXW startup{};
                startup.StartupInfo.cb = sizeof(startup);
                startup.lpAttributeList = attributes;
                PROCESS_INFORMATION child{};
                if (CreateProcessW(worker.c_str(), args.data(), nullptr, nullptr, TRUE,
                    EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED,
                    nullptr, folder.c_str(), &startup.StartupInfo, &child)) {
                    allowForGesture(child.dwProcessId, seq);
                    SetEvent(wake); // Auto-reset event stays signalled until the host can wait.
                    if (ResumeThread(child.hThread) == static_cast<DWORD>(-1)) {
                        TerminateProcess(child.hProcess, 1);
                        CloseHandle(child.hProcess);
                    } else result = child.hProcess;
                    CloseHandle(child.hThread);
                }
            }
            DeleteProcThreadAttributeList(attributes);
        }
        HeapFree(GetProcessHeap(), 0, attributes);
        return result;
    }
};

void restoreUnclaimed(LONG seq) {
    View view{state->root, state->view, state->focus};
    const int key = state->key, scan = state->scan;
    if (scan == hotkey::NoReplay || value(state->sequence) != seq || !focused(view) || modifiers()) return;
    const LPARAM detail = 1 | ((scan & 0xff) << 16);
    PostMessageW(view.focus, WM_KEYDOWN, static_cast<WPARAM>(key), detail);
    PostMessageW(view.focus, WM_KEYUP, static_cast<WPARAM>(key), detail | 0xc0000000);
}

DWORD WINAPI brokerThread(void* pointer) {
    const auto& config = *static_cast<Broker*>(pointer);
    Handle worker;
    bool retryIdle = false;
    hotkey::Delivery delivery;
    HANDLE events[] = {config.stop, dispatch, nullptr};
    for (;;) {
        DWORD next = WaitForMultipleObjects(worker.value ? 3 : 2, events, FALSE, INFINITE);
        if (next != WAIT_OBJECT_0 + 1 && next != WAIT_OBJECT_0 + 2) break;
        if (worker.value && WaitForSingleObject(worker.value, 0) == WAIT_OBJECT_0) {
            worker.reset();
            InterlockedExchange(&state->watchFocus, 0);
            InterlockedExchangePointer(&state->dismissView, nullptr);
        }
        // A rapid off/on can race the old idle host's exit. Allow one recovery
        // after a dispatch, but never spin on a repeatedly failing executable.
        if (next == WAIT_OBJECT_0 + 1) retryIdle = true;
        if (retryIdle && value(state->resident) && !worker.value && value(state->acknowledged) == value(state->sequence)) {
            retryIdle = next == WAIT_OBJECT_0 + 1;
            worker.reset(config.start(0));
        }
        while (WaitForSingleObject(config.stop, 0) == WAIT_TIMEOUT) {
            const LONG seq = value(state->sequence), ack = value(state->acknowledged);
            const auto action = delivery.next(seq, ack, worker.value != nullptr);
            if (action == hotkey::Delivery::None) break;
            if (action == hotkey::Delivery::Wake) {
                allowForGesture(GetProcessId(worker.value), seq);
                SetEvent(config.wake);
                break;
            }
            if (action == hotkey::Delivery::Start) {
                worker.reset(config.start(seq));
                if (worker.value) break;
                continue; // Retry a failed launch without needing another key.
            }
            if (value(state->sequence) == seq && InterlockedCompareExchange(&state->acknowledged, seq, ack) == ack)
                restoreUnclaimed(seq);
            break;
        }
        events[2] = worker.value;
    }
    // Stop may have been signalled while the tray menu owns a modal message loop.
    if (const auto window = FindWindowW(trayClass, nullptr)) PostMessageW(window, WM_CANCELMODE, 0, 0);
    if (worker.value) WaitForSingleObject(worker.value, 2200);
    return 0;
}

int listen(const std::wstring& executable) {
    auto folder = executable.substr(0, executable.rfind(L'\\') + 1);
    if (!exists(folder + L"FlashPeek.exe") || !exists(folder + L"FlashPeekRequestHost.exe")) return 2;
    Handle mutex(CreateMutexW(nullptr, FALSE, instance));
    const DWORD mutexResult = GetLastError();
    if (!mutex.value) return 1;
    if (mutexResult == ERROR_ALREADY_EXISTS) {
        // The first process may still be creating its hidden notification window.
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (const auto window = FindWindowW(trayClass, nullptr)) { PostMessageW(window, duplicateNotice, 0, 0); break; }
            Sleep(50);
        }
        return 0;
    }
    // Leave room below the tray's 10 MB working-set budget for shell activity.
    // This is a real OS cap, not periodic trimming. Don't apply it to the
    // disposable selection host or renderer, and remain usable if denied.
    SetProcessWorkingSetSizeEx(GetCurrentProcess(), 256 * 1024, 9500000,
        QUOTA_LIMITS_HARDWS_MIN_DISABLE | QUOTA_LIMITS_HARDWS_MAX_ENABLE);
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(Shared), nullptr));
    Handle wake(CreateEventW(&inherit, FALSE, FALSE, nullptr));
    Handle work(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    Handle stop(CreateEventW(&inherit, TRUE, FALSE, stopName));
    if (!mapping.value || !wake.value || !work.value || !stop.value) return 1;
    state = static_cast<Shared*>(MapViewOfFile(mapping.value, FILE_MAP_WRITE, 0, 0, sizeof(Shared)));
    if (!state) return 1;
    dispatch = work.value;
    hostWake = wake.value;
    Broker config{folder, mapping.value, wake.value, stop.value};
    for (const int key : {VK_SPACE, VK_F7, VK_F8, VK_F9, VK_ESCAPE})
        if (GetAsyncKeyState(key) < 0) gesture.down(key, [] { return false; });
    HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard, GetModuleHandleW(nullptr), 0);
    const auto foreground = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        focusChanged, 0, 0, WINEVENT_OUTOFCONTEXT);
    const auto focus = SetWinEventHook(EVENT_OBJECT_FOCUS, EVENT_OBJECT_FOCUS, nullptr,
        focusChanged, 0, 0, WINEVENT_OUTOFCONTEXT);
    Tray tray(executable, folder, stop.value, foreground != nullptr);
    Handle broker(hook ? CreateThread(nullptr, 0, brokerThread, &config, 0, nullptr) : nullptr);
    if (broker.value) {
        try {
            tray.initialize();
            for (;;) {
                const HANDLE events[] = {stop.value, tray.child.value};
                const DWORD count = tray.child.value ? 2 : 1;
                const DWORD result = MsgWaitForMultipleObjectsEx(count, events, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (count == 2 && result == WAIT_OBJECT_0 + 1) { tray.finished(); continue; }
                if (result != WAIT_OBJECT_0 + count) break;
                MSG message;
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    if (message.message == WM_QUIT) { SetEvent(stop.value); break; }
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        } catch (...) { }
        residencyWindow = nullptr;
        tray.cancelForegroundRecheck();
        tray.cancelCooldown();
        tray.syncResident(false);
        SetEvent(stop.value);
        WaitForSingleObject(broker.value, INFINITE);
    }
    if (hook) UnhookWindowsHookEx(hook);
    if (foreground) UnhookWinEvent(foreground);
    if (focus) UnhookWinEvent(focus);
    UnmapViewOfFile(state);
    return broker.value ? 0 : 1;
}

bool signal(bool stop) {
    Handle event(OpenEventW(stop ? EVENT_MODIFY_STATE : SYNCHRONIZE, FALSE, stopName));
    return event.value && (stop ? !!SetEvent(event.value) : WaitForSingleObject(event.value, 0) == WAIT_TIMEOUT);
}

int stopListener() {
    const auto deadline = GetTickCount64() + 5000;
    for (;;) {
        Handle listener(OpenMutexW(SYNCHRONIZE, FALSE, instance));
        if (!listener.value) return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : 1;
        signal(true);
        if (GetTickCount64() >= deadline) return 1;
        Sleep(25); // Release our reference before checking whether the listener exited.
    }
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR args, int) try {
    if (const auto setDpi = tray_menu::entryPoint<decltype(&SetProcessDpiAwarenessContext)>(
        GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))
        setDpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto exe = modulePath();
    if (exe.empty()) return 1;
    if (!*args) return listen(exe);
    if (!wcscmp(args, L"--status")) return signal(false) ? 0 : 1;
    if (!wcscmp(args, L"--stop")) return stopListener();
    if (!wcscmp(args, L"--disable")) {
        return setAutostart(exe, false) == ERROR_SUCCESS && stopListener() == 0 ? 0 : 1;
    }
    if (wcscmp(args, L"--enable")) return 2;
    if (!signal(false)) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        auto command = L"\"" + exe + L"\"";
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child))
            return 1;
        CloseHandle(child.hThread);
        Handle process(child.hProcess);
        for (int i = 0; i < 40 && !signal(false); ++i) WaitForSingleObject(process.value, 50);
        if (!signal(false)) return 1;
    }
    return setAutostart(exe, true) == ERROR_SUCCESS ? 0 : 1;
} catch (...) { return 1; }
