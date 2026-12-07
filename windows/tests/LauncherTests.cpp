#define PREVIEW_LAUNCHER_TEST
#include "../launch/PreviewLauncher.cpp"
#include "../launch/PrimeWindow.h"
#include <algorithm>
#include <cstdio>
#include <winioctl.h>
#pragma comment(lib, "advapi32.lib")

bool cliPipeNames() {
    // Same UTF-16 hash vectors as CheckCliPipeNames in ProductRegressions.cs.
    const std::wstring prefix = L"D:\\aZ\u00e9\u4e2d\u6587\U0001f600\\", tail = L"\\Host.ExE";
    struct { size_t length; const wchar_t* suffix; } vectors[] = {
        {32, L"cce34a4c6ffac4ac"}, {85, L"e8fa0848e04edf71"}, {86, L"6b8b55d5354a64be"},
        {127, L"02bc2a2ef1c3082b"}, {128, L"29c0bd41d1e238cc"}, {129, L"da5587bd0f574245"},
        {259, L"f54f92e0a15b5a57"}, {260, L"e2943f4ce85973d0"}, {32767, L"0e91b9a0a29370ab"}
    };
    for (const auto& vector : vectors) {
        const auto pad = vector.length - prefix.size() - tail.size();
        const auto actual = cliPipeName(prefix + std::wstring(pad, L'q') + tail, 42);
        const auto upper = cliPipeName(L"D:\\AZ\u00c9\u4e2d\u6587\U0001f600\\" +
            std::wstring(pad, L'Q') + L"\\HOST.EXE", 42);
        const auto suffix = std::wstring(L".42.") + vector.suffix;
        if (actual != upper || actual.rfind(L"\\\\.\\pipe\\FlashPeek.Cli.v1.S-", 0) != 0 ||
            actual.size() < suffix.size() || actual.compare(actual.size() - suffix.size(), suffix.size(), suffix) != 0)
            return false;
    }
    return true;
}

bool junction(const std::wstring& link, const std::wstring& target) {
    if (!CreateDirectoryW(link.c_str(), nullptr)) return false;
    const auto handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) { RemoveDirectoryW(link.c_str()); return false; }
    struct {
        DWORD tag;
        WORD length, reserved, targetOffset, targetLength, printOffset, printLength;
        wchar_t paths[MAX_PATH + 8];
    } data{};
    const auto substitute = L"\\??\\" + target;
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    data.targetLength = static_cast<WORD>(substitute.size() * sizeof(wchar_t));
    data.printOffset = static_cast<WORD>(data.targetLength + sizeof(wchar_t));
    data.length = static_cast<WORD>(8 + data.printOffset + sizeof(wchar_t));
    std::copy(substitute.begin(), substitute.end(), data.paths);
    DWORD written = 0;
    const bool made = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, 8 + data.length, nullptr, 0, &written, nullptr) != FALSE;
    CloseHandle(handle);
    if (!made) RemoveDirectoryW(link.c_str());
    return made;
}

bool stagingJunctions(const std::wstring& id) {
    wchar_t temp[MAX_PATH]{}, name[MAX_PATH]{};
    if (!GetTempPathW(ARRAYSIZE(temp), temp) || !GetTempFileNameW(temp, L"pvt", 0, name) ||
        !DeleteFileW(name) || !CreateDirectoryW(name, nullptr)) return false;
    const std::wstring root = name, cli = root + L"\\cli", v2 = cli + L"\\v2", scope = v2 + L"\\sessions";
    const auto leases = scope + L"\\leases", folder = scope + L"\\" + id, path = folder + L"\\request.previewreq";
    bool ok = CreateDirectoryW(cli.c_str(), nullptr) && CreateDirectoryW(v2.c_str(), nullptr) &&
        CreateDirectoryW(scope.c_str(), nullptr) && CreateDirectoryW(leases.c_str(), nullptr) && CreateDirectoryW(folder.c_str(), nullptr);
    const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    ok = ok && file != INVALID_HANDLE_VALUE;
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    const auto spare = root + L"\\target";
    const auto rejected = [&](const std::wstring& redirected) {
        if (!MoveFileW(redirected.c_str(), spare.c_str())) return false;
        const bool made = junction(redirected, spare);
        const bool blocked = made && exists(path) && !launchable(root, path);
        const bool unlinked = !made || RemoveDirectoryW(redirected.c_str());
        return unlinked && MoveFileW(spare.c_str(), redirected.c_str()) && blocked && launchable(root, path);
    };
    ok = ok && launchable(root, path) && rejected(v2) && rejected(scope) && rejected(leases);
    DeleteFileW(path.c_str());
    for (const auto& dir : {folder, leases, scope, v2, cli, root}) RemoveDirectoryW(dir.c_str());
    return ok;
}

