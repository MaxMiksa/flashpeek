#include "PreviewWindow.h"
#include "UiInput.h"
#include "../core/IpcChannel.h"
#include "../core/Updater.h"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <cwchar>
#include <psapi.h>
#include <shellapi.h>
#include <thread>
#include <utility>
#include <windowsx.h>

#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "psapi.lib")

namespace {
using namespace fp;
using namespace fp::ui;

constexpr UINT trayMessage = WM_APP + 1, gestureMessage = WM_APP + 2, pipeMessage = WM_APP + 3;
constexpr UINT primeMessage = WM_APP + 4, discardMessage = WM_APP + 5;
constexpr UINT_PTR trimTimer = 1, updateTimer = 2, viewTimer = 3;
constexpr wchar_t updateFeed[] = L"https://github.com/MaxMiksa/flashpeek/releases/latest/download/flashpeek-update.json";
#ifndef FLASHPEEK_NATIVE_VERSION
#define FLASHPEEK_NATIVE_VERSION L"0.3.1"
#endif
constexpr int clipboardHotkey = 1;
constexpr wchar_t trayClass[] = L"FlashPeek.Native.Tray";
constexpr wchar_t waitPrefix[] = L"Local\\FlashPeek.Native.Wait.";
constexpr std::string_view waitPrefixUtf8 = "Local\\FlashPeek.Native.Wait.";

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) noexcept : value_(value) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    operator HANDLE() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ && value_ != INVALID_HANDLE_VALUE; }
    void reset(HANDLE next = nullptr) noexcept {
        if (*this) CloseHandle(value_);
        value_ = next;
    }
private:
    HANDLE value_;
};

class Apartment {
public:
    ~Apartment() { if (initialized_) CoUninitialize(); }
    bool initialize() noexcept {
        if (!initialized_) initialized_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
        return initialized_;
    }
private:
    bool initialized_ = false;
};

std::wstring executable() {
    wchar_t shortPath[MAX_PATH]{};
    DWORD length = GetModuleFileNameW(nullptr, shortPath, ARRAYSIZE(shortPath));
    if (length && length < ARRAYSIZE(shortPath)) return {shortPath, length};
    std::wstring wide(32768, L'\0');
    length = GetModuleFileNameW(nullptr, wide.data(), static_cast<DWORD>(wide.size()));
    if (!length || length >= wide.size()) return {};
    wide.resize(length);
    return wide;
}

std::wstring absolutePath(const wchar_t* path) {
    wchar_t shortPath[1024]{};
    DWORD length = GetFullPathNameW(path, ARRAYSIZE(shortPath), shortPath, nullptr);
    if (!length || length > 32768) return {};
    if (length < ARRAYSIZE(shortPath)) return {shortPath, length};
    std::wstring wide(length, L'\0');
    length = GetFullPathNameW(path, static_cast<DWORD>(wide.size()), wide.data(), nullptr);
    if (!length || length >= wide.size()) return {};
    wide.resize(length);
    return wide;
}

void output(DWORD stream, std::string_view value) noexcept {
    if (value.empty()) return;
    HANDLE handle = GetStdHandle(stream);
    if (!handle || handle == INVALID_HANDLE_VALUE) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        handle = GetStdHandle(stream);
    }
    if (!handle || handle == INVALID_HANDLE_VALUE) return;
    while (!value.empty()) {
        DWORD written = 0;
        if (!WriteFile(handle, value.data(), static_cast<DWORD>(std::min<size_t>(value.size(), 65536)),
                       &written, nullptr) || written == 0) break;
        value.remove_prefix(written);
    }
}

PROCESS_MEMORY_COUNTERS_EX memory() noexcept {
    PROCESS_MEMORY_COUNTERS_EX sample{};
    sample.cb = sizeof(sample);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&sample), sizeof(sample));
    return sample;
}

std::string_view kindName(PreviewKind kind) noexcept {
    switch (kind) {
    case PreviewKind::Text: return "text";
    case PreviewKind::Image: return "image";
    case PreviewKind::Status: return "status";
    case PreviewKind::Markdown: return "markdown";
    case PreviewKind::Pdf: return "pdf";
    case PreviewKind::Video: return "video";
    case PreviewKind::Audio: return "audio";
    case PreviewKind::Folder: return "folder";
    case PreviewKind::Archive: return "archive";
    case PreviewKind::Office: return "office";
    case PreviewKind::Sqlite: return "sqlite";
    case PreviewKind::Notebook: return "notebook";
    case PreviewKind::Graphviz: return "graphviz";
    case PreviewKind::Table: return "table";
    case PreviewKind::None: default: return "none";
    }
}

std::string_view noticeName(NoticeKind notice) noexcept {
    switch (notice) {
    case NoticeKind::Unsupported: return "unsupported";
    case NoticeKind::Limit: return "limit";
    case NoticeKind::Failed: return "failed";
    case NoticeKind::None: default: return "none";
    }
}

void appendJsonString(std::string& out, std::string_view value) {
    out += '"';
    for (const unsigned char c : value) {
        if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) {
            char buf[8]{};
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else out += static_cast<char>(c);
    }
    out += '"';
}

std::string wideToUtf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), bytes, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(std::string_view text) {
    if (text.empty()) return {};
    const int chars = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (chars <= 0) return {};
    std::wstring out(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), chars);
    return out;
}

std::string trace(const StageTimings& values, int trial = 0, PROCESS_MEMORY_COUNTERS_EX before = {},
                  PROCESS_MEMORY_COUNTERS_EX after = {}, double commitUs = 0, double focusUs = 0,
                  PreviewKind kind = PreviewKind::None, NoticeKind notice = NoticeKind::None,
                  bool cacheHit = false, bool workerFailed = false,
                  std::string_view fixtureUtf8 = {}, std::string_view status = {}, UINT firstFrameBlits = 0) {
    std::string line = "{";
    const auto field = [&](std::string_view name, auto value) {
        if (line.size() > 1) line += ',';
        line += '"'; line += name; line += "\":";
        char digits[48]{};
        const auto result = std::to_chars(digits, digits + sizeof(digits), value);
        if (result.ec == std::errc{}) line.append(digits, result.ptr);
        else line += '0';
    };
    const auto textField = [&](std::string_view name, std::string_view value) {
        if (line.size() > 1) line += ',';
        line += '"'; line += name; line += "\":";
        appendJsonString(line, value);
    };
    const auto boolField = [&](std::string_view name, bool value) {
        if (line.size() > 1) line += ',';
        line += '"'; line += name; line += "\":";
        line += (value ? "true" : "false");
    };
    if (trial) field("trial", trial);
    if (!fixtureUtf8.empty()) textField("fixture", fixtureUtf8);
    if (!status.empty()) textField("status", status);
    field("inspectUs", values.inspectUs);
    field("decodeUs", values.decodeUs);
    field("layoutUs", values.layoutUs);
    field("paintUs", values.paintUs);
    field("totalReadyUs", values.totalReadyUs);
    if (firstFrameBlits) field("firstFrameBlits", firstFrameBlits);
    if (trial || kind != PreviewKind::None || !status.empty()) {
        textField("kind", kindName(kind));
        textField("notice", noticeName(notice));
        boolField("cacheHit", cacheHit);
        boolField("workerFailed", workerFailed);
    }
    if (trial) {
        field("windowCommitUs", commitUs);
        field("focusHandoffUs", focusUs);
        field("privateBytes", before.PrivateUsage);
        field("workingSetBytes", before.WorkingSetSize);
        field("postDismissPrivateBytes", after.PrivateUsage);
        field("postDismissWorkingSetBytes", after.WorkingSetSize);
    }
    line += "}\n";
    return line;
}

