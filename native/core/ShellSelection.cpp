#include "PreviewModel.h"

#include <exdisp.h>
#include <servprov.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <set>
#include <algorithm>
#include <string_view>

namespace fp {
namespace {

using Microsoft::WRL::ComPtr;

struct Apartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
};

struct FileView {
    HWND root = nullptr;
    HWND view = nullptr;
    HWND focus = nullptr;
    bool desktop = false;
};

bool windowClass(HWND window, std::wstring_view name) {
    wchar_t value[64];
    const int count = GetClassNameW(window, value, ARRAYSIZE(value));
    return count > 0 && std::wstring_view(value, static_cast<size_t>(count)) == name;
}

bool focusedView(FileView& target) {
    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    constexpr DWORD busy = GUI_INMOVESIZE | GUI_INMENUMODE | GUI_SYSTEMMENUMODE | GUI_POPUPMENUMODE;
    if (!GetGUIThreadInfo(0, &gui) || !gui.hwndFocus || gui.hwndCapture || gui.hwndCaret || (gui.flags & busy))
        return false;
    const HWND root = GetAncestor(gui.hwndFocus, GA_ROOT);
    if (!root || root != GetForegroundWindow()) return false;
    const bool desktop = windowClass(root, L"Progman") || windowClass(root, L"WorkerW");
    if (!desktop && !windowClass(root, L"CabinetWClass") && !windowClass(root, L"ExploreWClass")) return false;
    if (!windowClass(gui.hwndFocus, L"DirectUIHWND") && !windowClass(gui.hwndFocus, L"SysListView32") &&
        !windowClass(gui.hwndFocus, L"SHELLDLL_DefView")) return false;
    for (HWND view = gui.hwndFocus; view && view != root; view = GetParent(view)) {
        if (windowClass(view, L"SHELLDLL_DefView")) {
            target = {root, view, gui.hwndFocus, desktop};
            return true;
        }
    }
    return false;
}

bool stillFocused(const FileView& target) {
    FileView current;
    return focusedView(current) && current.root == target.root && current.view == target.view &&
        current.focus == target.focus;
}

bool pathOf(IShellItem* item, std::wstring& path) {
    PWSTR name = nullptr;
    const HRESULT result = item->GetDisplayName(SIGDN_FILESYSPATH, &name);
    struct FreeName { PWSTR value; ~FreeName() { CoTaskMemFree(value); } } freeName{name};
    if (FAILED(result) || !name || !*name) return false;
    path = name;
    return true;
}

bool localPath(const std::wstring& path) {
    if (path.size() < 3 || path[1] != L':' || path[2] != L'\\' || path.find(L':', 2) != path.npos) return false;
    const wchar_t root[] = {path[0], L':', L'\\', L'\0'};
    const UINT drive = GetDriveTypeW(root);
    return drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_CDROM || drive == DRIVE_RAMDISK;
}

int comparePath(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE);
}

bool readItems(IShellView* view, const FileView& target, ExplorerSelectionSnapshot& snapshot) {
    ComPtr<IShellItemArray> items;
    ComPtr<IFolderView2> folder;
    DWORD count = 0;
    // Ask for view order once instead of materializing the selection twice.
    if (!target.desktop && SUCCEEDED(view->QueryInterface(IID_PPV_ARGS(&folder))) &&
        folder->Items(SVGIO_SELECTION | SVGIO_FLAG_VIEWORDER, IID_PPV_ARGS(&items)) == S_OK && items) {
        if (items->GetCount(&count) != S_OK || !count || count > 4096) return false;
    } else {
        if (view->GetItemObject(SVGIO_SELECTION, IID_PPV_ARGS(items.ReleaseAndGetAddressOf())) != S_OK ||
            !items || items->GetCount(&count) != S_OK || count != 1) return false;
    }

    snapshot.paths.reserve(count);
    const auto lessPath = [](std::wstring_view a, std::wstring_view b) { return comparePath(a, b) == CSTR_LESS_THAN; };
    std::set<std::wstring_view, decltype(lessPath)> uniquePaths(lessPath);
    for (DWORD i = 0; i < count; ++i) {
        if (i % 32 == 0 && !stillFocused(target)) return false;
        ComPtr<IShellItem> item;
        std::wstring& path = snapshot.paths.emplace_back();
        if (items->GetItemAt(i, &item) != S_OK || !item || !pathOf(item.Get(), path) || !localPath(path) ||
            (count > 1 && !uniquePaths.insert(path).second)) return false;
    }

    snapshot.focusedIndex = 0;
    int focused = -1;
    if (count > 1 && folder && folder->GetFocusedItem(&focused) == S_OK && focused >= 0) {
        ComPtr<IShellItem> item;
        std::wstring path;
        if (folder->GetItem(focused, IID_PPV_ARGS(&item)) == S_OK && item && pathOf(item.Get(), path)) {
            for (size_t i = 0; i < snapshot.paths.size(); ++i) {
                if (comparePath(snapshot.paths[i], path) == CSTR_EQUAL) {
                    snapshot.focusedIndex = static_cast<int>(i);
                    break;
                }
            }
        }
    }
    return stillFocused(target);
}