bool protocolChannels() {
    // Message-only endpoints: exercise the production filter without opening a UI.
    const auto old = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    const auto current = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    const auto marker = reinterpret_cast<HANDLE>(1);
    const bool isolated = old && current && SetPropW(old, L"nsh.app.dev.flashpeek.windows", marker) &&
        SetPropW(current, runnerChannel, marker) && !compatibleRunner(old) && compatibleRunner(current);
    if (old) { RemovePropW(old, L"nsh.app.dev.flashpeek.windows"); DestroyWindow(old); }
    if (current) { RemovePropW(current, runnerChannel); DestroyWindow(current); }
    return isolated;
}

bool terminalMarkers() {
    wchar_t temp[MAX_PATH]{}, name[MAX_PATH]{};
    if (!GetTempPathW(ARRAYSIZE(temp), temp) || !GetTempFileNameW(temp, L"pvt", 0, name) ||
        !DeleteFileW(name) || !CreateDirectoryW(name, nullptr)) return false;
    const auto folder = std::wstring(name) + L"\\";
    const auto recycle = folder + L"recycle", cancelled = folder + L"cancelled";
    const auto touch = [](const std::wstring& path) {
        const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        return file != INVALID_HANDLE_VALUE && CloseHandle(file);
    };
    const bool ok = !terminal(folder, false) && touch(recycle) && terminal(folder, false) && !terminal(folder, true) &&
        touch(cancelled) && terminal(folder, false) && terminal(folder, true);
    DeleteFileW(recycle.c_str());
    DeleteFileW(cancelled.c_str());
    RemoveDirectoryW(name);
    return ok && terminal(folder, false);
}