std::wstring residentMutex(const std::wstring& exe) {
    const auto pipe = buildCliPipeName(exe);
    const auto separator = pipe.find_last_of(L'\\');
    return separator == pipe.npos ? std::wstring{} : L"Local\\" + pipe.substr(separator + 1);
}

struct View {
    HWND root = nullptr, view = nullptr, focus = nullptr;
    bool operator==(const View&) const noexcept = default;
};

bool named(HWND hwnd, const wchar_t* expected) noexcept {
    wchar_t name[64]{};
    return GetClassNameW(hwnd, name, ARRAYSIZE(name)) && wcscmp(name, expected) == 0;
}

bool explorerOwns(HWND hwnd) noexcept {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    const Handle process(pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr);
    if (!process) return false;
    wchar_t image[MAX_PATH]{}, expected[MAX_PATH]{};
    DWORD length = ARRAYSIZE(image);
    const UINT dirLength = GetSystemWindowsDirectoryW(expected, ARRAYSIZE(expected));
    if (!dirLength || dirLength + 14 >= ARRAYSIZE(expected) ||
        !QueryFullProcessImageNameW(process, 0, image, &length)) return false;
    wcscat_s(expected, expected[dirLength - 1] == L'\\' ? L"explorer.exe" : L"\\explorer.exe");
    return CompareStringOrdinal(image, static_cast<int>(length), expected, -1, TRUE) == CSTR_EQUAL;
}

bool captureView(View& result, bool verifyOwner = false) noexcept {
    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    if (!GetGUIThreadInfo(0, &gui) || !gui.hwndFocus || gui.hwndCapture || gui.hwndCaret ||
        (gui.flags & (GUI_INMENUMODE | GUI_INMOVESIZE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)))
        return false;
    const HWND root = GetAncestor(gui.hwndFocus, GA_ROOT);
    if (!root || root != GetForegroundWindow() || !IsWindowEnabled(root) || IsIconic(root) ||
        !(named(root, L"CabinetWClass") || named(root, L"ExploreWClass") ||
          named(root, L"Progman") || named(root, L"WorkerW"))) return false;
    // The focused control must be inside the actual item view, not the
    // breadcrumb, search, rename edit or a common dialog.
    if (!(named(gui.hwndFocus, L"DirectUIHWND") || named(gui.hwndFocus, L"SysListView32") ||
          named(gui.hwndFocus, L"SHELLDLL_DefView"))) return false;
    for (HWND parent = gui.hwndFocus; parent && parent != root; parent = GetParent(parent)) {
        if (!named(parent, L"SHELLDLL_DefView")) continue;
        if (verifyOwner && !explorerOwns(root)) return false;
        result = {root, parent, gui.hwndFocus};
        return true;
    }
    return false;
}

bool sameView(const View& view) noexcept {
    View current{};
    return captureView(current) && current == view;
}

bool modifiers() noexcept {
    return GetAsyncKeyState(VK_CONTROL) < 0 || GetAsyncKeyState(VK_SHIFT) < 0 ||
           GetAsyncKeyState(VK_MENU) < 0 || GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0;
}

HICON eyeIcon() noexcept {
    DWORD light = 0, bytes = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes);
    return static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(light ? 2 : 1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
}

bool pump(MSG& message) {
    const int result = GetMessageW(&message, nullptr, 0, 0);
    if (result <= 0) return false;
    TranslateMessage(&message);
    DispatchMessageW(&message);
    return true;
}

class Resident {
public:
    Resident() : preview_([this](uint64_t generation) {
        origin_.store(nullptr);
        finishWait(generation);
    }) {}
    ~Resident() {
        discardSpace();
        stopForegroundHook();
        stopPipe();
        finishWait(waitGeneration_);
        if (hookThread_) {
            PostThreadMessageW(hookThreadId_, WM_QUIT, 0, 0);
            WaitForSingleObject(hookThread_, INFINITE);
        }
        self_ = nullptr;
        if (window_) {
            if (clipboardHotkeyRegistered_) UnregisterHotKey(window_, clipboardHotkey);
            if (trayAdded_) {
                auto data = iconData();
                Shell_NotifyIconW(NIM_DELETE, &data);
            }
            DestroyWindow(window_);
        }
        if (trayIcon_) DestroyIcon(trayIcon_);
    }

    int run(const std::wstring& exe, DevPreviewOptions dev) {
        const auto mutexName = residentMutex(exe);
        if (mutexName.empty()) return 1;
        const Handle instance(CreateMutexW(nullptr, FALSE, mutexName.c_str()));
        const DWORD mutexError = GetLastError();
        if (!instance) return 1;
        if (mutexError == ERROR_ALREADY_EXISTS) return 0;
        if (dev.enabled()) preview_.enableDevPreview(std::move(dev));

        WNDCLASSW wc{};
        wc.lpfnWndProc = procedure;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = trayClass;
        if (!RegisterClassW(&wc)) return 1;
        self_ = this;
        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW, trayClass, mutexName.c_str(), WS_POPUP,
                                   0, 0, 0, 0, nullptr, nullptr, wc.hInstance, this);
        if (!window_) return 1;
        hookStart_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!hookStart_) return 1;
        hookThread_.reset(CreateThread(nullptr, 128 * 1024, listenKeyboard, this, STACK_SIZE_PARAM_IS_A_RESERVATION,
                                       &hookThreadId_));
        if (!hookThread_ || WaitForSingleObject(hookStart_, INFINITE) != WAIT_OBJECT_0 || !hookInstalled_.load())
            return 1;
        hookStart_.reset();
        if (!pipe_.start(exe, [this](const CliRequest& request) { return dispatch(request); })) return 1;
        clipboardHotkeyRegistered_ = RegisterHotKey(window_, clipboardHotkey,
            MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'V') != FALSE;
        updateIcon();
        applyResidencyMode(loadResidencyMode(), false);
        if (residencyMode_ != ResidencyMode::Instant && !preview_.smartWarm()) {
            if (residencyMode_ == ResidencyMode::LowMemory) D2DContext::trimWorkingSet();
            SetTimer(window_, trimTimer, 750, nullptr);
        }
        MSG message{};
        while (pump(message)) {
            // Trim after returning from the window procedure, just before blocking.
            if (std::exchange(trimPending_, false) && !preview_.visible() && !preview_.smartWarm() &&
                residencyMode_ != ResidencyMode::Instant) D2DContext::trimWorkingSet();
        }
        // Keep the single-instance marker alive until the pipe has stopped.
        stopPipe();
        return message.message == WM_QUIT ? static_cast<int>(message.wParam) : 1;
    }