bool matchView(IServiceProvider* provider, REFGUID service, const FileView& target, ComPtr<IShellView>& view) {
    ComPtr<IShellBrowser> browser;
    HWND window = nullptr;
    return provider->QueryService(service, IID_PPV_ARGS(&browser)) == S_OK && browser &&
        browser->QueryActiveShellView(view.ReleaseAndGetAddressOf()) == S_OK && view &&
        view->GetWindow(&window) == S_OK && window == target.view;
}

ComPtr<IShellView> viewOf(IDispatch* window, const FileView& target) {
    ComPtr<IServiceProvider> provider;
    ComPtr<IShellView> view;
    if (window && SUCCEEDED(window->QueryInterface(IID_PPV_ARGS(&provider)))) {
        if ((!target.desktop && matchView(provider.Get(), IID_IShellBrowser, target, view)) ||
            matchView(provider.Get(), SID_STopLevelBrowser, target, view)) return view;
    }
    return {};
}

struct DirectoryIndex {
    std::wstring directory;
    std::vector<std::wstring> names;
    FILETIME modified{};
    ULONGLONG built = 0;
    struct CloseChange {
        void operator()(void* value) const { FindCloseChangeNotification(value); }
    };
    std::unique_ptr<void, CloseChange> changed;
};
thread_local DirectoryIndex navigation;

int compareNames(const wchar_t* a, const wchar_t* b) {
    const int logical = StrCmpLogicalW(a, b);
    if (logical != 0) return logical;
    return CompareStringOrdinal(a, -1, b, -1, FALSE) - CSTR_EQUAL;
}

} // namespace

// Apartment-local and scoped to a single press. Never cache the selected paths.
struct ExplorerViewHint { ComPtr<IShellView> view; };

bool captureExplorerSelection(HWND rootWindow, HWND viewWindow, ExplorerSelectionSnapshot& out,
                              std::shared_ptr<ExplorerViewHint>* hint) {
    out = {};
    FileView target;
    if (!focusedView(target) || (rootWindow && rootWindow != target.root) ||
        (viewWindow && viewWindow != target.view)) return false;
    Apartment apartment;
    if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE) return false;
    if (hint && *hint) {
        auto prior = std::move(*hint);
        HWND hwnd = nullptr;
        if (prior->view->GetWindow(&hwnd) == S_OK && hwnd == target.view) {
            if (!readItems(prior->view.Get(), target, out)) return false;
            *hint = std::move(prior);
            return true;
        }
    }
    ComPtr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&windows)))) return false;

    ComPtr<IShellView> view;
    if (target.desktop) {
        VARIANT location{}, root{};
        location.vt = VT_I4;
        location.lVal = 0;
        long handle = 0;
        ComPtr<IDispatch> window;
        if (windows->FindWindowSW(&location, &root, SWC_DESKTOP, &handle, SWFO_NEEDDISPATCH, &window) != S_OK)
            return false;
        view = viewOf(window.Get(), target);
    } else {
        long count = 0;
        if (windows->get_Count(&count) != S_OK) return false;
        for (long i = 0; i < count && !view; ++i) {
            VARIANT index{};
            index.vt = VT_I4;
            index.lVal = i;
            ComPtr<IDispatch> window;
            if (windows->Item(index, &window) == S_OK) view = viewOf(window.Get(), target);
        }
    }
    ExplorerSelectionSnapshot selected;
    if (!view || !readItems(view.Get(), target, selected)) return false;
    if (hint) *hint = std::make_shared<ExplorerViewHint>(ExplorerViewHint{std::move(view)});
    out = std::move(selected);
    return true;
}

