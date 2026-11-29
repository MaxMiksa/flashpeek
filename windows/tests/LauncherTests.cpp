#define PREVIEW_LAUNCHER_TEST
#include "../launch/PreviewLauncher.cpp"
#include <algorithm>
#include <cstdio>
#include <winioctl.h>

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
    const bool isolated = old && current && SetPropW(old, L"nsh.app.dev.preview.windows", marker) &&
        SetPropW(current, runnerChannel, marker) && !compatibleRunner(old) && compatibleRunner(current);
    if (old) { RemovePropW(old, L"nsh.app.dev.preview.windows"); DestroyWindow(old); }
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

bool foregroundActivation() {
    const auto source = reinterpret_cast<HWND>(1), target = reinterpret_cast<HWND>(2), other = reinterpret_cast<HWND>(3);
    struct Window {
        preview_launch::ForegroundIntent intent;
        HWND foreground, target, other;
        std::string calls;
        bool pinned{}, canFocus{}, visible{true}, switchOnRaise{}, switchOnDenial{}, correctFlags{true};
        bool allowed() const { return visible && intent.permits(foreground, target); }
        bool topmost() const { return pinned; }
        bool position(HWND after, UINT flags) {
            correctFlags &= flags == (SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
            calls += after == HWND_TOPMOST ? 'T' : after == HWND_NOTOPMOST ? 'N' : '?';
            if (after == HWND_TOPMOST && switchOnRaise) switchAway();
            return true;
        }
        void bring() { calls += 'B'; }
        bool focus() {
            calls += 'F';
            if (switchOnDenial) switchAway();
            return canFocus;
        }
        void focusWithAttachedInput() { calls += 'A'; }
        void switchAway() { foreground = other; intent.observe(other, false); }
    };
    const auto fresh = [&] { return Window{{source}, source, target, other, {}}; };
    using preview_launch::raiseReadyWindow;
    auto cold = fresh();
    cold.visible = false;
    raiseReadyWindow(cold);
    if (!cold.calls.empty()) return false;
    cold.visible = cold.canFocus = true;
    raiseReadyWindow(cold);
    if (!cold.correctFlags || cold.calls != "TNBF") return false;

    auto pinned = fresh();
    pinned.pinned = true;
    pinned.foreground = target; // The runner may activate itself while showing.
    pinned.intent.observe(target, true);
    raiseReadyWindow(pinned);
    if (pinned.calls != "TBFA") return false;
    pinned.foreground = source;
    pinned.intent.observe(source, false);
    raiseReadyWindow(pinned);
    if (pinned.calls != "TBFA") return false;

    auto cancelled = fresh();
    cancelled.switchAway();
    cancelled.foreground = source; // Even switching away and back cancels the old handoff.
    raiseReadyWindow(cancelled);
    if (!cancelled.calls.empty()) return false;
    auto duringRaise = fresh();
    duringRaise.switchOnRaise = true;
    raiseReadyWindow(duringRaise);
    if (duringRaise.calls != "TN") return false;
    auto denied = fresh();
    raiseReadyWindow(denied);
    if (denied.calls != "TNBFA") return false;
    auto switched = fresh();
    switched.switchOnDenial = true;
    raiseReadyWindow(switched);
    return switched.calls == "TNBF";
}

int main() {
    const std::wstring root = LR"(C:\Users\Example User\AppData\Roaming\dev.preview.windows\requests\)";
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
    if (!foregroundActivation()) { std::fputs("Foreground activation regression.\n", stderr); return 1; }
    std::puts("Launcher argument, staging scope, junction, instance channel and terminal marker tests passed.");
    std::puts("Foreground activation: readiness, pin retention, input fallback and focus departure passed.");
}