private:
    struct Pending {
        const CliRequest& request;
        Handle ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
        CliResponse response{};
    };
    struct Gesture { View view; DWORD key = 0, scan = 0; UINT_PTR serial = 0; };
    struct UpdateCheck { UpdateResult result; std::atomic_bool done = false; };
    inline static Resident* self_ = nullptr;

    CliResponse dispatch(const CliRequest& request) {
        Pending call{request};
        if (!call.ready) return {1, {}, "Could not queue preview.\n", {}};
        AcquireSRWLockExclusive(&gate_);
        const bool accepted = !stopping_ && PostMessageW(window_, pipeMessage, 0, 0);
        if (accepted) pending_ = &call;
        ReleaseSRWLockExclusive(&gate_);
        if (!accepted) return {1, {}, "FlashPeek is shutting down.\n", {}};
        WaitForSingleObject(call.ready, INFINITE);
        return std::move(call.response);
    }

    void stopPipe() noexcept {
        AcquireSRWLockExclusive(&gate_);
        stopping_ = true;
        auto* call = pending_;
        pending_ = nullptr;
        if (call) {
            call->response.exitCode = 1;
            SetEvent(call->ready);
        }
        ReleaseSRWLockExclusive(&gate_);
        pipe_.stop();
    }

    void service() {
        AcquireSRWLockExclusive(&gate_);
        auto* call = pending_;
        pending_ = nullptr;
        ReleaseSRWLockExclusive(&gate_);
        if (!call) return;
        struct Signal { HANDLE ready; ~Signal() { SetEvent(ready); } } done{call->ready};
        auto& reply = call->response;
        reply.exitCode = 1;
        const auto& request = call->request;
        if (request.close) {
            if (preview_.hideWindow()) { reply.exitCode = 0; origin_.store(nullptr); }
            else reply.stderrText = "Save or discard the unsaved draft before closing.\n";
            return;
        }
        if (request.newWindow || request.path.empty() || !apartment_.initialize()) {
            reply.stderrText = "Invalid resident preview request.\n";
            return;
        }
        const auto result = preview_.showDocument(request.path, request.readOnly, request.foregroundHwnd);
        if (result == OpenResult::Opened) {
            origin_.store(nullptr);
            if (request.benchTrace && !preview_.waitForContent()) {
                reply.stderrText = "The preview closed or changed before the first content frame.\n";
                return;
            }
            reply.timings = preview_.timings();
            // Use the existing variable-length payload, not the fixed v1 timings header.
            if (request.benchTrace && !request.wait)
                reply.stdoutText = trace(reply.timings, 0, {}, {}, 0, 0, preview_.previewKind(), preview_.noticeKind(),
                                         preview_.cacheHit(), preview_.workerFailed(), {}, {}, preview_.firstFrameBlits());
            if (request.wait && !waitName(reply.stdoutText)) {
                reply.stderrText = "Could not wait for the preview to close.\n";
                return;
            }
            reply.exitCode = 0;
        } else {
            reply.stderrText = result == OpenResult::Blocked ? "Save or discard the unsaved draft before switching.\n"
                                                            : "Could not show the preview.\n";
        }
    }

    // Do not hold the serial named-pipe server hostage to --wait; the client
    // waits on a per-window event and the pipe stays free for --close.
    bool waitName(std::string& token) {
        if (!waitEvent_) {
            GUID id{};
            wchar_t suffix[40]{};
            if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, ARRAYSIZE(suffix))) return false;
            waitName_ = std::wstring(waitPrefix) + suffix;
            waitEvent_.reset(CreateEventW(nullptr, TRUE, FALSE, waitName_.c_str()));
            if (!waitEvent_ || GetLastError() == ERROR_ALREADY_EXISTS) {
                waitEvent_.reset();
                return false;
            }
            waitGeneration_ = preview_.generation();
        }
        token.clear();
        token.reserve(waitName_.size());
        for (wchar_t c : waitName_) token.push_back(static_cast<char>(c));
        return true;
    }

    void finishWait(uint64_t generation) noexcept {
        if (waitEvent_ && generation == waitGeneration_) {
            SetEvent(waitEvent_);
            waitEvent_.reset();
            waitName_.clear();
        }
    }

    NOTIFYICONDATAW iconData() const noexcept {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window_;
        data.uID = 1;
        data.uCallbackMessage = trayMessage;
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        data.hIcon = trayIcon_ ? trayIcon_ : LoadIconW(nullptr, IDI_APPLICATION);
        wcscpy_s(data.szTip, L"FlashPeek");
        return data;
    }

    void updateNotice(std::wstring_view text, DWORD icon = NIIF_INFO) {
        auto data = iconData();
        data.uFlags = NIF_INFO;
        wcscpy_s(data.szInfoTitle, L"FlashPeek");
        const auto count = std::min(text.size(), std::size(data.szInfo) - 1);
        std::copy_n(text.data(), count, data.szInfo);
        data.dwInfoFlags = icon;
        if (!trayAdded_ || !Shell_NotifyIconW(NIM_MODIFY, &data))
            MessageBoxW(window_, data.szInfo, data.szInfoTitle, MB_OK |
                (icon == NIIF_WARNING ? MB_ICONWARNING : MB_ICONINFORMATION));
    }

    void startUpdateCheck() {
        if (updateCheck_) return;
        const bool zh = isChineseLocale();
        auto pending = std::make_shared<UpdateCheck>();
        if (SetTimer(window_, updateTimer, 200, nullptr)) {
            try {
                std::thread([pending] {
                    try { pending->result = checkForUpdate(updateFeed, FLASHPEEK_NATIVE_VERSION); }
                    catch (...) { pending->result.status = UpdateStatus::NetworkError; }
                    pending->done.store(true, std::memory_order_release);
                }).detach();
                updateCheck_ = std::move(pending);
                return;
            } catch (...) { KillTimer(window_, updateTimer); }
        }
        updateNotice(zh ? L"无法开始检查更新。" : L"Could not start the update check.", NIIF_WARNING);
    }

    void pollUpdateCheck() {
        if (!updateCheck_ || !updateCheck_->done.load(std::memory_order_acquire)) return;
        KillTimer(window_, updateTimer);
        const auto check = std::exchange(updateCheck_, {});
        const bool zh = isChineseLocale();
        if (check->result.status == UpdateStatus::Available)
            updateNotice((zh ? L"发现新版本：" : L"An update is available: ") + check->result.version);
        else if (check->result.status == UpdateStatus::UpToDate)
            updateNotice(zh ? L"已是最新版本。" : L"FlashPeek is up to date.");
        else updateNotice(zh ? L"暂时无法检查更新，请稍后重试。" :
                               L"Could not check for updates. Try again later.", NIIF_WARNING);
        if (!preview_.visible() && !preview_.smartWarm() && residencyMode_ != ResidencyMode::Instant) D2DContext::trimWorkingSet();
    }

    void updateIcon() noexcept {
        const auto next = eyeIcon();
        const auto old = trayIcon_;
        trayIcon_ = next;
        auto data = iconData();
        if (trayAdded_ && !Shell_NotifyIconW(NIM_MODIFY, &data)) trayAdded_ = false;
        if (!trayAdded_ && Shell_NotifyIconW(NIM_ADD, &data)) {
            trayAdded_ = true;
            data.uVersion = NOTIFYICON_VERSION_4;
            version4_ = Shell_NotifyIconW(NIM_SETVERSION, &data) != FALSE;
        }
        if (old) DestroyIcon(old);
    }

    void menu(POINT point) {
        if (menuActive_) return;
        const auto items = CreatePopupMenu();
        if (!items) return;
        const bool zh = isChineseLocale();
        if (preview_.visible()) AppendMenuW(items, MF_STRING, 1, zh ? L"关闭预览" : L"Close preview");
        AppendMenuW(items, MF_STRING, 3, clipboardHotkeyRegistered_
            ? (zh ? L"预览剪贴板\tCtrl+Alt+V" : L"Preview Clipboard\tCtrl+Alt+V")
            : (zh ? L"预览剪贴板" : L"Preview Clipboard"));
        AppendMenuW(items, updateCheck_ ? MF_STRING | MF_GRAYED : MF_STRING, 4, updateCheck_
            ? (zh ? L"正在检查更新…" : L"Checking for updates…")
            : (zh ? L"检查更新" : L"Check for updates"));
        AppendMenuW(items, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(items, MF_STRING | (residencyMode_ == ResidencyMode::Smart ? MF_CHECKED : 0), 10,
            zh ? L"智能模式（推荐）" : L"Smart mode (Recommended)");
        AppendMenuW(items, MF_STRING | (residencyMode_ == ResidencyMode::Instant ? MF_CHECKED : 0), 11,
            zh ? L"极速模式" : L"Instant mode");
        AppendMenuW(items, MF_STRING | (residencyMode_ == ResidencyMode::LowMemory ? MF_CHECKED : 0), 12,
            zh ? L"省内存模式" : L"Low-memory mode");
        AppendMenuW(items, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(items, MF_STRING, 2, zh ? L"退出 FlashPeek" : L"Exit FlashPeek");
        const HWND anchor = GetForegroundWindow();
        menuActive_ = true;
        SetForegroundWindow(window_);
        const UINT choice = static_cast<UINT>(TrackPopupMenuEx(items, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                     point.x, point.y, window_, nullptr));
        menuActive_ = false;
        DestroyMenu(items);
        PostMessageW(window_, WM_NULL, 0, 0);
        if (choice == 1) preview_.hideWindow();
        else if (choice == 2) PostMessageW(window_, WM_CLOSE, 0, 0);
        else if (choice == 4) startUpdateCheck();
        else if (choice == 10) applyResidencyMode(ResidencyMode::Smart, true);
        else if (choice == 11) applyResidencyMode(ResidencyMode::Instant, true);
        else if (choice == 12) applyResidencyMode(ResidencyMode::LowMemory, true);
        else if (choice == 3) {
            const auto foreground = GetForegroundWindow();
            if (!foreground || foreground == window_ || foreground == anchor) {
                if (anchor && anchor != window_) SetForegroundWindow(anchor);
                clipboardPreview(GetForegroundWindow() == window_ ? window_ : anchor);
            }
        }
    }

    void clipboardPreview(HWND anchor) {
        if (apartment_.initialize() && preview_.showClipboard(anchor) == OpenResult::Opened)
            origin_.store(nullptr);
    }

    struct HeldSpace {
        UINT_PTR serial = 0;
        std::shared_ptr<ExplorerViewHint> hint;
    } heldSpace_;
    bool priming_ = false, deferredGesture_ = false;
    // STA only. Cache the Shell view, never its items or paths. Take a local
    // reference across COM calls because they may dispatch foreground events.
    std::shared_ptr<ExplorerViewHint> lastView_;
    ULONGLONG viewUntil_ = 0;
    bool readSelection(const View& view, ExplorerSelectionSnapshot& items, HeldSpace& pending) {
        auto hint = pending.hint;
        if (!hint && residencyMode_ == ResidencyMode::Smart && GetTickCount64() < viewUntil_)
            hint = lastView_;
        if (!captureExplorerSelection(view.root, view.view, items, &hint)) {
            lastView_.reset();
            return false;
        }
        pending.hint = hint;
        if (residencyMode_ == ResidencyMode::Smart && sameView(view)) {
            lastView_ = std::move(hint);
            viewUntil_ = GetTickCount64() + 10000;
            if (!SetTimer(window_, viewTimer, 10000, nullptr)) lastView_.reset();
        }
        return true;
    }

    void discardSpace() {
        heldSpace_ = {};
        preview_.cancelPeek();
    }

    void primeSpace(UINT_PTR serial) {
        if (!serial || holding_.load() != serial || priming_ || preview_.visible()) return;
        // Document preparation pumps messages. Never issue a second open from
        // a nested key-up; dispatch it as soon as the first job unwinds.
        priming_ = true;
        struct Finish {
            Resident& owner;
            ~Finish() {
                owner.priming_ = false;
                if (std::exchange(owner.deferredGesture_, false))
                    PostMessageW(owner.window_, gestureMessage, 0, 0);
            }
        } finish{*this};
        View view{};
        ExplorerSelectionSnapshot initial;
        HeldSpace pending{serial};
        if (!captureView(view, true) || view.view != pressedView_.load() ||
            modifiers() || !apartment_.initialize() ||
            !readSelection(view, initial, pending) ||
            initial.paths.size() != 1 || !sameView(view) || modifiers()) return;
        if (holding_.load() != serial) {
            // A short tap can finish while Shell is resolving its view. Pass
            // the view (never the paths) to the matching queued key-up only.
            AcquireSRWLockShared(&hookGate_);
            const bool released = queued_.serial == serial && queued_.key == VK_SPACE;
            ReleaseSRWLockShared(&hookGate_);
            if (released) heldSpace_ = std::move(pending);
            return;
        }
        const auto path = initial.paths.front();
        heldSpace_ = std::move(pending);
        if (preview_.peek(path, view.root, std::move(initial)) == OpenResult::Opened &&
            (heldSpace_.serial != serial || !sameView(view) || modifiers())) discardSpace();
    }

    void gesture() {
        if (priming_) { deferredGesture_ = true; return; }
        AcquireSRWLockExclusive(&hookGate_);
        const auto captured = queued_;
        queued_ = {};
        ReleaseSRWLockExclusive(&hookGate_);
        HeldSpace pending;
        if (heldSpace_.serial == captured.serial) pending = std::exchange(heldSpace_, {});
        // Cancel a provisional window on every early return, including a
        // changed selection, a lost foreground or a failed Shell query.
        struct Rollback {
            PreviewWindow* preview;
            ~Rollback() { if (preview) preview->cancelPeek(); }
        } rollback{pending.serial ? &preview_ : nullptr};
        if (!captured.key || !sameView(captured.view) || modifiers()) return;
        if (captured.key == VK_ESCAPE) {
            if (preview_.visible() && origin_.load() == captured.view.view) preview_.hideWindow(false);
            return;
        }
        ExplorerSelectionSnapshot selection;
        bool replay = true;
        if (apartment_.initialize() &&
            readSelection(captured.view, selection, pending) && !selection.paths.empty()) {
            if (!sameView(captured.view) || modifiers()) return;
            const int index = std::clamp(selection.focusedIndex, 0, static_cast<int>(selection.paths.size()) - 1);
            const auto path = selection.paths[static_cast<size_t>(index)];
            if (pending.serial) {
                if (selection.paths.size() == 1 && preview_.confirmPeek(captured.view.root, path)) {
                    origin_.store(captured.view.view);
                    return;
                }
                preview_.cancelPeek();
            }
            if (openHtmlInBrowser(path)) return;
            const auto result = preview_.showDocument(path, false, captured.view.root, std::move(selection));
            if (result == OpenResult::Opened) origin_.store(captured.view.view);
            replay = result == OpenResult::Failed;
        }
        if (replay && sameView(captured.view) && !modifiers()) {
            const LPARAM downDetail = static_cast<LPARAM>(1ul | ((captured.scan & 0xffu) << 16));
            PostMessageW(captured.view.focus, WM_KEYDOWN, VK_SPACE, downDetail);
            PostMessageW(captured.view.focus, WM_KEYUP, VK_SPACE, downDetail | 0xc0000000ul);
        }
    }

    static DWORD WINAPI listenKeyboard(void* pointer) noexcept {
        auto& self = *static_cast<Resident*>(pointer);
        MSG message{};
        PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        self.spaceHeld_ = GetAsyncKeyState(VK_SPACE) < 0;
        self.escapeHeld_ = GetAsyncKeyState(VK_ESCAPE) < 0;
        const HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard, GetModuleHandleW(nullptr), 0);
        self.hookInstalled_.store(hook != nullptr);
        SetEvent(self.hookStart_);
        if (hook) {
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {}
            UnhookWindowsHookEx(hook);
        }
        return 0;
    }

    void cancelPress() noexcept {
        if (const auto serial = holding_.exchange(0)) PostMessageW(window_, discardMessage, serial, 0);
        captured_ = {};
    }

    static LRESULT CALLBACK keyboard(int code, WPARAM msg, LPARAM param) noexcept {
        if (code != HC_ACTION || !self_) return CallNextHookEx(nullptr, code, msg, param);
        auto& self = *self_;
        const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(param);
        if ((key.flags & LLKHF_INJECTED) != 0)
            return CallNextHookEx(nullptr, code, msg, param);
        const bool isDown = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        const bool isUp = msg == WM_KEYUP || msg == WM_SYSKEYUP;
        if (key.vkCode == VK_SPACE || key.vkCode == VK_ESCAPE) {
            bool& held = key.vkCode == VK_SPACE ? self.spaceHeld_ : self.escapeHeld_;
            if (isDown) {
                const bool first = !held;
                held = true;
                View target{};
                if (first && !modifiers() && !(key.flags & LLKHF_ALTDOWN) &&
                    captureView(target, true) && (key.vkCode == VK_SPACE ||
                    target.view == self.origin_.load())) {
                    self.cancelPress();
                    self.captured_ = {target, key.vkCode, key.scanCode, ++self.pressSerial_};
                    if (key.vkCode == VK_SPACE) {
                        self.pressedView_.store(target.view);
                        self.holding_.store(self.pressSerial_);
                        PostMessageW(self.window_, primeMessage, self.pressSerial_, 0);
                    }
                    return 1;
                }
                if (self.captured_.key == key.vkCode && sameView(self.captured_.view) && !modifiers()) return 1;
                if (self.captured_.key == key.vkCode) self.cancelPress();
            } else if (isUp) {
                held = false;
                if (self.captured_.key == key.vkCode) {
                    const auto captured = self.captured_;
                    self.holding_.store(0);
                    self.captured_ = {};
                    if (!modifiers() && !(key.flags & LLKHF_ALTDOWN) && sameView(captured.view)) {
                        AcquireSRWLockExclusive(&self.hookGate_);
                        const bool posted = !self.queued_.key && PostMessageW(self.window_, gestureMessage, 0, 0);
                        if (posted) self.queued_ = captured;
                        ReleaseSRWLockExclusive(&self.hookGate_);
                        if (posted) return 1;
                    }
                    PostMessageW(self.window_, discardMessage, captured.serial, 0);
                }
            }
        } else if (isDown && self.captured_.key) {
            self.cancelPress();
        }
        return CallNextHookEx(nullptr, code, msg, param);
    }

    static LRESULT CALLBACK procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) try {
        if (msg == WM_NCCREATE) {
            const auto self = static_cast<Resident*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
            self->window_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        const auto self = reinterpret_cast<Resident*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        if (self->taskbarCreated_ && msg == self->taskbarCreated_) {
            self->trayAdded_ = false;
            self->updateIcon();
            return 0;
        }
        switch (msg) {
        case primeMessage:
            self->primeSpace(wp);
            return 0;
        case discardMessage:
            if (self->heldSpace_.serial == wp) self->discardSpace();
            return 0;
        case WM_HOTKEY:
            if (wp == clipboardHotkey) self->clipboardPreview(GetForegroundWindow());
            return 0;
        case trayMessage:
            if (self->version4_ ? LOWORD(lp) == WM_CONTEXTMENU : lp == WM_RBUTTONUP) {
                POINT p{GET_X_LPARAM(wp), GET_Y_LPARAM(wp)};
                if (!self->version4_ || (p.x == -1 && p.y == -1)) GetCursorPos(&p);
                self->menu(p);
            }
            return 0;
        case WM_TIMER:
            if (wp == trimTimer) {
                KillTimer(hwnd, trimTimer);
                self->trimPending_ = true;
            } else if (wp == viewTimer && GetTickCount64() >= self->viewUntil_) {
                KillTimer(hwnd, viewTimer);
                self->lastView_.reset();
            } else if (wp == updateTimer) self->pollUpdateCheck();
            return 0;
        case WM_SETTINGCHANGE: case WM_THEMECHANGED:
            if (self->preview_.visible()) self->preview_.syncTheme();
            self->updateIcon();
            return 0;
        case WM_CLOSE:
            if (self->preview_.hideWindow()) PostQuitMessage(0);
            return 0;
        case gestureMessage: self->gesture(); return 0;
        case pipeMessage: self->service(); return 0;
        default: return DefWindowProcW(hwnd, msg, wp, lp);
        }
    } catch (...) {
        return 0;
    }

    static ResidencyMode loadResidencyMode() noexcept {
        DWORD value = 0, bytes = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\FlashPeek", L"ResidencyMode",
                         RRF_RT_REG_DWORD, nullptr, &value, &bytes) == ERROR_SUCCESS && value <= 2)
            return static_cast<ResidencyMode>(value);
        return ResidencyMode::Smart;
    }

    static void saveResidencyMode(ResidencyMode mode) noexcept {
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\FlashPeek", 0, nullptr, 0, KEY_SET_VALUE,
                            nullptr, &key, nullptr) == ERROR_SUCCESS) {
            const DWORD value = static_cast<DWORD>(mode);
            RegSetValueExW(key, L"ResidencyMode", 0, REG_DWORD,
                           reinterpret_cast<const BYTE*>(&value), sizeof(value));
            RegCloseKey(key);
        }
    }

    static bool isExplorerOrDesktop(HWND hwnd) noexcept {
        if (!hwnd) return false;
        const HWND root = GetAncestor(hwnd, GA_ROOT);
        wchar_t cls[64]{};
        if (!GetClassNameW(root ? root : hwnd, cls, ARRAYSIZE(cls))) return false;
        return wcscmp(cls, L"CabinetWClass") == 0 || wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0;
    }

    static void CALLBACK onForeground(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD) {
        if (!self_ || self_->residencyMode_ != ResidencyMode::Smart || self_->preview_.visible()) return;
        const bool warm = isExplorerOrDesktop(hwnd);
        if (!warm) { self_->lastView_.reset(); self_->discardSpace(); }
        if (warm == self_->preview_.smartWarm()) return;
        if (warm) self_->preview_.prewarmSmart();
        else self_->preview_.trimIdle();
    }

    void stopForegroundHook() noexcept {
        if (foregroundHook_) {
            UnhookWinEvent(foregroundHook_);
            foregroundHook_ = nullptr;
        }
    }

    void applyResidencyMode(ResidencyMode mode, bool persist) {
        lastView_.reset();
        residencyMode_ = mode;
        if (persist) saveResidencyMode(mode);
        preview_.setResidencyMode(mode);
        if (mode == ResidencyMode::Smart) {
            if (!foregroundHook_) {
                foregroundHook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                    onForeground, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            }
            if (!preview_.visible() && isExplorerOrDesktop(GetForegroundWindow())) preview_.prewarmSmart();
        } else {
            stopForegroundHook();
        }
    }

    Apartment apartment_;
    PreviewWindow preview_;
    std::shared_ptr<UpdateCheck> updateCheck_;
    CliPipeServer pipe_;
    SRWLOCK gate_ = SRWLOCK_INIT;
    Pending* pending_ = nullptr;
    bool stopping_ = false, trimPending_ = false;
    Handle waitEvent_;
    std::wstring waitName_;
    uint64_t waitGeneration_ = 0;
    HWND window_ = nullptr;
    HWINEVENTHOOK foregroundHook_ = nullptr;
    ResidencyMode residencyMode_ = ResidencyMode::Smart;
    std::atomic<HWND> origin_ = nullptr;
    std::atomic<bool> hookInstalled_ = false;
    Handle hookStart_, hookThread_;
    DWORD hookThreadId_ = 0;
    SRWLOCK hookGate_ = SRWLOCK_INIT;
    HICON trayIcon_ = nullptr;
    UINT taskbarCreated_ = 0;
    bool trayAdded_ = false, version4_ = false, menuActive_ = false, clipboardHotkeyRegistered_ = false;
    bool spaceHeld_ = false, escapeHeld_ = false;
    UINT_PTR pressSerial_ = 0;
    std::atomic<HWND> pressedView_ = nullptr;
    std::atomic<UINT_PTR> holding_ = 0;
    Gesture captured_, queued_;
};