void clearDirectoryIndex() noexcept { navigation = {}; }

bool findDirectoryNeighbor(const std::wstring& currentPath, int direction, std::wstring& outNextPath) {
    const size_t separator = currentPath.find_last_of(L'\\');
    if (direction == 0 || !localPath(currentPath) || separator == currentPath.npos ||
        separator + 1 == currentPath.size() || currentPath.find(L'\0') != currentPath.npos ||
        currentPath.find_first_of(L"*?") != currentPath.npos) return false;
    const std::wstring prefix = currentPath.substr(0, separator + 1);
    const std::wstring pattern = L"\\\\?\\" + prefix + L"*";
    const wchar_t* current = currentPath.c_str() + separator + 1;
    constexpr DWORD skip = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
        FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE | 0x00440000;
    auto& cache = navigation;
    const auto directory = pattern.substr(0, pattern.size() - (separator == 2 ? 1 : 2));
    WIN32_FILE_ATTRIBUTE_DATA before{};
    const auto now = GetTickCount64();
    const bool valid = GetFileAttributesExW(directory.c_str(), GetFileExInfoStandard, &before) != FALSE;
    if (valid && cache.directory == prefix && now - cache.built < 10000 &&
        cache.changed && WaitForSingleObject(cache.changed.get(), 0) == WAIT_TIMEOUT &&
        !CompareFileTime(&cache.modified, &before.ftLastWriteTime)) {
        auto it = std::lower_bound(cache.names.begin(), cache.names.end(), current,
            [](const auto& name, const auto* key) { return compareNames(name.c_str(), key) < 0; });
        if (direction < 0) {
            if (it == cache.names.begin()) return false;
            --it;
        } else {
            if (it != cache.names.end() && !compareNames(it->c_str(), current)) ++it;
            if (it == cache.names.end()) return false;
        }
        auto path = prefix + *it;
        if (!(GetFileAttributesW((pattern.substr(0, pattern.size() - 1) + *it).c_str()) & skip)) {
            outNextPath = std::move(path);
            return true;
        }
    }
    cache = {};
    if (valid) {
        const auto change = FindFirstChangeNotificationW(directory.c_str(), FALSE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES);
        if (change != INVALID_HANDLE_VALUE) cache.changed.reset(change);
    }
    bool cacheable = bool(cache.changed);
    size_t units = 0;
    WIN32_FIND_DATAW data{};
    const HANDLE search = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch,
        nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (search == INVALID_HANDLE_VALUE) return false;

    struct FindHandle { HANDLE value; ~FindHandle() { FindClose(value); } } handle{search};
    wchar_t best[ARRAYSIZE(data.cFileName)]{};
    do {
        if (data.dwFileAttributes & skip) continue;
        if (cacheable) {
            units += wcslen(data.cFileName);
            if (cache.names.size() < 16384 && units <= 512 * 1024) cache.names.emplace_back(data.cFileName);
            else { cache = {}; cacheable = false; }
        }
        const int order = compareNames(data.cFileName, current);
        if ((direction < 0 && order >= 0) || (direction > 0 && order <= 0)) continue;
        const int closer = best[0] == 0 ? 0 : compareNames(data.cFileName, best);
        if (best[0] == 0 || (direction < 0 ? closer > 0 : closer < 0))
            wcscpy_s(best, data.cFileName);
    } while (FindNextFileW(search, &data));
    if (GetLastError() != ERROR_NO_MORE_FILES) return false;
    WIN32_FILE_ATTRIBUTE_DATA after{};
    if (cacheable && GetFileAttributesExW(directory.c_str(), GetFileExInfoStandard, &after) &&
        !CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime)) {
        std::sort(cache.names.begin(), cache.names.end(), [](const auto& a, const auto& b) {
            return compareNames(a.c_str(), b.c_str()) < 0;
        });
        cache.directory = prefix;
        cache.modified = after.ftLastWriteTime;
        cache.built = now;
    }
    if (cache.directory.empty()) cache = {};
    if (!best[0]) return false;
    outNextPath = prefix + best;
    return true;
}

} // namespace fp
