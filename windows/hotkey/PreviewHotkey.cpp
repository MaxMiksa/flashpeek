#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cwchar>
#include <string>

namespace {
#ifdef PREVIEW_TEST_LISTENER
constexpr wchar_t instance[] = L"Local\\Preview.Hotkey.Test";
constexpr wchar_t stopName[] = L"Local\\Preview.Hotkey.Test.Stop";
#else
constexpr wchar_t instance[] = L"Local\\Preview.Hotkey";
constexpr wchar_t stopName[] = L"Local\\Preview.Hotkey.Stop";
#endif
constexpr wchar_t runKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t runName[] = L"PreviewHotkey";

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
    LONG warmup, watchFocus;
};
static_assert(sizeof(Shared) == 56 && FIELD_OFFSET(Shared, dismissView) == 40);
struct View { HWND root, view, focus; };
Shared* state;
HANDLE dispatch, hostWake;
int capturedKey, capturedScan;
View captured;
bool spaceHeld, escapeHeld;

bool hasModifiers() {
    for (int key : {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN})
        if (GetAsyncKeyState(key) < 0) return true;
    return false;
}

bool named(HWND window, const wchar_t* expected) {
    wchar_t name[64];
    return GetClassNameW(window, name, ARRAYSIZE(name)) && wcscmp(name, expected) == 0;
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

void CALLBACK focusChanged(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
    if (InterlockedCompareExchange(&state->watchFocus, 0, 0)) SetEvent(hostWake);
}

LRESULT CALLBACK keyboard(int code, WPARAM kind, LPARAM data) {
    if (code == HC_ACTION) {
        const auto& input = *reinterpret_cast<KBDLLHOOKSTRUCT*>(data);
        int key = static_cast<int>(input.vkCode);
        if (!(input.flags & LLKHF_INJECTED) && (key == VK_SPACE || key == VK_ESCAPE)) {
            auto& held = key == VK_SPACE ? spaceHeld : escapeHeld;
            if (kind == WM_KEYDOWN || kind == WM_SYSKEYDOWN) {
                if (!held && !capturedKey && !(input.flags & LLKHF_ALTDOWN) && !hasModifiers() && capture(captured) &&
                    (key == VK_SPACE || captured.view == InterlockedCompareExchangePointer(&state->dismissView, nullptr, nullptr))) {
                    capturedKey = key;
                    capturedScan = static_cast<int>(input.scanCode);
                    if (key == VK_SPACE) {
                        // Load the disposable host during the physical press/release gap.
                        // The selection is still only captured on a validated key-up.
                        InterlockedExchange(&state->warmup, 1);
                        SetEvent(dispatch);
                    }
                }
                held = true;
                if (capturedKey == key) return 1;
            } else if (kind == WM_KEYUP || kind == WM_SYSKEYUP) {
                held = false;
                if (capturedKey == key) {
                    capturedKey = 0;
                    if (!hasModifiers() && focused(captured)) {
                        InterlockedIncrement(&state->sequence);
                        state->root = captured.root; state->view = captured.view; state->focus = captured.focus;
                        state->key = key; state->scan = capturedScan;
                        InterlockedIncrement(&state->sequence);
                        SetEvent(dispatch);
                    }
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, kind, data);
}

std::wstring modulePath() {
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

struct Broker {
    const std::wstring& folder;
    HANDLE map, wake, stop;

    HANDLE start() const {
        HANDLE inherited[] = {map, wake, stop};
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        auto attributes = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, bytes));
        if (!attributes) return nullptr;
        HANDLE result = nullptr;
        if (InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) {
            if (UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                inherited, sizeof(inherited), nullptr, nullptr)) {
                const auto worker = folder + L"PreviewRequestHost.exe";
                auto handleText = [](HANDLE handle) { return std::to_wstring(reinterpret_cast<UINT_PTR>(handle)); };
                auto args = L"\"" + worker + L"\" " + handleText(map) + L" " + handleText(wake) + L" " + handleText(stop);
                STARTUPINFOEXW startup{};
                startup.StartupInfo.cb = sizeof(startup);
                startup.lpAttributeList = attributes;
                PROCESS_INFORMATION child{};
                if (CreateProcessW(worker.c_str(), args.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                    nullptr, folder.c_str(), &startup.StartupInfo, &child)) {
                    CloseHandle(child.hThread);
                    result = child.hProcess;
                }
            }
            DeleteProcThreadAttributeList(attributes);
        }
        HeapFree(GetProcessHeap(), 0, attributes);
        return result;
    }
};

LONG value(volatile LONG& field) { return InterlockedCompareExchange(&field, 0, 0); }

void restoreUnclaimed(LONG seq) {
    View view{state->root, state->view, state->focus};
    const int key = state->key, scan = state->scan;
    if (value(state->sequence) != seq || !focused(view) || hasModifiers()) return;
    const LPARAM detail = 1 | ((scan & 0xff) << 16);
    PostMessageW(view.focus, WM_KEYDOWN, static_cast<WPARAM>(key), detail);
    PostMessageW(view.focus, WM_KEYUP, static_cast<WPARAM>(key), detail | 0xc0000000);
}

DWORD WINAPI brokerThread(void* pointer) {
    const auto& config = *static_cast<Broker*>(pointer);
    Handle worker;
    LONG launchedFor = 0;
    HANDLE events[] = {config.stop, dispatch, nullptr};
    for (;;) {
        DWORD next = WaitForMultipleObjects(worker.value ? 3 : 2, events, FALSE, INFINITE);
        if (next != WAIT_OBJECT_0 + 1 && next != WAIT_OBJECT_0 + 2) break;
        if (next == WAIT_OBJECT_0 + 2) {
            // A normal exit can race a new key-up. The unclaimed ticket causes a fresh worker.
            worker.reset();
            InterlockedExchange(&state->watchFocus, 0);
            InterlockedExchangePointer(&state->dismissView, nullptr);
        }
        const bool warm = InterlockedExchange(&state->warmup, 0) != 0;
        const LONG seq = value(state->sequence);
        const bool input = seq && !(seq & 1) && seq != value(state->acknowledged);
        if (!input && (!warm || worker.value)) continue;
        if (!worker.value) {
            // Don't repeatedly restart a worker that couldn't claim this gesture.
            if (next != WAIT_OBJECT_0 + 2 || seq != launchedFor || warm) {
                launchedFor = input ? seq : 0;
                worker.reset(config.start());
            }
            events[2] = worker.value;
        }
        if (input && worker.value) SetEvent(config.wake);
        else if (input) {
            InterlockedExchange(&state->acknowledged, seq);
            restoreUnclaimed(seq);
        }
    }
    if (worker.value) WaitForSingleObject(worker.value, 2200);
    return 0;
}

int listen(const std::wstring& executable) {
    auto folder = executable.substr(0, executable.rfind(L'\\') + 1);
    if (!exists(folder + L"Preview.exe") || !exists(folder + L"PreviewRequestHost.exe")) return 2;
    Handle mutex(CreateMutexW(nullptr, FALSE, instance));
    const DWORD result = GetLastError();
    if (!mutex.value || result == ERROR_ALREADY_EXISTS) return mutex.value ? 0 : 1;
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
    HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard, GetModuleHandleW(nullptr), 0);
    const auto foreground = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
        focusChanged, 0, 0, WINEVENT_OUTOFCONTEXT);
    const auto focus = SetWinEventHook(EVENT_OBJECT_FOCUS, EVENT_OBJECT_FOCUS, nullptr,
        focusChanged, 0, 0, WINEVENT_OUTOFCONTEXT);
    Handle broker(hook ? CreateThread(nullptr, 0, brokerThread, &config, 0, nullptr) : nullptr);
    if (broker.value) {
        const auto updater = folder + L"PreviewUpdater.exe";
        if (exists(folder + L"install-manifest.json") && exists(updater)) {
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            PROCESS_INFORMATION child{};
            auto args = L"\"" + updater + L"\" --check-background";
            if (CreateProcessW(updater.c_str(), args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                nullptr, folder.c_str(), &startup, &child)) {
                CloseHandle(child.hThread);
                CloseHandle(child.hProcess);
            }
        }
        while (MsgWaitForMultipleObjectsEx(1, &stop.value, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 + 1) {
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) { SetEvent(stop.value); break; }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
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
    const auto exe = modulePath();
    if (exe.empty()) return 1;
    if (!*args) return listen(exe);
    if (!wcscmp(args, L"--status")) return signal(false) ? 0 : 1;
    if (!wcscmp(args, L"--stop")) return stopListener();
    if (!wcscmp(args, L"--disable")) {
        LONG result = RegDeleteKeyValueW(HKEY_CURRENT_USER, runKey, runName);
        return (result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND) && stopListener() == 0 ? 0 : 1;
    }
    if (wcscmp(args, L"--enable")) return 2;
    if (!signal(false)) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        auto command = L"\"" + exe + L"\"";
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child))
            return 1;
        CloseHandle(child.hThread);
        Handle process(child.hProcess);
        for (int i = 0; i < 40 && !signal(false); ++i) WaitForSingleObject(process.value, 50);
        if (!signal(false)) return 1;
    }
    const auto command = L"\"" + exe + L"\"";
    return RegSetKeyValueW(HKEY_CURRENT_USER, runKey, runName, REG_SZ, command.c_str(),
        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS ? 0 : 1;
} catch (...) { return 1; }