int usage(bool error) {
    output(error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE,
           "FlashPeek [--resident | --tray]\n"
           "FlashPeek [--wait] [--new-window] --clipboard\n"
           "FlashPeek [--wait] [--new-window] [--read-only] [--bench-trace] <path>\n"
#ifdef FLASHPEEK_ENABLE_DEV_PREVIEW
           "FlashPeek [--dev-tokens <file>] [--mockup <image> [--mockup-alpha <0..100>]] <path>\n"
#endif
           "FlashPeek --close\n"
           "FlashPeek --bench-warm <path> [trials]\n"
           "FlashPeek --bench-sequence <manifest>\n");
    return error ? 2 : 0;
}

bool residentPresent(const std::wstring& name) {
    if (name.empty()) return false;
    const Handle existing(OpenMutexW(SYNCHRONIZE, FALSE, name.c_str()));
    return static_cast<bool>(existing);
}

bool sameExecutable(HWND window, const std::wstring& exe) {
    if (!window || !IsWindowVisible(window) || !named(window, previewClass)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    const Handle process(pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr);
    if (!process) return false;
    std::wstring image(exe.size() + 1, L'\0');
    DWORD length = static_cast<DWORD>(image.size());
    return QueryFullProcessImageNameW(process, 0, image.data(), &length) &&
           CompareStringOrdinal(image.data(), static_cast<int>(length), exe.c_str(), -1, TRUE) == CSTR_EQUAL;
}

int closeStandalone(const std::wstring& exe, HWND foreground) {
    HWND target = sameExecutable(foreground, exe) ? foreground : nullptr;
    for (HWND candidate = nullptr; !target;) {
        candidate = FindWindowExW(nullptr, candidate, previewClass, nullptr);
        if (!candidate) break;
        if (sameExecutable(candidate, exe)) target = candidate;
    }
    if (!target) return 0;
    DWORD_PTR accepted = 0;
    if (SendMessageTimeoutW(target, closePreviewMessage, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 3000, &accepted) &&
        accepted) return 0;
    output(STD_ERROR_HANDLE, "Could not close the preview. Save or discard any unsaved draft.\n");
    return 1;
}

int dismissHost(const std::wstring& exe, const std::wstring& path, bool space) {
    const auto request = readHostProtocolRequest(path);
    if (request.status != HostRequestStatus::Accepted) return 1;
    COPYDATASTRUCT data{dismissHostData + (space ? 0u : 1u),
        static_cast<DWORD>(request.requestPath.size() * sizeof(wchar_t)),
        const_cast<wchar_t*>(request.requestPath.data())};
    for (HWND target = nullptr; (target = FindWindowExW(nullptr, target, previewClass, nullptr));) {
        if (!sameExecutable(target, exe)) continue;
        DWORD_PTR handled = 0;
        if (SendMessageTimeoutW(target, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data),
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &handled) && handled) break;
    }
    return 0;
}