// Exercise actual NSHI packets and HWND/PID/image checks without touching
// the input desktop, its foreground window, or any installed FlashPeek process.
struct DirectTest {
    HDESK desktop;
    std::wstring root, folder, path;
    static inline int packets = 0;
    static inline bool acknowledge = true;
    static inline std::string payload;
    static LRESULT CALLBACK proc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_COPYDATA) {
            const auto& data = *reinterpret_cast<COPYDATASTRUCT*>(lp);
            if (data.dwData != 0x4E534849) return 0;
            ++packets;
            payload.assign(static_cast<char*>(data.lpData), data.cbData);
            return acknowledge ? 1 : 0;
        }
        return DefWindowProcW(window, msg, wp, lp);
    }

    static DWORD WINAPI run(void* arg) {
        auto& f = *static_cast<DirectTest*>(arg);
        if (!SetThreadDesktop(f.desktop)) return 1;
        WNDCLASSW cls{};
        cls.lpfnWndProc = proc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"NshWindow";
        if (!RegisterClassW(&cls)) return 1;
        struct Window {
            HWND value;
            ~Window() { if (value) DestroyWindow(value); }
        };
        const auto window = [&](bool visible) {
            return CreateWindowExW(WS_EX_NOACTIVATE, cls.lpszClassName, L"", WS_POPUP | (visible ? WS_VISIBLE : 0),
                0, 0, 10, 10, nullptr, nullptr, cls.hInstance, nullptr);
        };
        Window receiver{window(false)}, viewer{window(true)};
        const DWORD pid = GetCurrentProcessId();
        wchar_t exe[32768]{};
        if (!GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe)) || !receiver.value || !viewer.value ||
            !SetPropW(receiver.value, runnerChannel, ULongToHandle(1))) return 2;
        {
            using namespace prime_window;
            const auto style = static_cast<DWORD>(GetWindowLongPtrW(viewer.value, GWL_EXSTYLE));
            if (!SetPropW(viewer.value, ownerName, ULongToHandle(pid)) ||
                !SetPropW(viewer.value, claimedName, ULongToHandle(1)) ||
                !finish(viewer.value, pid, pid) || !IsWindowVisible(viewer.value)) return 12;
            RemovePropW(viewer.value, ownerName);
            RemovePropW(viewer.value, claimedName);
            ShowWindow(viewer.value, SW_HIDE);
            if (!begin(viewer.value, pid, pid) || !IsWindowVisible(viewer.value) ||
                !finish(viewer.value, pid, pid) || IsWindowVisible(viewer.value) ||
                static_cast<DWORD>(GetWindowLongPtrW(viewer.value, GWL_EXSTYLE)) != style ||
                GetPropW(viewer.value, styleName) || GetPropW(viewer.value, ownerName)) return 13;
            if (!begin(viewer.value, pid, pid) || !claim(viewer.value, pid) ||
                IsWindowVisible(viewer.value) || !finish(viewer.value, pid, pid) ||
                GetPropW(viewer.value, styleName) || GetPropW(viewer.value, ownerName) ||
                begin(viewer.value, pid, pid)) return 14;
            RemovePropW(viewer.value, claimedName);
            ShowWindow(viewer.value, SW_SHOWNOACTIVATE);
        }
        struct Intent {
            HWND reuse;
            std::wstring runner;
            preview_launch::ForegroundIntent intent;
            bool hook = true, allowed = true, canGrant = true, hideOnGrant = false;
            bool permits(HWND) const { return allowed; }
            bool grant(DWORD, HWND target) const {
                if (hideOnGrant) ShowWindow(target, SW_HIDE);
                return allowed && canGrant; // never grant real foreground rights
            }
        } watch{receiver.value, exe, {viewer.value}};
        Handle directOwner(nullptr);
        const auto send = [&](DWORD owner) {
            return deliverVisible(watch, owner, f.root, f.path, f.folder, GetCurrentProcess());
        };
        if (send(pid) || routing(exe, f.root, &directOwner).directPid || directOwner.value) return 3;
        if (publishPrimary(exe, GetCurrentProcess(), pid, f.folder)) return 4; // not yet presented
        const auto presented = f.folder + L"presented";
        {
            Handle marker(CreateFileW(presented.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (marker.value == INVALID_HANDLE_VALUE) return 4;
        }
        const bool stamped = publishPrimary(exe, GetCurrentProcess(), pid, f.folder);
        if (!DeleteFileW(presented.c_str()) || !stamped || send(pid + 1) ||
            routing(exe, f.root, &directOwner).directPid != pid || GetProcessId(directOwner.value) != pid) return 4;
        watch.runner += L".other";
        if (send(pid)) return 5;
        watch.runner = exe;
        watch.allowed = false;
        if (send(pid)) return 6;
        watch.allowed = true;
        watch.canGrant = false;
        if (send(pid)) return 6;
        watch.canGrant = true;
        watch.hideOnGrant = true;
        if (send(pid)) return 6;
        watch.hideOnGrant = false;
        ShowWindow(viewer.value, SW_SHOWNOACTIVATE);
        {
            Window second{window(false)};
            if (!SetPropW(second.value, runnerChannel, ULongToHandle(1)) || send(pid)) return 7;
        }
        SetWindowPos(viewer.value, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (send(pid)) return 8;
        SetWindowPos(viewer.value, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        ShowWindow(viewer.value, SW_HIDE);
        if (send(pid)) return 9;
        ShowWindow(viewer.value, SW_SHOWNOACTIVATE);
        if (packets || !send(pid) || packets != 1 || payload != instancePacket(f.path, false)) return 10;
        acknowledge = false;
        return !send(pid) && packets == 2 ? 0 : 11;
    }
};

bool visibleRouting(const std::wstring& id) {
    wchar_t temp[MAX_PATH]{}, name[MAX_PATH]{};
    if (!GetTempPathW(ARRAYSIZE(temp), temp) || !GetTempFileNameW(temp, L"pvt", 0, name) ||
        !DeleteFileW(name) || !CreateDirectoryW(name, nullptr)) return false;
    const auto root = std::wstring(name), dir = root + L"\\" + id, folder = dir + L"\\";
    const auto path = folder + L"request.previewreq";
    {
        RouteLease explorer(root,false), cli(root,false), interrupted(root,true);
        if (!explorer || !cli || interrupted) return false;
    }
    { RouteLease exclusive(root,true); if (!exclusive) return false; }
    if (!DeleteFileW((root + L"\\route.lease").c_str())) return false;
    // Exercise the real overlapped watcher on a private temporary tree. A
    // partial write must not wake the reader, but its atomic publication must.
    struct HintTest {
        const std::wstring& root;
        Handle stop{CreateEventW(nullptr,TRUE,FALSE,nullptr)}, armed{CreateEventW(nullptr,TRUE,FALSE,nullptr)},
            woke{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
        static DWORD WINAPI run(void* arg) {
            auto& self = *static_cast<HintTest*>(arg);
            return observeFileNames(self.root,self.stop.value,[&] { SetEvent(self.woke.value); },self.armed.value);
        }
    } hints{root};
    if (!hints.stop.value || !hints.armed.value || !hints.woke.value) return false;
    {
        Handle thread(CreateThread(nullptr,0,HintTest::run,&hints,0,nullptr));
        const auto tempResult = root + L"\\save-result.tmp", result = root + L"\\save-result.json";
        bool subscribed = thread.value && WaitForSingleObject(hints.armed.value,2000) == WAIT_OBJECT_0;
        if (subscribed) {
            Handle tmp(CreateFileW(tempResult.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
            subscribed = tmp.value != INVALID_HANDLE_VALUE;
        }
        bool notified = subscribed && WaitForSingleObject(hints.woke.value,20) == WAIT_TIMEOUT &&
            MoveFileW(tempResult.c_str(),result.c_str()) && WaitForSingleObject(hints.woke.value,2000) == WAIT_OBJECT_0;
        SetEvent(hints.stop.value);
        if (thread.value) WaitForSingleObject(thread.value,INFINITE);
        DeleteFileW(result.c_str()); DeleteFileW(tempResult.c_str());
        if (!notified) return false;
    }
    const auto put = [](const std::wstring& file, std::string bytes = {}) {
        Handle h(CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        DWORD n = 0;
        return h.value != INVALID_HANDLE_VALUE && WriteFile(h.value, bytes.data(), static_cast<DWORD>(bytes.size()), &n, nullptr)
            && n == bytes.size();
    };
    const DWORD pid = GetCurrentProcessId();
    bool ok = CreateDirectoryW(dir.c_str(), nullptr) && put(path) && freshRequest(folder) &&
        sessionRouting(root, pid, {}, true).directPid == pid && !sessionRouting(root, pid, {}, false).directPid;
    for (auto marker : {L"recycle", L"recycle.tmp", L"isolated", L"pinned", L"pinned.tmp"}) {
        const auto file = folder + marker;
        ok = ok && put(file, "malformed") && !freshRequest(folder) && !sessionRouting(root, pid, {}, true).directPid;
        DeleteFileW(file.c_str());
    }
    ok = ok && put(folder + L"pinned", std::to_string(pid)) && put(folder + L"presented") &&
        sessionRouting(root, pid, {}, true).pinned && !sessionRouting(root, pid, {}, true).directPid;
    DeleteFileW((folder + L"pinned").c_str());
    DeleteFileW((folder + L"presented").c_str());
    const auto desktop = CreateDesktopW((L"PreviewA2Test-" + std::to_wstring(pid)).c_str(), nullptr, nullptr, 0,
        GENERIC_ALL, nullptr);
    if (desktop) {
        DirectTest fixture{desktop, root, folder, path};
        Handle thread(CreateThread(nullptr, 0, DirectTest::run, &fixture, 0, nullptr));
        DWORD result = 99;
        ok = thread.value && WaitForSingleObject(thread.value, INFINITE) == WAIT_OBJECT_0 &&
            GetExitCodeThread(thread.value, &result) && result == 0 && ok;
        if (result) std::fprintf(stderr, "Private desktop direct delivery case %lu failed.\n", result);
        CloseDesktop(desktop);
    } else ok = false;
    DeleteFileW(path.c_str());
    RemoveDirectoryW(dir.c_str());
    RemoveDirectoryW(root.c_str());
    return ok;
}

bool foregroundActivation() {
    const auto source = reinterpret_cast<HWND>(1), target = reinterpret_cast<HWND>(2), other = reinterpret_cast<HWND>(3);
    struct Window {
        preview_launch::ForegroundIntent intent;
        HWND active, target, other;
        std::string calls;
        bool pinned{}, canActivate{}, hasKeys{}, shown{true}, prepared{}, cannotShow{};
        bool switchOnRaise{}, switchOnActivation{}, correctFlags{true};
        bool allowed() const { return (shown || prepared) && intent.permits(active, target); }
        bool visible() const { return shown; }
        bool topmost() const { return pinned; }
        bool position(HWND after, UINT flags) {
            const auto expected = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE |
                (after == HWND_NOTOPMOST ? 0 : SWP_SHOWWINDOW);
            correctFlags &= flags == static_cast<UINT>(expected);
            calls += after == HWND_TOPMOST ? 'T' : after == HWND_NOTOPMOST ? 'N' : after == HWND_TOP ? 'S' : '?';
            if ((flags & SWP_SHOWWINDOW) && cannotShow) return false;
            if (flags & SWP_SHOWWINDOW) shown = true;
            if (after == HWND_TOPMOST && switchOnRaise) switchAway();
            return true;
        }
        bool foreground() const { return active == target; }
        bool activate() {
            calls += 'F';
            if (switchOnActivation) switchAway();
            else if (!shown) {
                enter(); // A transient foreground event from a hidden window.
                active = intent.source;
                intent.observe(active, false);
            } else if (canActivate) enter();
            return foreground();
        }
        void activateFromSource() { calls += 'A'; }
        bool hasKeyboardFocus() const { return hasKeys; }
        void focusActiveWindow() { calls += 'K'; }
        void enter() { active = target; intent.observe(target, true); }
        void switchAway() { active = other; intent.observe(other, false); }
    };
    const auto fresh = [&] { return Window{{source}, source, target, other, {}}; };
    using preview_launch::raiseReadyWindow;
    auto cold = fresh();
    cold.shown = false;
    raiseReadyWindow(cold);
    if (!cold.calls.empty()) return false;
    cold.shown = cold.canActivate = cold.hasKeys = true;
    raiseReadyWindow(cold);
    if (!cold.correctFlags || cold.calls != "TFN") return false;

    auto missingFocus = fresh();
    missingFocus.canActivate = true;
    raiseReadyWindow(missingFocus);
    if (missingFocus.calls != "TFKN") return false;

    auto pinned = fresh();
    pinned.pinned = true;
    pinned.enter(); // The runner may activate itself while showing.
    raiseReadyWindow(pinned);
    if (pinned.calls != "TK") return false;
    pinned.active = source;
    pinned.intent.observe(source, false);
    raiseReadyWindow(pinned);
    if (pinned.calls != "TK") return false;

    auto cancelled = fresh();
    cancelled.switchAway();
    cancelled.active = source; // Even switching away and back cancels the old handoff.
    raiseReadyWindow(cancelled);
    if (!cancelled.calls.empty()) return false;
    auto duringRaise = fresh();
    duringRaise.switchOnRaise = true;
    raiseReadyWindow(duringRaise);
    if (duringRaise.calls != "TN") return false;
    auto denied = fresh();
    raiseReadyWindow(denied);
    if (denied.calls != "TFAN") return false;
    auto switched = fresh();
    switched.canActivate = switched.switchOnActivation = true;
    raiseReadyWindow(switched);
    if (switched.calls != "TFN") return false;

    auto firstShow = fresh();
    firstShow.shown = false;
    firstShow.prepared = firstShow.canActivate = true;
    raiseReadyWindow(firstShow);
    if (!firstShow.correctFlags || !firstShow.visible() || !firstShow.foreground() ||
        firstShow.intent.abandoned || firstShow.calls != "TFKN") return false;
    auto lateFocus = fresh();
    lateFocus.shown = false;
    lateFocus.prepared = true;
    raiseReadyWindow(lateFocus);
    if (!lateFocus.visible() || lateFocus.foreground() || lateFocus.calls != "TFAN") return false;
    lateFocus.canActivate = true;
    preview_launch::finishReadyWindow(lateFocus, true);
    if (!lateFocus.foreground() || lateFocus.calls != "TFANFK") return false;
    auto leftBeforePaint = fresh();
    raiseReadyWindow(leftBeforePaint);
    leftBeforePaint.switchAway();
    preview_launch::finishReadyWindow(leftBeforePaint, true);
    if (leftBeforePaint.calls != "TFAN") return false;
    auto failedShow = fresh();
    failedShow.shown = false;
    failedShow.prepared = failedShow.cannotShow = true;
    raiseReadyWindow(failedShow);
    return !failedShow.visible() && !failedShow.intent.abandoned && failedShow.calls == "T";
}

static bool observerInheritsNativeEnvironment() {
    const auto name = L"Local\\FlashPeek.Test.Hints." + std::to_wstring(GetCurrentProcessId());
    Handle received(CreateEventW(nullptr,TRUE,FALSE,name.c_str()));
    if (!received.value || !SetEnvironmentVariableW(L"PREVIEW_TEST_HINT_ENV",L"native")) return false;
    ObserverEnvironment beforeRunner(true);
    SetEnvironmentVariableW(L"PREVIEW_TEST_HINT_ENV",nullptr);
    wchar_t exe[32768]{};
    if (!beforeRunner.block || !GetModuleFileNameW(nullptr,exe,ARRAYSIZE(exe))) return false;
    if (startChangeHints(exe,GetCurrentProcess(),0,beforeRunner.block) ||
        !startChangeHints(exe,GetCurrentProcess(),GetCurrentProcessId(),beforeRunner.block)) return false;
    return WaitForSingleObject(received.value,3000) == WAIT_OBJECT_0;
}

bool primeWindowClaim() {
    using namespace prime_window;
    if (!encode(0) || decode(encode(0)) != 0 || decode(encode(0xffffffff)) != 0xffffffff) return false;
    const auto window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    if (!window) return false;
    const auto pid = GetCurrentProcessId();
    const auto style = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE));
    const auto invalid = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(UINT32_MAX) + 2);
    const bool rejected = SetPropW(window, styleName, invalid) && !claim(window, pid) && GetPropW(window, styleName) == invalid;
    RemovePropW(window, styleName);
    RemovePropW(window, claimedName);
    const bool ok = rejected && !claim(window, 0) &&
        SetPropW(window, styleName, encode(style)) && SetPropW(window, ownerName, ULongToHandle(pid)) &&
        claim(window, pid) && GetPropW(window, claimedName) == ULongToHandle(1) &&
        !GetPropW(window, ownerName) && !GetPropW(window, styleName) &&
        static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE)) == style &&
        finish(window, pid, pid) && claim(window, pid);
    RemovePropW(window, claimedName);
    DestroyWindow(window);
    return ok;
}

DWORD WINAPI abandonPrimeMutex(void* value) {
    const auto name = L"Local\\FlashPeek.PrimeWindow." + std::to_wstring(GetCurrentProcessId());
    const auto mutex = CreateMutexW(nullptr, FALSE, name.c_str());
    if (!mutex) return 1;
    if (WaitForSingleObject(mutex, 1000) != WAIT_OBJECT_0) { CloseHandle(mutex); return 1; }
    // Keep the mutex object alive in the caller, but exit while owning it.
    *static_cast<HANDLE*>(value) = mutex;
    return 0;
}

bool abandonedPrimeMutex() {
    HANDLE abandoned = nullptr;
    const auto thread = CreateThread(nullptr, 0, abandonPrimeMutex, &abandoned, 0, nullptr);
    if (!thread) return false;
    const auto done = WaitForSingleObject(thread, 3000) == WAIT_OBJECT_0;
    if (!done) WaitForSingleObject(thread, INFINITE); // Do not outlive the stack argument.
    DWORD code = 1;
    const bool exited = done && GetExitCodeThread(thread, &code) && code == 0;
    CloseHandle(thread);
    if (!exited || !abandoned) { if (abandoned) CloseHandle(abandoned); return false; }
    bool acquired = false;
    { prime_window::Lock lock(GetCurrentProcessId()); acquired = static_cast<bool>(lock); }
    CloseHandle(abandoned);
    return acquired;
}

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[1]) == "--internal-request-hints") {
        const auto name = L"Local\\FlashPeek.Test.Hints." + std::to_wstring(strtoul(argv[2],nullptr,10));
        Handle received(OpenEventW(EVENT_MODIFY_STATE,FALSE,name.c_str()));
        wchar_t value[16]{};
        return received.value && GetEnvironmentVariableW(L"PREVIEW_TEST_HINT_ENV",value,ARRAYSIZE(value)) &&
            std::wstring_view(value) == L"native" && SetEvent(received.value) ? 0 : 1;
    }
    if (!primeWindowClaim() || !abandonedPrimeMutex()) { std::fputs("Prime-window claim regression.\n", stderr); return 1; }
    if (!observerInheritsNativeEnvironment()) return 1;
    if (!cliPipeNames()) { std::fputs("CLI pipe-name regression.\n", stderr); return 1; }
    const std::wstring root = LR"(C:\Users\Example User\AppData\Roaming\dev.flashpeek.windows\requests\)";
    const std::wstring id = L"01234567-89ab-4cde-8123-456789abcdef";
    const auto file = root + id + L"\\request.previewreq";
    const auto shell = root + L"windows\\" + id + L"\\request.previewreq";
    const auto cliRequest = root + L"cli\\" + id + L"\\request.previewreq";
    const auto shellV2 = root + L"windows\\v2\\" + id + L"\\request.previewreq";
    const auto cliV2 = root + L"cli\\v2\\" + id + L"\\request.previewreq";
    const auto managed = root + L"cli\\v2\\sessions\\" + id + L"\\request.previewreq";
    auto slash = shell;
    for (auto& c : slash) if (c == L'\\') c = L'/';
    const auto dismiss = std::wstring(dismissFlag);
    Request out{};
    const bool ok = parse(root, file, L"", 1, out) && out.path == file && !out.dismiss && !out.space &&
        parse(root, slash, L"", 1, out) && out.path == shell &&
        parse(root, dismiss + file, L"", 1, out) && out.dismiss && !out.space &&
        parse(root, dismiss + shell, L"--space", 2, out) && out.path == shell && out.dismiss && out.space &&
        parse(root, cliRequest, L"", 1, out) && out.path == cliRequest && !out.dismiss && !out.space &&
        parse(root, cliV2, L"", 1, out) && out.path == cliV2 && !out.dismiss && !out.space &&
        parse(root, managed, L"", 1, out) && out.path == managed && !out.dismiss &&
        !parse(root, root + L"cli\\v2\\sessions\\leases\\" + id + L"\\request.previewreq", L"", 1, out) &&
        parse(root, dismiss + shellV2, L"--space", 2, out) && out.path == shellV2 && out.dismiss && out.space &&
        !parse(root, root + L"v2\\" + id + L"\\request.previewreq", L"", 1, out) &&
        !parse(root, root + L"cli\\v3\\" + id + L"\\request.previewreq", L"", 1, out) &&
        !parse(root, root + L"cli\\windows\\" + id + L"\\request.previewreq", L"", 1, out) &&
        !parse(root, file, L"--space", 2, out) && !parse(root, dismiss + file, L"--unknown", 2, out) &&
        !parse(root, L"", L"", 0, out) && !parse(root, root + L"..\\" + id + L"\\request.previewreq", L"", 1, out) &&
        !parse(root, file + L":stream", L"", 1, out) &&
        !parse(root, L"D:\\elsewhere\\" + id + L"\\request.previewreq", L"", 1, out);
    if (!ok) return 1;
    if (!protocolArgument(file) || !protocolArgument(slash) || !protocolArgument(cliRequest) ||
        !protocolArgument(dismiss + shell) || !protocolArgument(L"D:\\foreign\\request.PREVIEWREQ") ||
        protocolArgument(L".\\file.previewreq") || protocolArgument(L"--version") || protocolArgument(L"D:\\file.txt") ||
        quoteArgument(L"a b\\") != L"\"a b\\\\\"" || quoteArgument(L"a\"b") != L"\"a\\\"b\"") return 1;
    if (!terminalMarkers() || !stagingJunctions(id) || !protocolChannels() ||
        standbyMs(L"") != 2500 || standbyMs(L"0") != 0 || standbyMs(L"125") != 125 ||
        standbyMs(L"-1") != 2500 || standbyMs(L"999999999999") != 5000) return 1;
    if (!visibleRouting(id)) { std::fputs("Visible routing regression.\n", stderr); return 1; }
    std::puts("Visible direct delivery: private desktop, exact receiver, state guards, intent and ACK passed.");
    if (!foregroundActivation()) { std::fputs("Foreground activation regression.\n", stderr); return 1; }
    std::puts("Launcher argument, staging scope, junction, instance channel and terminal marker tests passed.");
    std::puts("Foreground activation: readiness, pin retention, input fallback and focus departure passed.");
}