int waitForClose(std::string_view token) {
    if (!token.starts_with(waitPrefixUtf8) || token.size() != waitPrefixUtf8.size() + 38 ||
        token[waitPrefixUtf8.size()] != '{' || token.back() != '}') return 1;
    const std::wstring name(token.begin(), token.end());
    const Handle closing(OpenEventW(SYNCHRONIZE, FALSE, name.c_str()));
    if (!closing) return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : 1;
    return WaitForSingleObject(closing, INFINITE) == WAIT_OBJECT_0 ? 0 : 1;
}

int cli(const std::wstring& exe, const CliRequest& request, LONGLONG started, DevPreviewOptions dev) {
    if (!request.wait && !request.benchTrace && !dev.enabled() && !isHostRequest(request.path) &&
        openHtmlInBrowser(request.path)) return 0;
    if (isHostRequest(request.path)) {
        // A preparing request owns no window or resident UI thread. Wait here
        // for the atomic manifest replacement or cancellation before dispatch.
        const auto deadline = GetTickCount64() + 10000;
        auto read = probeHostManifest(request.path);
        while (read == HostRequestStatus::Preparing && GetTickCount64() < deadline) {
            Sleep(20);
            read = probeHostManifest(request.path);
        }
        if (read == HostRequestStatus::Cancelled) return 0;
        if (read != HostRequestStatus::Accepted) {
            writeHostProtocolMarker(request.path, HostMarker::Failed);
            return 1;
        }
    }
    if (!request.newWindow && !dev.enabled()) {
        CliResponse reply;
        // Grant the matching resident foreground rights when invoked from the
        // foreground shell. Win32 ignores the grant if we're not entitled.
        const auto name = residentMutex(exe);
        if (const HWND tray = FindWindowW(trayClass, name.c_str())) {
            DWORD pid = 0;
            if (GetWindowThreadProcessId(tray, &pid) && pid) AllowSetForegroundWindow(pid);
        }
        if (sendCliPipeRequest(exe, request, reply, 15000)) {
            output(STD_ERROR_HANDLE, reply.stderrText);
            if (reply.exitCode == 0 && request.benchTrace && !request.close && (request.wait || reply.stdoutText.empty()))
                output(STD_OUTPUT_HANDLE, trace(reply.timings));
            if (reply.exitCode == 0 && request.wait && !request.close) return waitForClose(reply.stdoutText);
            output(STD_OUTPUT_HANDLE, reply.stdoutText);
            return reply.exitCode;
        }
        if (residentPresent(name)) {
            output(STD_ERROR_HANDLE, "Could not contact the running FlashPeek instance.\n");
            return 1;
        }
    }
    if (request.close) return closeStandalone(exe, request.foregroundHwnd);

    PreviewWindow preview;
    if (dev.enabled()) preview.enableDevPreview(std::move(dev));
    const auto result = preview.showDocument(request.path, request.readOnly, request.foregroundHwnd, {}, started);
    if (result != OpenResult::Opened) {
        output(STD_ERROR_HANDLE, "Could not show the preview.\n");
        return 1;
    }
    if (request.benchTrace) {
        if (!preview.waitForContent()) {
            output(STD_ERROR_HANDLE, "The preview closed or changed before the first content frame.\n");
            return 1;
        }
        output(STD_OUTPUT_HANDLE, trace(preview.timings(), 0, {}, {}, 0, 0, preview.previewKind(), preview.noticeKind(),
                                        preview.cacheHit(), preview.workerFailed(), {}, {}, preview.firstFrameBlits()));
    }
    MSG message{};
    while (preview.visible() && pump(message)) {}
    return preview.visible() ? 1 : 0;
}

int benchmark(const std::wstring& path, int trials) {
    PreviewWindow preview;
    const HWND anchor = GetForegroundWindow();
    for (int i = 1; i <= trials; ++i) {
        if (preview.showDocument(path, true, anchor) != OpenResult::Opened || !preview.waitForContent()) {
            output(STD_ERROR_HANDLE, "Could not show the benchmark preview.\n");
            return 1;
        }
        const StageTimings values = preview.timings();
        const auto opened = memory();
        const auto kind = preview.previewKind();
        const auto notice = preview.noticeKind();
        const bool hit = preview.cacheHit();
        const bool wf = preview.workerFailed();
        const double commit = preview.commitUs(), focus = preview.focusUs();
        if (!preview.hideWindow()) return 1;
        const auto dismissed = memory();
        output(STD_OUTPUT_HANDLE, trace(values, i, opened, dismissed, commit, focus, kind, notice, hit, wf, {}, "ok"));
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) return 1;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return 0;
}

int benchmarkSequence(const std::wstring& manifestPath) {
    const Handle file(CreateFileW(manifestPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        output(STD_ERROR_HANDLE, "Could not open benchmark manifest.\n");
        return 1;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > (16LL << 20)) {
        output(STD_ERROR_HANDLE, "Invalid benchmark manifest size.\n");
        return 1;
    }
    std::string raw(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    if (!ReadFile(file, raw.data(), static_cast<DWORD>(raw.size()), &read, nullptr)) {
        output(STD_ERROR_HANDLE, "Could not read benchmark manifest.\n");
        return 1;
    }
    raw.resize(read);
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) {
        raw.erase(0, 3);
    }

    PreviewWindow preview;
    const HWND anchor = GetForegroundWindow();
    int trial = 0;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t end = raw.find('\n', pos);
        if (end == std::string::npos) end = raw.size();
        std::string_view line(raw.data() + pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
        if (line.empty() || line.front() == '#') continue;

        ++trial;
        const std::wstring itemPath = absolutePath(utf8ToWide(line).c_str());
        const std::string itemUtf8 = itemPath.empty() ? std::string(line) : wideToUtf8(itemPath);
        const auto openedRes = itemPath.empty() ? OpenResult::Failed : preview.showDocument(itemPath, true, anchor);
        if (openedRes != OpenResult::Opened) {
            output(STD_OUTPUT_HANDLE, trace({}, trial, {}, memory(), 0, 0,
                                            PreviewKind::None, NoticeKind::Failed, false, false, itemUtf8,
                                            openedRes == OpenResult::Blocked ? "blocked" : "failed"));
            continue;
        }
        const bool waited = preview.waitForContent();
        const StageTimings values = preview.timings();
        const auto opened = memory();
        const auto kind = preview.previewKind();
        const auto notice = preview.noticeKind();
        const bool hit = preview.cacheHit();
        const bool wf = preview.workerFailed();
        const double commit = preview.commitUs(), focus = preview.focusUs();
        if (!preview.hideWindow()) return 1;
        const auto dismissed = memory();
        output(STD_OUTPUT_HANDLE, trace(values, trial, opened, dismissed, commit, focus,
                                        kind, notice, hit, wf, itemUtf8, waited ? "ok" : "timeout"));
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) return 1;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return 0;
}

struct Arguments {
    wchar_t** values = nullptr;
    ~Arguments() { LocalFree(values); }
};

#ifdef FLASHPEEK_ENABLE_DEV_PREVIEW
std::wstring devEnvironmentPath(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size <= 1 || size > 32768) return {};
    std::wstring value(size, L'\0');
    if (const DWORD used = GetEnvironmentVariableW(name, value.data(), size); used > 0 && used < size)
        return absolutePath(value.c_str());
    return {};
}

void readDevEnvironment(DevPreviewOptions& dev) {
    if (dev.tokenPath.empty()) dev.tokenPath = devEnvironmentPath(L"FLASHPEEK_DEV_TOKENS");
    if (dev.mockupPath.empty()) dev.mockupPath = devEnvironmentPath(L"FLASHPEEK_MOCKUP");
}
#else
void readDevEnvironment(DevPreviewOptions&) noexcept {}
#endif
}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) try {
    const auto started = qpcNow();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int count = 0;
    const Arguments args{CommandLineToArgvW(GetCommandLineW(), &count)};
    if (!args.values || count < 1) return 1;
    const auto exe = executable();
    if (exe.empty()) return 1;
    const std::wstring_view first = count > 1 ? args.values[1] : L"";
    constexpr std::wstring_view dismiss = L"--dismiss-preview=";
    if (first.starts_with(dismiss) && (count == 2 || (count == 3 && std::wstring_view(args.values[2]) == L"--space"))) {
        const auto path = absolutePath(args.values[1] + dismiss.size());
        return path.empty() ? 1 : dismissHost(exe, path, count == 3);
    }
    if (count == 1 || (count == 2 && (first == L"--resident" || first == L"--tray"))) {
        DevPreviewOptions dev;
        readDevEnvironment(dev);
        Resident tray;
        return tray.run(exe, std::move(dev));
    }
    if (count == 2 && (first == L"--help" || first == L"-h")) return usage(false);
    if (first == L"--bench-warm") {
        if (count < 3 || count > 4) return usage(true);
        int trials = 10;
        if (count == 4) {
            const std::wstring_view number(args.values[3]);
            if (number.empty() || number.size() > 4) return usage(true);
            trials = 0;
            for (const wchar_t c : number) {
                if (c < L'0' || c > L'9') return usage(true);
                trials = trials * 10 + (c - L'0');
            }
            if (trials < 1 || trials > 1000) return usage(true);
        }
        const auto path = absolutePath(args.values[2]);
        return path.empty() ? usage(true) : benchmark(path, trials);
    }
    if (first == L"--bench-sequence") {
        if (count != 3) return usage(true);
        const auto manifest = absolutePath(args.values[2]);
        return manifest.empty() ? usage(true) : benchmarkSequence(manifest);
    }
    CliRequest request{};
    DevPreviewOptions dev;
#ifdef FLASHPEEK_ENABLE_DEV_PREVIEW
    bool suppliedOpacity = false;
#endif
    request.foregroundHwnd = GetForegroundWindow();
    bool flags = true;
    for (int i = 1; i < count; ++i) {
        const std::wstring_view arg(args.values[i]);
        if (flags && arg == L"--") flags = false;
        else if (flags && arg == L"--wait") request.wait = true;
        else if (flags && arg == L"--new-window") request.newWindow = true;
        else if (flags && arg == L"--read-only") request.readOnly = true;
        else if (flags && arg == L"--bench-trace") request.benchTrace = true;
        else if (flags && arg == L"--close") request.close = true;
#ifdef FLASHPEEK_ENABLE_DEV_PREVIEW
        else if (flags && (arg == L"--dev-tokens" || arg == L"--mockup")) {
            if (++i >= count || std::wstring_view(args.values[i]).starts_with(L"--")) return usage(true);
            auto& path = arg == L"--dev-tokens" ? dev.tokenPath : dev.mockupPath;
            if (!path.empty()) return usage(true);
            path = absolutePath(args.values[i]);
            if (path.empty()) return usage(true);
        } else if (flags && arg == L"--mockup-alpha") {
            if (suppliedOpacity || ++i >= count) return usage(true);
            const std::wstring_view value(args.values[i]);
            if (value.empty() || value.size() > 3) return usage(true);
            unsigned percent = 0;
            for (const auto c : value) {
                if (c < L'0' || c > L'9') return usage(true);
                percent = percent * 10 + static_cast<unsigned>(c - L'0');
            }
            if (percent > 100) return usage(true);
            dev.opacity = percent;
            suppliedOpacity = true;
        }
#endif
        else if (flags && arg == L"--clipboard") {
            if (!request.path.empty()) return usage(true);
            request.path = clipboardIpcPath;
        }
        else if (flags && arg.starts_with(L"--")) return usage(true);
        else {
            if (!request.path.empty() || arg.empty()) return usage(true);
            request.path = absolutePath(args.values[i]);
            if (request.path.empty()) return usage(true);
        }
    }
    if (request.close ? (!request.path.empty() || request.wait || request.newWindow || request.readOnly) :
                        request.path.empty()) return usage(true);
#ifdef FLASHPEEK_ENABLE_DEV_PREVIEW
    if (request.close) {
        if (dev.enabled() || suppliedOpacity) return usage(true);
    } else {
        readDevEnvironment(dev);
        if (suppliedOpacity && dev.mockupPath.empty()) return usage(true);
    }
#endif
    return cli(exe, request, started, std::move(dev));
} catch (...) {
    output(STD_ERROR_HANDLE, "FlashPeek encountered an unexpected error.\n");
    return 1;
}
