#include "RenderBudget.h"
#include "PreviewWindow.h"
#include "UiInput.h"
#include "../core/OfficeParser.h"
#include <algorithm>
#include <cmath>
#include <climits>
#include <commctrl.h>
#include <cstring>
#include <dwmapi.h>
#include <imm.h>
#include <shellscalingapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <utility>
#include <thread>
#include <windowsx.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "imm32.lib")
#pragma comment(lib, "shcore.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")

namespace fp::ui {
namespace {
void activateWindow(HWND window) noexcept;

}

// Everything a worker accesses is owned by its job. Only pixels, not WIC
// interfaces, are transferred to the UI on successful completion.
struct DocumentJob {
    DocumentRequests::Ticket ticket;
    std::wstring input;
    PreviewKind kind = PreviewKind::Markdown;
    bool package = false, epub = false;
    bool slides = false, word = false, success = false, svg = false, manifest = false;
    ClipboardCapture clipboard;
    bool fromClipboard = false, allowOverview = false;
    std::optional<HostProtocolRequest> host;
    SqlitePreview sqlite;
    size_t index = 0;
    NotebookPreview notebook;
    OverviewDocument overview;
    PreviewDocument imageDoc;
    SIZE target{};
    UINT stagedWidth = 0, stagedHeight = 0;
    HRESULT decoded = E_FAIL;
    std::unique_ptr<ImageRenderer> image;
    // Only for a cache-only overview. Publish it once, then continue the
    // viewport decode on the same MTA thread with an independent result.
    std::unique_ptr<void, LocalInput::Close> overviewReady, running;
    std::shared_ptr<DocumentJob> refinement;
    LONGLONG decodeStart = 0, decodeEnd = 0;
    MarkdownDocument model;
    std::unique_ptr<MarkdownRenderer> prepared;
    OfficePreview office;

    static DWORD WINAPI run(void* context) noexcept {
        std::unique_ptr<std::shared_ptr<DocumentJob>> owner(static_cast<std::shared_ptr<DocumentJob>*>(context));
        auto& job = **owner;
        if (job.ticket.cancelled->load()) return 0;
        try {
            const auto cancel = job.ticket.cancelled.get();
            if (job.manifest) {
                job.host = readHostProtocolRequest(job.input);
            } else if (job.kind == PreviewKind::Office || job.kind == PreviewKind::Image) {
                const auto hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                if (FAILED(hr)) return 0;
                struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
                if (job.kind == PreviewKind::Image) {
                    job.image = std::make_unique<ImageRenderer>(defaultDesignTokens());
                    job.image->setTarget(job.target);
                    if (job.fromClipboard) {
                        job.clipboard = captureClipboard(*job.image, job.imageDoc, cancel);
                        job.decoded = job.clipboard.dibBytes ? S_OK : E_FAIL;
                    } else job.decoded = job.svg ? job.image->loadSvg(job.imageDoc, cancel) :
                        job.image->load(job.imageDoc, job.stagedWidth, job.stagedHeight, cancel, job.overviewReady != nullptr);
                    if (job.decoded == S_OK && job.image->overview() && !cancel->load()) {
                        auto full = std::make_shared<DocumentJob>();
                        full->kind = PreviewKind::Image;
                        full->target = job.target;
                        full->imageDoc = job.imageDoc;
                        full->ticket.cancelled = std::make_shared<std::atomic_bool>(false);
                        full->image = std::make_unique<ImageRenderer>(defaultDesignTokens());
                        full->image->setTarget(full->target);
                        job.refinement = full;
                        job.success = true;
                        full->decodeStart = qpcNow();
                        // After this signal the caller may consume all of job.
                        // Only the child result is written until thread exit.
                        SetEvent(job.overviewReady.get());
                        try {
                            full->decoded = full->image->load(full->imageDoc, 0, 0, full->ticket.cancelled.get());
                            full->success = true;
                        } catch (...) { full->success = false; }
                        full->decodeEnd = qpcNow();
                        return 0;
                    }
                } else if (job.package) {
                    job.model = readPackageText(job.input, job.epub, cancel);
                    if (job.model.blocks.empty()) job.office.noticeCode = L"invalid-office";
                    job.office.truncated = job.model.truncated;
                } else if (job.word || job.slides) job.office = readWordModel(job.input, job.model, cancel);
                else job.office = readOfficeTab(job.input, job.index, cancel);
            } else if (job.kind == PreviewKind::Folder) {
                job.overview = scanFolderOverview(job.input, 500, 400, false, cancel);
            } else if (job.kind == PreviewKind::Archive) {
                job.overview = scanArchiveOverview(job.input, 500, cancel);
#ifdef FP_CODECS
                const auto& kind = job.overview.kind;
                const auto suffix = kind == L"xz" ? L".tar.xz" : L".tar.bz2";
                if (!cancel->load() && (kind == L"xz" || kind == L"bz2") &&
                    job.overview.notice == ArchiveNotice::None && job.input.size() >= wcslen(suffix) &&
                    !_wcsicmp(job.input.c_str() + job.input.size() - wcslen(suffix), suffix))
                    WorkerClient::listTar(job.input, job.overview);
#endif
            } else if (job.kind == PreviewKind::Sqlite) {
                job.sqlite = readSqlitePreview(job.input, job.index, cancel);
            } else if (job.kind == PreviewKind::Notebook) {
                job.notebook = readNotebook(job.input, cancel);
            } else {
                auto parsed = parseMarkdownDocument(job.input);
                if (job.ticket.cancelled->load()) return 0;
                job.prepared = std::make_unique<MarkdownRenderer>(defaultDesignTokens());
                job.prepared->load(std::move(parsed), false);
            }
            job.success = true;
        } catch (...) { job.success = false; }
        return 0;
    }
};

struct PreviewWindow::FolderTotals {
    std::atomic_bool cancel = false, ready = false;
    uint64_t version = 0;
    OverviewDocument result;
};

namespace {
// Keep the existing synchronous CLI/host ready contract, but dispatch input,
// close and newer opens against the *previous* complete view while preparing.
bool prepareDocument(DocumentRequests& requests, unsigned& nesting, const std::shared_ptr<DocumentJob>& job) {
    struct Depth { unsigned& n; explicit Depth(unsigned& v) : n(v) { ++n; } ~Depth() { --n; } } depth(nesting);
    const auto ticket = requests.begin(job->running ? job->ticket.cancelled : nullptr);
    if (!job->running) job->ticket = ticket;
    if (job->allowOverview)
        job->overviewReady.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    struct Handle {
        HANDLE h = nullptr;
        ~Handle() { if (h) CloseHandle(h); }
    } signal;
    const auto launch = [&] {
        auto* context = new std::shared_ptr<DocumentJob>(job);
        signal.h = CreateThread(nullptr, 0, DocumentJob::run, context, 0, nullptr);
        if (!signal.h) { delete context; requests.cancel(); return false; }
        return true;
    };
    if (job->running) signal.h = job->running.release();
    else if (!launch()) return false;
    unsigned retries = 0;
    bool retryTimer = false;
    while (requests.current(ticket)) {
        const HANDLE events[] = {signal.h, job->overviewReady.get()};
        const DWORD count = job->overviewReady ? 2u : 1u;
        const auto status = MsgWaitForMultipleObjectsEx(count, events, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (!requests.current(ticket)) return false;
        if (status == WAIT_OBJECT_0 || (count == 2 && status == WAIT_OBJECT_0 + 1)) {
            if (job->refinement)
                job->refinement->running.reset(std::exchange(signal.h, nullptr));
            if (retryTimer) {
                CloseHandle(signal.h);
                signal.h = nullptr;
                retryTimer = false;
                if (!launch()) return false;
                continue;
            }
            if (job->fromClipboard && job->success && job->clipboard.busy && retries++ < 3) {
                CloseHandle(signal.h);
                signal.h = CreateWaitableTimerW(nullptr, TRUE, nullptr);
                LARGE_INTEGER delay{};
                delay.QuadPart = -150000;
                retryTimer = signal.h && SetWaitableTimer(signal.h, &delay, 0, nullptr, nullptr, FALSE);
                if (retryTimer) continue;
            }
            requests.cancel();
            return job->success;
        }
        if (status != WAIT_OBJECT_0 + count) { requests.cancel(); return false; }
        MSG msg{};
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                requests.cancel();
                PostQuitMessage(static_cast<int>(msg.wParam));
                return false;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return false;
}

struct BrowserTarget {
    wchar_t executable[1024]{};
    HWND window = nullptr;
};

BOOL CALLBACK findBrowserWindow(HWND window, LPARAM context) {
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) ||
        (GetWindowLongPtrW(window, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return TRUE;
    wchar_t image[1024];
    DWORD size = ARRAYSIZE(image);
    const BOOL found = QueryFullProcessImageNameW(process, 0, image, &size);
    CloseHandle(process);
    auto& target = *reinterpret_cast<BrowserTarget*>(context);
    if (!found || _wcsicmp(image, target.executable)) return TRUE;
    target.window = window;
    return FALSE;
}
}

bool openHtmlInBrowser(const std::wstring& path) {
    if (!canOpenLocalHtml(path)) return false;
    // Use the web handler, not a possible editor associated with .html.
    wchar_t handler[512]{};
    DWORD length = ARRAYSIZE(handler);
    if (AssocQueryStringW(ASSOCF_IS_PROTOCOL, ASSOCSTR_PROGID, L"https", nullptr,
                          handler, &length) != S_OK || !handler[0]) return false;
    const HWND origin = GetForegroundWindow();
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_CLASSNAME | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    launch.lpClass = handler;
    launch.lpVerb = L"open";
    launch.lpFile = path.c_str();
    launch.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&launch)) return false;
    // Reused browsers sometimes open a background tab without activating the
    // window. Give the last active browser a single handoff, never a pin.
    BrowserTarget target;
    length = ARRAYSIZE(target.executable);
    if (origin && GetForegroundWindow() == origin &&
        AssocQueryStringW(ASSOCF_IS_PROTOCOL, ASSOCSTR_EXECUTABLE, L"https", L"open",
                          target.executable, &length) == S_OK) {
        EnumWindows(findBrowserWindow, reinterpret_cast<LPARAM>(&target));
        if (target.window && target.window != origin && GetForegroundWindow() == origin) {
            if (IsIconic(target.window)) ShowWindowAsync(target.window, SW_RESTORE);
            activateWindow(target.window);
        }
    }
    return true;
}

namespace {
constexpr UINT_PTR saveTimer = 1, scrollTimer = 2, tipTimer = 3, zoomTimer = 4,
    pdfRasterTimer = 5, richTimer = 6, mediaTimer = 7, mediaReleaseTimer = 8, animTimer = 9, sourceTimer = 10,
    watchStartTimer = 11, toastTimer = 12, pdfAuxTimer = 14, trimTimer = 15, savePollTimer = 16, folderTimer = 17, heapTimer = 18, detailTimer = 19, surfaceTimer = 20;
constexpr UINT pdfRasterDelayMs = 120, deepIdleDelayMs = 500;
constexpr UINT sourceChangeMessage = WM_APP + 21, refineImageMessage = WM_APP + 24;

bool down(int key) noexcept { return GetKeyState(key) < 0; }
bool repeated(LPARAM detail) noexcept { return (static_cast<ULONG_PTR>(detail) & (1u << 30)) != 0; }

void setRasterSize(WorkerRequest& request, SIZE size) noexcept {
    request.width = static_cast<uint32_t>(size.cx);
    request.height = static_cast<uint32_t>(size.cy);
}

float pdfRasterTier(float zoom) noexcept {
    if (zoom <= 1.0f) return 1.0f;
    if (zoom <= 1.5f) return 1.5f;
    if (zoom <= 2.25f) return 2.25f;
    if (zoom <= 3.375f) return 3.375f;
    return 5.0f;
}

bool copyUnicodeText(HWND owner, std::wstring_view text) noexcept {
    if (text.empty()) return false;
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (!memory) return false;
    auto* data = static_cast<wchar_t*>(GlobalLock(memory));
    bool copied = false;
    if (data) {
        std::memcpy(data, text.data(), text.size() * sizeof(wchar_t));
        data[text.size()] = L'\0';
        GlobalUnlock(memory);
        if (OpenClipboard(owner)) {
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
            CloseClipboard();
        }
    }
    if (!copied) GlobalFree(memory);
    return copied;
}

bool pathEqual(const std::wstring& a, const std::wstring& b) noexcept {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

void activateWindow(HWND window) noexcept {
    if (!window || !IsWindow(window)) return;
    if (GetForegroundWindow() == window || SetForegroundWindow(window)) return;
    // Bridge the input queues only for the duration of a user-initiated handoff.
    const auto current = GetCurrentThreadId();
    const auto foreground = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const auto target = GetWindowThreadProcessId(window, nullptr);
    if (!foreground || !target) return;
    const bool linkedForeground = current != foreground && AttachThreadInput(current, foreground, TRUE);
    const bool linkedTarget = target != foreground && target != current && AttachThreadInput(current, target, TRUE);
    SetForegroundWindow(window);
    if (linkedTarget) AttachThreadInput(current, target, FALSE);
    if (linkedForeground) AttachThreadInput(current, foreground, FALSE);
}

void imageFailure(PreviewDocument& doc) {
    doc.kind = PreviewKind::Status;
    doc.noticeKind = NoticeKind::Failed;
    doc.noticeCode = L"decode-failed";
}

bool listedExtension(std::wstring_view extension, std::initializer_list<std::wstring_view> list) noexcept {
    return std::find(list.begin(), list.end(), extension) != list.end();
}

template<class Kind>
WorkerMode workerRasterMode(Kind kind, const PreviewDocument& doc) noexcept {
    if (!doc.openable || !doc.identity.valid) return WorkerMode::Primary;
    if constexpr (requires { Kind::Raw; })
        if (kind == Kind::Raw) return WorkerMode::Raw;
    if constexpr (requires { Kind::Font; })
        if (kind == Kind::Font) return WorkerMode::Font;
    // Compatibility with Inspectors that still report these formats as unsupported.
    if (kind != Kind::Status || doc.noticeCode != L"unsupported") return WorkerMode::Primary;
    if (listedExtension(doc.extension, {L"ttf", L"otf"})) return WorkerMode::Font;
    if (listedExtension(doc.extension, {L"dng", L"cr2", L"cr3", L"nef", L"nrw", L"arw", L"srf",
            L"sr2", L"rw2", L"raf", L"orf", L"pef", L"srw"})) return WorkerMode::Raw;
    return WorkerMode::Primary;
}

struct TextKindScope {
    PreviewDocument& doc;
    PreviewKind kind = doc.kind;
    explicit TextKindScope(PreviewDocument& value) : doc(value) { doc.kind = PreviewKind::Text; }
    ~TextKindScope() { doc.kind = kind; }
};

void route(PreviewDocument& doc) {
    const auto& ext = doc.extension;
    if (doc.identity.valid && doc.openable && (doc.kind == PreviewKind::Text ||
        (doc.kind == PreviewKind::Status && (doc.noticeCode == L"unsupported" || doc.noticeCode == L"invalid-text")))) {
        if (listedExtension(ext, {L"sqlite", L"sqlite3", L"db"})) doc.kind = PreviewKind::Sqlite;
        else if (listedExtension(ext, {L"docx", L"xlsx", L"pptx", L"doc", L"xls", L"ppt"})) doc.kind = PreviewKind::Office;
        else if (ext == L"ipynb") doc.kind = PreviewKind::Notebook;
        else if (ext == L"dot" || ext == L"gv") doc.kind = PreviewKind::Graphviz;
        if (doc.kind == PreviewKind::Sqlite || doc.kind == PreviewKind::Office ||
            doc.kind == PreviewKind::Notebook || doc.kind == PreviewKind::Graphviz) {
            doc.readOnly = true;
            doc.editable = doc.manualSave = false;
            doc.textBody = {};
            doc.textPaging.reset();
            doc.syntaxSpans.clear();
            doc.noticeKind = NoticeKind::None;
            doc.noticeCode.clear();
            return;
        }
    }
    if (doc.kind == PreviewKind::Text) {
        if (ext == L"md" || ext == L"markdown") doc.kind = PreviewKind::Markdown;
        else if (ext == L"csv" || ext == L"tsv") doc.kind = PreviewKind::Table;
        return;
    }
    if (doc.kind != PreviewKind::Status || doc.noticeCode != L"unsupported" || !doc.openable) return;
    if (!doc.locatable) {
        // Core emits this combination only after validating a local directory.
        doc.kind = PreviewKind::Folder;
    } else if (doc.identity.valid) {
        if (ext == L"pdf") doc.kind = PreviewKind::Pdf;
        else if (listedExtension(ext, {L"zip", L"rar", L"tar", L"7z", L"iso", L"gz", L"tgz", L"bz2", L"xz"}))
            doc.kind = PreviewKind::Archive;
        else if (listedExtension(ext, {L"mp4", L"mkv", L"mov", L"webm", L"m4v", L"avi", L"wmv"}))
            doc.kind = PreviewKind::Video;
        else if (listedExtension(ext, {L"mp3", L"wav", L"flac", L"m4a", L"ogg", L"aac", L"wma"}))
            doc.kind = PreviewKind::Audio;
    }
    if (doc.kind != PreviewKind::Status) {
        doc.noticeKind = NoticeKind::None;
        doc.noticeCode.clear();
    }
}
}  // namespace

LONGLONG qpcNow() noexcept {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

double elapsedUs(LONGLONG first, LONGLONG last) noexcept {
    static const double units = [] {
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        return frequency.QuadPart > 0 ? 1000000.0 / static_cast<double>(frequency.QuadPart) : 0.0;
    }();
    return static_cast<double>(last - first) * units;
}

PreviewWindow::PreviewWindow(std::function<void(uint64_t)> ended)
    : ended_(std::move(ended)), gfx_(tokens_), overlay_(tokens_), text_(tokens_), image_(tokens_),
      markdown_(tokens_), pdf_(tokens_), media_(tokens_) {}

void PreviewWindow::enableDevPreview(DevPreviewOptions options) {
    if (options.enabled()) dev_ = std::make_unique<DevPreview>(std::move(options));
}

void PreviewWindow::reloadDevTokens() {
    DesignTokens candidate;
    if (!dev_ || !dev_->readTokens(candidate)) return;
    const bool fontsChanged = differentTypography(tokens_, candidate);
    tokens_ = candidate;
    markdown_.invalidateLayout();
    if (fontsChanged) {
        gfx_.clearFonts();
        text_.releaseDevice();
        markdown_.invalidateTypography();
        pdf_.invalidateTypography();
        if (searchBox_) InvalidateRect(searchBox_, nullptr, TRUE);
    }
    redraw();
}

bool PreviewWindow::mockupKey(WPARAM key, LPARAM detail) {
    if (!dev_ || !down(VK_CONTROL) || !down(VK_MENU) || !dev_->handleMockupKey(key, repeated(detail))) return false;
    redraw();
    return true;
}

PreviewWindow::~PreviewWindow() {
    dev_.reset();
    closeDoc();
    releaseDevice();
    if (window_) DestroyWindow(window_);
}

bool PreviewWindow::create() {
    if (window_) return true;
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    wc.lpszClassName = previewClass;
    wc.lpfnWndProc = procedure;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    if (!CreateWindowExW(exStyle_ | (windowPinned_ ? WS_EX_TOPMOST : 0u), previewClass, L"FlashPeek", style_, 0, 0, 1, 1, nullptr, nullptr,
                         wc.hInstance, this)) return false;
    const BOOL instant = TRUE;
    DwmSetWindowAttribute(window_, DWMWA_TRANSITIONS_FORCEDISABLED, &instant, sizeof(instant));
    // Navigation needs keyboard focus, not a text composition context.
    // Leave the native search EDIT and other windows on their own contexts.
    inputEnabled_ = !ImmAssociateContextEx(window_, nullptr, 0);
    syncTheme();
    if (dev_) dev_->start(window_, tokens_);
    return true;
}

bool PreviewWindow::makeDeviceResources(bool minimal) {
    if (FAILED(gfx_.create(window_, minimal))) return false;
    dpi_ = GetDpiForWindow(window_);
    if (!dpi_) dpi_ = 96;
    return true;
}

bool PreviewWindow::resizeSurface(const RECT& client) {
    auto surface = PaintSurface::Contiguous;
    if (!dev_) {
        if (usesText()) surface = doc_.lineNumbers || !doc_.syntaxSpans.empty() || doc_.textPaging ?
            PaintSurface::FormattedText : PaintSurface::PlainText;
        else if (usesMarkdown()) surface = PaintSurface::FormattedText;
        else if (usesTable() || rasterMode_ != WorkerMode::Primary || doc_.kind == PreviewKind::Image ||
                 doc_.kind == PreviewKind::Pdf || doc_.kind == PreviewKind::Video) surface = PaintSurface::Complex;
    }
    return SUCCEEDED(gfx_.resize(static_cast<UINT>(std::max(1L, client.right)),
                                  static_cast<UINT>(std::max(1L, client.bottom)), dpi_, surface));
}

void PreviewWindow::retireSurface() {
    RECT size{};
    if (!gfx_.ready() || !GetClientRect(window_, &size) || IsRectEmpty(&size) ||
        size.right != static_cast<LONG>(gfx_.width()) || size.bottom != static_cast<LONG>(gfx_.height())) return;
    if (resizeSurface(size)) frameDirty_ = true;
}

void PreviewWindow::releaseDevice() noexcept {
    smartWarm_ = false;
    layoutDirty_ = frameDirty_ = true;
    text_.releaseDevice();
    overlay_.releaseDevice();
    gfx_.reset();
}

bool PreviewWindow::recoverDevice() {
    releaseDevice();
    RECT client{};
    return GetClientRect(window_, &client) && makeDeviceResources(true) && resizeSurface(client);
}

// Render on key-down without taking input away from Explorer. Publication of
// keyboard focus is a separate commit, after selection and identity validation.
OpenResult PreviewWindow::peek(const std::wstring& path, HWND anchor, ExplorerSelectionSnapshot selection) {
    if (opened_ || opening_ || prepareDepth_ || documents_.pending() || isHostRequest(path) ||
        path == clipboardIpcPath || canOpenLocalHtml(path)) return OpenResult::Blocked;
    return showDocumentImpl(path, false, anchor, std::move(selection), 0, nullptr, true);
}

bool PreviewWindow::confirmPeek(HWND anchor, const std::wstring& path) {
    if (!peeking_ || !opened_ || path != doc_.sourcePath || GetForegroundWindow() != anchor ||
        (doc_.identity.valid && !sameIdentity(doc_.identity, probeSource(path)))) return false;
    peeking_ = false;
    activate(anchor);
    return true;
}

void PreviewWindow::cancelPeek() {
    if (peeking_) hideWindow(false);
}

OpenResult PreviewWindow::showDocument(const std::wstring& path, bool readOnly, HWND anchor,
                                       ExplorerSelectionSnapshot selection, LONGLONG start) {
    return showDocumentImpl(path, readOnly, anchor, std::move(selection), start, nullptr);
}

OpenResult PreviewWindow::showClipboard(HWND anchor, bool readOnly, LONGLONG start) {
    return showDocument(std::wstring(clipboardIpcPath), readOnly, anchor, {}, start);
}

OpenResult PreviewWindow::showDocumentImpl(const std::wstring& path, bool readOnly, HWND anchor,
                                           ExplorerSelectionSnapshot selection, LONGLONG start,
                                           const FileIdentity* reload, bool provisional) {
    const bool hosted = isHostRequest(path);
    const auto mark = [&](HostMarker marker) { if (hosted) writeHostProtocolMarker(path, marker); };
    if (hosted && opened_ && !hostPath_.empty() &&
        pathEqual(hostPath_.substr(4), path.starts_with(L"\\\\?\\") ? path.substr(4) : path)) return OpenResult::Opened;
    if (opening_ || prepareDepth_ >= 4 || (!reload && draftVeto())) { mark(HostMarker::Blocked); return OpenResult::Blocked; }
    documents_.cancel();
    if (!start) start = qpcNow();
    if (!anchor) anchor = GetForegroundWindow();

    StageTimings measured{};
    const auto inspect = qpcNow();
    std::optional<HostProtocolRequest> host;
    StagedInput input;
    PreviewDocument next;
    std::shared_ptr<DocumentJob> job;
    const bool fromClipboard = path == clipboardIpcPath;
    if (fromClipboard) {
        if (prepareDepth_ >= 4) return OpenResult::Blocked;
        job = std::make_shared<DocumentJob>();
        job->kind = PreviewKind::Image;
        job->fromClipboard = true;
        job->target = PreviewLayout::imageTarget(anchor, dpi_, style_, exStyle_);
        const bool ready = prepareDocument(documents_, prepareDepth_, job);
        if (!ready || draftVeto()) return OpenResult::Failed;
        auto& clipboard = job->clipboard;
        if (!clipboard.path.empty() && clipboard.path != clipboardIpcPath)
            return showDocument(clipboard.path, readOnly, anchor, {}, start);
        next.zh = isChineseLocale();
        next.displayName = next.zh ? L"剪贴板" : L"Clipboard";
        next.openable = next.locatable = false;
        next.readOnly = true;
        if (clipboard.dibBytes) {
            next.kind = PreviewKind::Image;
            next.fileSize = clipboard.dibBytes;
        } else if (!clipboard.text.empty()) {
            next.kind = PreviewKind::Text;
            next.fileSize = clipboard.text.size() * sizeof(wchar_t);
            next.textBody = std::move(clipboard.text);
            next.truncated = clipboard.truncated;
        } else {
            next.kind = PreviewKind::Status;
            next.noticeKind = NoticeKind::Unsupported;
            next.noticeCode = clipboard.busy ? L"clipboard-busy" : L"clipboard-empty";
        }
    } else if (hosted) {
        if (prepareDepth_ >= 4) return OpenResult::Blocked;
        auto manifest = std::make_shared<DocumentJob>();
        manifest->manifest = true;
        manifest->input = path;
        const bool ready = prepareDocument(documents_, prepareDepth_, manifest);
        if (!ready || draftVeto()) return OpenResult::Failed;
        host = std::move(manifest->host);
        if (host->status != HostRequestStatus::Accepted) {
            if (host->status != HostRequestStatus::Preparing && host->status != HostRequestStatus::Cancelled)
                mark(HostMarker::Failed);
            return OpenResult::Failed;
        }
        next = hostDocument(*host);
        if (host->content == HostContent::Image || host->content == HostContent::Media) {
            if (!input.open(*host, next)) { mark(HostMarker::Failed); return OpenResult::Failed; }
        }
        selection = {};
    } else {
        next = inspectFile(path, readOnly, isChineseLocale());
        route(next);
    }
    if (reload && (!sameIdentity(next.identity, *reload) || (next.kind == PreviewKind::Status &&
        (next.noticeCode == L"file-unavailable" || next.noticeCode == L"cloud-only" || !next.openable))))
        return OpenResult::Failed;
    const bool trySvg = !hosted && !fromClipboard && next.extension == L"svg" && next.identity.valid &&
        next.kind == PreviewKind::Text && next.identity.size <= 2u * 1024u * 1024u;
    const auto nextRaster = hosted ? WorkerMode::Primary : workerRasterMode(next.kind, next);
    if (trySvg) {
        next.readOnly = true;
        next.editable = next.manualSave = false;
        next.lineNumbers = true;
    }
    const auto inspected = qpcNow();
    measured.inspectUs = elapsedUs(inspect, inspected);
    if (next.kind == PreviewKind::None) {
        next.kind = PreviewKind::Status;
        next.noticeKind = NoticeKind::Unsupported;
        next.noticeCode = L"unsupported";
    }
    if (!hosted && !fromClipboard && next.sourcePath.empty()) next.sourcePath = path;
    if (next.displayName.empty()) {
        const auto slash = path.find_last_of(L"\\/");
        next.displayName = slash == std::wstring::npos ? path : path.substr(slash + 1);
        if (next.displayName.empty()) next.displayName = path;
    }
    if (selection.paths.size() > 1) {
        const auto found = std::find_if(selection.paths.begin(), selection.paths.end(),
                                        [&](const auto& p) { return pathEqual(p, path); });
        if (found != selection.paths.end() && selection.paths.size() <= static_cast<size_t>(INT_MAX)) {
            selection.focusedIndex = static_cast<int>(found - selection.paths.begin());
            next.selectionPosition = selection.focusedIndex + 1;
            next.selectionCount = static_cast<int>(selection.paths.size());
            next.canNavigatePrev = next.canNavigateNext = true;
        } else {
            selection = {};
        }
    }

    const bool package = !hosted && next.kind == PreviewKind::Office && isTextPackage(next.extension);
    const bool word = package || (!hosted && next.kind == PreviewKind::Office &&
        officeKindForExtension(next.extension) == OfficeKind::Word);
    const bool cachedWord = word && !opened_ && !reload && GetTickCount64() < reclaimAt_ && wordCache_.matches(next);
    const bool parseText = next.kind == PreviewKind::Markdown && next.textBody.size() >= 4096 &&
        !(reload && markdownSource_) && (opened_ || !markdown_.canReuse(next));
    // Drop the previous file before starting another potentially large job.
    if (!opened_ && !idleCachePath_.empty() && (hosted || !pathEqual(idleCachePath_, next.sourcePath)))
        evictIdleCache();
    const auto prepStart = qpcNow();
    const bool catalog = !hosted && (next.kind == PreviewKind::Sqlite || next.kind == PreviewKind::Notebook ||
        next.kind == PreviewKind::Folder || next.kind == PreviewKind::Archive ||
        (next.kind == PreviewKind::Office && !word));
    const bool image = !fromClipboard && nextRaster == WorkerMode::Primary &&
        (trySvg || next.kind == PreviewKind::Image);
    const auto target = image ? PreviewLayout::imageTarget(anchor, dpi_, style_, exStyle_) : SIZE{};
    const bool prepareImage = image && (hosted || opened_ || !image_.canReuse(next, target) ||
        !pathEqual(idleCachePath_, next.sourcePath) || GetTickCount64() >= reclaimAt_);
    if ((word && !cachedWord) || parseText || catalog || prepareImage) {
        if (prepareDepth_ >= 4) { mark(HostMarker::Blocked); return OpenResult::Blocked; }
        try {
            job = std::make_shared<DocumentJob>();
            job->word = word;
            job->slides = next.kind == PreviewKind::Office && next.extension == L"pptx";
            job->package = package;
            job->epub = next.extension == L"epub";
            job->kind = prepareImage ? PreviewKind::Image : next.kind;
            if (prepareImage) {
                job->svg = trySvg;
                job->allowOverview = !hosted && !reload && !opened_ && !trySvg &&
                    (next.extension == L"jpg" || next.extension == L"jpeg" || next.extension == L"png");
                job->target = target;
                job->imageDoc.sourcePath = next.sourcePath;
                job->imageDoc.identity = next.identity;
                job->imageDoc.extension = next.extension;
                if (host) {
                    job->stagedWidth = host->asset.imageWidth;
                    job->stagedHeight = host->asset.imageHeight;
                }
            } else job->input = parseText ? std::move(next.textBody) : next.sourcePath;
            if (!prepareDocument(documents_, prepareDepth_, job) || (!reload && draftVeto()) ||
                (!hosted && next.identity.valid && !sameIdentity(next.identity, probeSource(next.sourcePath)))) {
                mark(HostMarker::Failed);
                return OpenResult::Failed;
            }
            if (parseText) next.textBody = std::move(job->input);
        } catch (...) { documents_.cancel(); mark(HostMarker::Failed); return OpenResult::Failed; }
    }
    const auto prepUs = job && !fromClipboard ? elapsedUs(prepStart, qpcNow()) : 0.0;
    if (provisional && GetForegroundWindow() != anchor) return OpenResult::Blocked;
    opening_ = true;
    struct OpeningGuard { bool& active; ~OpeningGuard() { active = false; } } guard{opening_};
    try {
        const bool hadWindow = window_ != nullptr;
        if (!create()) { mark(HostMarker::Failed); return OpenResult::Failed; }
        const bool first = !opened_;
        if (first && !idleCachePath_.empty() &&
            (hosted || (!cachedWord && GetTickCount64() >= reclaimAt_) || !pathEqual(idleCachePath_, next.sourcePath))) evictIdleCache();
        std::wstring().swap(idleCachePath_);
        reclaimAt_ = 0;
        KillTimer(window_, trimTimer);
        if (first || anchor != window_) returnFocus_ = anchor == window_ ? nullptr : anchor;
        if (!reload && !movingWithinFolder_) std::vector<FolderLevel>().swap(folderTrail_);
        const bool preserveBounds = !first && !hosted && hostPath_.empty() && pathEqual(doc_.sourcePath, next.sourcePath);
        TextRenderer::Position textPosition{};
        MarkdownRenderer::Position markdownPosition{};
        TableRenderer::Position tablePosition{};
        ImageRenderer::Position imagePosition{};
        const bool restoreText = reload && usesText(), restoreMarkdown = reload && usesMarkdown();
        const bool restoreTable = reload && usesTable(), restoreImage = reload && doc_.kind == PreviewKind::Image;
        const bool restoreMarkdownSource = reload && markdownSource_;
        const bool restoreSvgSource = reload && svgSource_;
        const auto priorWorkerView = workerView_;
        if (restoreText) textPosition = text_.position();
        if (restoreMarkdown) markdownPosition = markdown_.position();
        if (restoreTable) tablePosition = table_.position();
        if (restoreImage) imagePosition = image_.position();
        if (opened_) closeDoc(preserveBounds && !reload && doc_.kind == next.kind ? next.kind : PreviewKind::None);
        if (host) {
            hostPath_ = std::move(host->requestPath);
            hostLegacyLocate_ = !host->locatable.has_value();
            staged_ = std::move(input);
        }
        peeking_ = provisional;
        doc_ = std::move(next);
        lastCacheHit_ = false;
        rasterMode_ = nextRaster;
        if (reload && rasterMode_ != WorkerMode::Primary) workerView_ = priorWorkerView;
        if (doc_.readOnlyReason == L"directory-link" && doc_.identity.valid)
            linkedSourcePath_ = LocalInput::open(doc_.sourcePath, doc_.identity).path;
        ++contentVersion_;
        requestedReadOnly_ = readOnly;
        selection_ = std::move(selection);
        // create() already synchronized a newly created window.
        if (hadWindow) syncTheme();

        const auto decode = qpcNow();
        const auto beforeDecode = elapsedUs(inspected, decode) - prepUs;
        if (doc_.kind != PreviewKind::Pdf) pdf_.reset();
        if (doc_.kind != PreviewKind::Video) media_.reset();
        if (doc_.kind != PreviewKind::Markdown) markdown_.reset();
        if (word) {
            if (cachedWord) {
                lastCacheHit_ = true;
                doc_.textBody = std::move(wordCache_.sample);
                markdown_.load(std::move(wordCache_.model), false, false, true);
            } else if (!job->office.noticeCode.empty()) {
                setPhase3Notice(doc_, std::move(job->office.noticeCode));
            } else {
                doc_.truncated = job->office.truncated;
                doc_.textBody = std::move(job->office.markdown);
                markdown_.load(std::move(job->model), doc_.truncated, false, true);
            }
        } else loadPhase3(host, job.get());
        wordCache_ = {};
        if (rasterMode_ != WorkerMode::Primary) {
            image_.reset();
            doc_.readOnly = true;
            doc_.editable = false;
            pendingOpenSince_ = start;
            startRich();
        } else if (doc_.kind == PreviewKind::Image || trySvg) {
            image_.setTarget(PreviewLayout::imageTarget(anchor, dpi_, style_, exStyle_));
            if ((fromClipboard || prepareImage) && job->decoded != S_FALSE) {
                image_.reset();
                if (FAILED(job->decoded)) {
                    if (hosted) { hideWindow(false, HostMarker::Failed); return OpenResult::Failed; }
                    if (!trySvg) imageFailure(doc_);
                } else {
                    image_.adoptStill(*job->image);
                    refinement_ = std::move(job->refinement);
                    if (refinement_) pendingOpenSince_ = start;
                    doc_.imageWidth = job->imageDoc.imageWidth;
                    doc_.imageHeight = job->imageDoc.imageHeight;
                    doc_.kind = PreviewKind::Image;
                }
            } else if (host || fromClipboard || !image_.reuse(doc_)) {
                image_.reset();
                const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                wicApartment_ = SUCCEEDED(apartment);
                const UINT stagedWidth = host ? host->asset.imageWidth : 0;
                const UINT stagedHeight = host ? host->asset.imageHeight : 0;
                const HRESULT decoded = !wicApartment_ && apartment != RPC_E_CHANGED_MODE ? apartment :
                    trySvg ? image_.loadSvg(doc_) : image_.load(doc_, stagedWidth, stagedHeight);
                if (FAILED(decoded)) {
                    if (hosted) {
                        hideWindow(false, HostMarker::Failed);
                        return OpenResult::Failed;
                    }
                    if (!trySvg) imageFailure(doc_);
                } else if (trySvg) doc_.kind = PreviewKind::Image;
            } else {
                lastCacheHit_ = true;
                if (trySvg) doc_.kind = PreviewKind::Image;
            }
        } else image_.reset();
        markdownSource_ = restoreMarkdownSource && doc_.kind == PreviewKind::Markdown;
        markdownStale_ = markdownSource_; // Reloaded in source mode; rebuild rendered Markdown on demand.
        svgSource_ = restoreSvgSource && doc_.kind == PreviewKind::Image && trySvg;
        if (usesText()) {
            text_.load(doc_);
        } else if (doc_.kind == PreviewKind::Markdown) {
            if (markdown_.reuse(doc_)) lastCacheHit_ = true;
            else if (job && job->prepared) markdown_.adoptPrepared(doc_, *job->prepared);
            else markdown_.load(doc_);
        }
        else if (doc_.kind == PreviewKind::Table) table_.load(doc_);
        else if (doc_.kind == PreviewKind::Pdf || usesMedia()) {
            auto request = openingRichRequest(doc_, anchor, preserveBounds);
            const bool cached = doc_.kind == PreviewKind::Pdf ? pdf_.reuse(request, doc_) :
                doc_.kind == PreviewKind::Video && media_.reuse(request, doc_);
            if (cached) {
                lastCacheHit_ = true;
            } else {
                pdf_.reset();
                media_.reset();
                if (doc_.kind != PreviewKind::Audio) pendingOpenSince_ = start;
                if (host && doc_.kind == PreviewKind::Audio) {
                    WorkerPayload metadata;
                    metadata.audioDurationMs = host->asset.durationMs;
                    media_.accept(metadata, doc_, request);
                } else startRich(std::move(request));
            }
        }
        if (restoreText && usesText()) text_.restore(textPosition, doc_);
        syncTextInput();
        if (restoreMarkdown && usesMarkdown()) markdown_.restore(markdownPosition);
        if (restoreTable && usesTable()) table_.restore(tablePosition);
        if (restoreImage && doc_.kind == PreviewKind::Image) image_.restore(imagePosition);
        const auto sized = qpcNow();
        measured.decodeUs = prepUs + elapsedUs(decode, sized);
        RECT deferred{}, predictedClient{};
        POINT predictedOrigin{};
        bool deferredPlacement = false;
        const auto place = [&]() {
            if (fullscreen_ || preserveBounds) return true;
            PreviewDocument visual;
            visual.kind = PreviewKind::Image;
            const auto& sizing = rasterMode_ == WorkerMode::Primary ? doc_ : visual;
            const auto rect = PreviewLayout::openingBounds(anchor, sizing, dpi_, style_, exStyle_);
            RECT current{};
            if (GetWindowRect(window_, &current) && EqualRect(&rect, &current)) return true;
            // On the same monitor the existing frame insets still apply.
            // Paint the new client while hidden, then move/size/show together.
            WINDOWINFO info{};
            info.cbSize = sizeof(info);
            if (first && !IsWindowVisible(window_) && !IsIconic(window_) &&
                MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST) == MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST) &&
                GetWindowInfo(window_, &info)) {
                const auto insetX = info.rcClient.left - info.rcWindow.left;
                const auto insetY = info.rcClient.top - info.rcWindow.top;
                predictedClient = {0, 0,
                    rect.right - rect.left - insetX - (info.rcWindow.right - info.rcClient.right),
                    rect.bottom - rect.top - insetY - (info.rcWindow.bottom - info.rcClient.bottom)};
                if (!IsRectEmpty(&predictedClient)) {
                    deferred = rect;
                    predictedOrigin = {rect.left + insetX, rect.top + insetY};
                    deferredPlacement = true;
                    return true;
                }
            }
            return SetWindowPos(window_, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                                SWP_NOZORDER | SWP_NOACTIVATE | SWP_DEFERERASE) != FALSE;
        };
        if (!place() || (!gfx_.ready() && !makeDeviceResources(true))) {
            hideWindow(false, HostMarker::Failed);
            return OpenResult::Failed;
        }
        // Only the parsed view is needed after sizing for read-only Office files.
        if (word && !doc_.truncated) wordCache_.sample = std::move(doc_.textBody);
        if (doc_.kind == PreviewKind::Office) std::wstring().swap(doc_.textBody);
        const auto ready = qpcNow();
        measured.layoutUs = beforeDecode + elapsedUs(sized, ready);

        const auto layout = qpcNow();
        sizeLabel_ = humanSize(doc_.fileSize, doc_.zh);
        overlay_.invalidateText();
        const std::wstring title = doc_.displayName + L" — FlashPeek";
        if (windowTitle_ != title && SetWindowTextW(window_, title.c_str())) windowTitle_ = title;
        RECT client{};
        if (deferredPlacement) client = predictedClient;
        else GetClientRect(window_, &client);
        const UINT windowDpi = GetDpiForWindow(window_);
        dpi_ = windowDpi ? windowDpi : 96;
        // Two bounded bands allow the compositor to begin while the second
        // half is drawing. Keep a single DC and retire both after the show.
        const bool firstShow = first && !IsWindowVisible(window_);
        const auto fullFrame = [&](const RECT& size) {
            return !dev_ && (firstShow || usesMarkdown()) && documentFrameFits(size.right, size.bottom) &&
                SUCCEEDED(gfx_.resize(size.right, size.bottom, dpi_, PaintSurface::Split));
        };
        bool temporaryFrame = fullFrame(client);
        if (!temporaryFrame && !resizeSurface(client) && (!recoverDevice() || !resizeSurface(client))) {
            hideWindow(false, HostMarker::Failed);
            return OpenResult::Failed;
        }
        POINT point{};
        if (GetCursorPos(&point) && (deferredPlacement || ScreenToClient(window_, &point))) {
            if (deferredPlacement) {
                point.x -= predictedOrigin.x;
                point.y -= predictedOrigin.y;
            }
            const float scale = 96.0f / static_cast<float>(dpi_);
            pointer_ = {static_cast<float>(point.x) * scale, static_cast<float>(point.y) * scale};
            pointerInside_ = PtInRect(&client, point) != FALSE;
        }
        arrange();
        measured.layoutUs += elapsedUs(layout, qpcNow());
        const auto paintStart = qpcNow();
        if (!renderFrame()) {
            temporaryFrame = false;
            if (!recoverDevice()) {
                hideWindow(false, HostMarker::Failed);
                return OpenResult::Failed;
            }
            arrange();
            if (!renderFrame()) {
                hideWindow(false, HostMarker::Failed);
                return OpenResult::Failed;
            }
        }
        measured.paintUs = elapsedUs(paintStart, qpcNow());
        firstFrameBlits_ = 0;
        presentedOnShow_ = false;
        showBlitUs_ = 0;
        const auto commitStart = qpcNow();
        if (IsIconic(window_)) ShowWindow(window_, SW_RESTORE);
        else if (!IsWindowVisible(window_)) {
            const HWND foreground = GetForegroundWindow();
            const UINT flags = provisional ? SWP_NOACTIVATE : !foreground || foreground == anchor
                ? 0u : (SWP_NOACTIVATE | (windowPinned_ ? 0u : SWP_NOZORDER));
            // Combine show and activation when allowed; don't synchronously
            // repaint exposed windows behind the preview on the opening path.
            const UINT positionFlags = deferredPlacement ? 0u : SWP_NOMOVE | SWP_NOSIZE;
            if (!SetWindowPos(window_, windowPinned_ ? HWND_TOPMOST : HWND_TOP, deferred.left, deferred.top, deferred.right - deferred.left,
                              deferred.bottom - deferred.top, SWP_SHOWWINDOW | SWP_DEFERERASE | flags | positionFlags)) {
                hideWindow(false, HostMarker::Failed);
                return OpenResult::Failed;
            }
        }
        const auto presentStart = qpcNow();
        commitUs_ = elapsedUs(commitStart, presentStart);
        if (deferredPlacement) {
            RECT actual{};
            const UINT actualDpi = GetDpiForWindow(window_);
            GetClientRect(window_, &actual);
            if (!EqualRect(&actual, &client) || (actualDpi && actualDpi != windowDpi)) {
                presentedOnShow_ = false;
                dpi_ = actualDpi ? actualDpi : 96;
                temporaryFrame = fullFrame(actual);
                if (!temporaryFrame && !resizeSurface(actual)) {
                    hideWindow(false, HostMarker::Failed);
                    return OpenResult::Failed;
                }
                arrange();
                if (!renderFrame()) {
                    hideWindow(false, HostMarker::Failed);
                    return OpenResult::Failed;
                }
            }
        }
        if (!presentedOnShow_ && !presentFrame()) {
            hideWindow(false, HostMarker::Failed);
            return OpenResult::Failed;
        }
        // Flush the completed viewport before handing control back to Explorer.
        GdiFlush();
        ValidateRect(window_, nullptr);
        // Retire the transient DIB off the show/keyboard handoff path. Only
        // the backing storage changes; layout and screen pixels remain valid.
        if (temporaryFrame && !SetTimer(window_, surfaceTimer, 35, nullptr)) retireSurface();
        measured.paintUs += showBlitUs_ + elapsedUs(presentStart, qpcNow());
        opened_ = true;
        smartWarm_ = false;
        if (first) ++generation_;
        const auto focusStart = qpcNow();
        if (!reload && !provisional) activate(anchor);
        else if (GetForegroundWindow() == window_ && !GetFocus()) SetFocus(window_);
        if (image_.overview() && !PostMessageW(window_, refineImageMessage, static_cast<WPARAM>(contentVersion_), 0) &&
            !SetTimer(window_, detailTimer, 10, nullptr)) {
            hideWindow(false, HostMarker::Failed);
            return OpenResult::Failed;
        }
        if (const auto delay = image_.animationDelay()) SetTimer(window_, animTimer, delay, nullptr);
        if (hostPath_.empty() && doc_.identity.valid && !doc_.sourcePath.empty() &&
            !SetTimer(window_, watchStartTimer, 55, nullptr))
            SetTimer(window_, sourceTimer, 1200, nullptr);
        // Large XML and Office parsers release many small allocations. Return
        // empty LFH pages after first paint, even during continuous browsing.
        if (trySvg || word || parseText || catalog || (image && doc_.identity.size >= 4u * 1024 * 1024))
            SetTimer(window_, heapTimer, 90, nullptr);
        const auto done = qpcNow();
        focusUs_ = elapsedUs(focusStart, done);
        measured.totalReadyUs = elapsedUs(start, done);
        timings_ = measured;
        if (hosted) {
            writeHostProtocolMarker(hostPath_, HostMarker::Presented);
            if (!pendingOpenSince_) hostReady();
        }
        // A nested message loop during activation may have consumed the wake.
        if (richRequest_) {
            const auto signal = richQueue_.signal();
            if (!signal || WaitForSingleObject(signal, 0) == WAIT_OBJECT_0)
                PostMessageW(window_, richReadyMessage, reinterpret_cast<WPARAM>(signal), 0);
        }
        if (folderTotals_) {
            try {
                if (SetTimer(window_, folderTimer, 50, nullptr)) {
                    std::thread([job = folderTotals_, path = doc_.sourcePath] {
                        try { job->result = scanFolderOverview(path, 0, 400, true, &job->cancel); }
                        catch (...) {}
                        job->ready.store(true, std::memory_order_release);
                    }).detach();
                } else folderTotals_.reset();
            } catch (...) { KillTimer(window_, folderTimer); folderTotals_.reset(); }
        }
        return OpenResult::Opened;
    } catch (...) {
        hideWindow(false, HostMarker::Failed);
        return OpenResult::Failed;
    }
}

void PreviewWindow::closeDoc(PreviewKind keep, HostMarker terminal) {
    closeSearch(false);
    if (window_) {
        KillTimer(window_, saveTimer);
        KillTimer(window_, scrollTimer);
        KillTimer(window_, tipTimer);
        KillTimer(window_, zoomTimer);
        KillTimer(window_, pdfRasterTimer);
        KillTimer(window_, richTimer);
        KillTimer(window_, mediaTimer);
        KillTimer(window_, animTimer);
        KillTimer(window_, surfaceTimer);
        KillTimer(window_, detailTimer);
        KillTimer(window_, sourceTimer);
        KillTimer(window_, watchStartTimer);
        KillTimer(window_, toastTimer);
        KillTimer(window_, pdfAuxTimer);
        if (GetCapture() == window_) ReleaseCapture();
    }
    drag_ = Drag::None;
    pdfAuxActive_ = false;
    pdfCopyPage_ = 0;
    if (folderTotals_) {
        folderTotals_->cancel = true;
        folderTotals_.reset();
        KillTimer(window_, folderTimer);
    }
    sourceWatcher_.stop();
    if (refinement_) {
        refinement_->ticket.cancelled->store(true);
        refinement_.reset();
    }
    detailTried_ = false;
    workerRaster_.reset();
    workerView_.reset();
    workerRasterFailed_ = false;
    rasterMode_ = WorkerMode::Primary;
    text_.reset();
    syncTextInput();
    if (keep == PreviewKind::Image && image_.cacheable()) image_.idle();
    else image_.reset();
    richQueue_.cancel();
    pendingOpenSince_ = 0;
    const bool retiredPlayback = media_.runtimeUsed();
    media_.reset(keep == PreviewKind::Video);
    // MFPlayer shuts down synchronously. COM may still have received a
    // queued release from a decoder; allow a later unused-library sweep.
    if (window_ && retiredPlayback) SetTimer(window_, mediaReleaseTimer, 1000, nullptr);
    pdf_.reset(keep == PreviewKind::Pdf);
    richRequest_.reset();
    staged_ = {};
    if (!hostPath_.empty()) {
        try { writeHostProtocolMarker(hostPath_, terminal); } catch (...) {}
        std::wstring().swap(hostPath_);
    }
    hostReady_ = hostLegacyLocate_ = false;
    std::wstring().swap(graphLabel_);
    std::wstring().swap(linkedSourcePath_);
    table_.reset();
    if (keep == PreviewKind::Office && !opened_) {
        wordCache_.identity = doc_.identity;
        wordCache_.path = doc_.sourcePath;
        wordCache_.model = markdown_.takeModel();
    } else wordCache_ = {};
    if (keep == PreviewKind::Markdown && markdown_.cacheable()) markdown_.idle();
    else markdown_.reset();
    markdownSource_ = markdownStale_ = svgSource_ = false;
    keepDraft_ = confirmReload_ = false;
    sourceNotice_ = SourceNotice::None;
    if (wicApartment_) {
        wicApartment_ = false;
        wicRetirePending_ = true;
        CoUninitialize();
    }
    if (!opened_ && keep != PreviewKind::None) idleCachePath_ = std::move(doc_.sourcePath);
    doc_ = {};
    selection_ = {};
    std::wstring().swap(sizeLabel_);
    std::wstring().swap(zoomLabel_);
    std::wstring().swap(toast_);
    buttons_.clear();
    hover_ = pressed_ = focus_ = Action::None;
    pendingSurrogate_ = 0;
    suppressReturn_ = false;
    wheelRemainder_ = 0;
    tipShown_ = false;
}

bool PreviewWindow::draftVeto() {
    if (!text_.dirty()) return false;
    text_.veto();
    redraw();
    return true;
}

void PreviewWindow::evictIdleCache() noexcept {
    wordCache_ = {};
    image_.reset();
    pdf_.reset();
    media_.reset();
    markdown_.reset();
    std::wstring().swap(idleCachePath_);
}

void PreviewWindow::reclaimIdle() noexcept {
    clearDirectoryIndex();
    reclaimAt_ = 0;
    KillTimer(window_, trimTimer);
    if (!idleCachePath_.empty()) evictIdleCache();
    richQueue_.cancel();
    if (residencyMode_ != ResidencyMode::Instant && !smartWarm_) releaseDevice();
    if (std::exchange(wicRetirePending_, false)) MediaRenderer::retireRuntime();
    // Don't initialize the LFH cache on a text-only resident to do an idle sweep.
    HeapCompact(GetProcessHeap(), 0);
    if (!smartWarm_ && residencyMode_ != ResidencyMode::Instant) D2DContext::trimWorkingSet();
}

bool PreviewWindow::hideWindow(bool restoreFocus, HostMarker terminal) {
    if (draftVeto()) return false;
    documents_.cancel();
    if (!window_) return true;
    peeking_ = false;
    const bool wasOpen = opened_;
    const bool wasForeground = GetForegroundWindow() == window_;
    const HWND previous = returnFocus_;
    returnFocus_ = nullptr;
    opened_ = false;
    if (!SetWindowPos(window_, nullptr, 0, 0, 0, 0, SWP_HIDEWINDOW | SWP_NOACTIVATE | SWP_NOZORDER |
                      SWP_NOMOVE | SWP_NOSIZE | SWP_DEFERERASE)) ShowWindow(window_, SW_HIDE);
    if (restoreFocus && wasForeground && previous && IsWindowVisible(previous) && !IsIconic(previous))
        activateWindow(previous);
    const bool svg = doc_.extension == L"svg";
    const bool reusable = (doc_.kind == PreviewKind::Image && !svg && !svgSource_ && image_.cacheable()) ||
        (doc_.kind == PreviewKind::Markdown && !markdownSource_ && markdown_.cacheable()) ||
        (doc_.kind == PreviewKind::Office && (doc_.extension == L"doc" || doc_.extension == L"docx") &&
         doc_.identity.valid && !doc_.truncated && WordCache::fits(markdown_.model())) ||
        (doc_.kind == PreviewKind::Pdf && doc_.pdfPage != 0) ||
        (doc_.kind == PreviewKind::Video && doc_.mediaHasVideo);
    const auto keep = reusable && residencyMode_ != ResidencyMode::LowMemory && wasOpen && hostPath_.empty() &&
        terminal == HostMarker::Closed && !doc_.sourcePath.empty() ? doc_.kind : PreviewKind::None;
    if (keep == PreviewKind::None) std::wstring().swap(idleCachePath_);
    const size_t retained = keep == PreviewKind::Image ? image_.surfaceBytes() :
        keep == PreviewKind::Video ? media_.cachedBytes() : keep == PreviewKind::Pdf ? pdf_.cachedBytes() :
        keep == PreviewKind::Markdown ? doc_.textBody.size() * sizeof(wchar_t) +
            markdown_.model().blocks.capacity() * sizeof(MarkdownBlock) : 0;
    closeDoc(keep, terminal);
    std::vector<FolderLevel>().swap(folderTrail_);
    if (fullscreen_) {
        fullscreen_ = false;
        SetWindowLongPtrW(window_, GWL_STYLE, style_);
        SetWindowPos(window_, nullptr, normalBounds_.left, normalBounds_.top,
                     normalBounds_.right - normalBounds_.left, normalBounds_.bottom - normalBounds_.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
        D2DContext::setWindowAppearance(window_, dark_, false);
    }
    // Keep only the 1x1 DC and its chrome fonts when we are actually
    // returning to Explorer. Foreground loss still tears the device down.
    wchar_t cls[48]{};
    if (previous && previous == GetForegroundWindow() && residencyMode_ == ResidencyMode::Smart)
        GetClassNameW(previous, cls, ARRAYSIZE(cls));
    smartWarm_ = gfx_.ready() && (!wcscmp(cls, L"CabinetWClass") || !wcscmp(cls, L"Progman") ||
                                  !wcscmp(cls, L"WorkerW"));
    if ((!smartWarm_ && residencyMode_ != ResidencyMode::Instant) ||
        (gfx_.ready() && FAILED(gfx_.resize(1, 1, dpi_, PaintSurface::PlainText)))) releaseDevice();
    if (wasOpen && ended_) ended_(generation_);
    // Text and the device backing store are gone now. Only a reusable file's
    // payload can keep the second reclamation tier waiting a little longer.
    const UINT delay = svg ? 50 : keep == PreviewKind::None ? deepIdleDelayMs : reuseDelay(retained, previewReuseMs);
    reclaimAt_ = GetTickCount64() + delay;
    if (!SetTimer(window_, trimTimer, delay, nullptr)) reclaimIdle();
    return true;
}

void PreviewWindow::setResidencyMode(ResidencyMode mode) noexcept {
    residencyMode_ = mode;
    smartWarm_ = false;
    if (opened_) return;
    if (mode == ResidencyMode::LowMemory) {
        if (window_) reclaimIdle();
    } else if (mode == ResidencyMode::Instant) {
        if (create() && !gfx_.ready()) makeDeviceResources(true);
    } else if (mode == ResidencyMode::Smart) {
        releaseDevice();
        D2DContext::trimWorkingSet();
    }
}

void PreviewWindow::prewarmSmart() {
    if (opened_ || opening_ || residencyMode_ != ResidencyMode::Smart) return;
    // Warm the HWND, DC and shared chrome fonts, not the previous file's pixels.
    if (create() && !gfx_.ready() && makeDeviceResources(true)) {
        // Realize the selected fonts here; CreateFont alone defers mapping
        // and metric acquisition to the first actual measurement.
        const auto saved = GetCurrentObject(gfx_.dc(), OBJ_FONT);
        for (HFONT font : {gfx_.font(UiFont::Title), gfx_.font(UiFont::Meta), gfx_.font(UiFont::Icon),
                          gfx_.font(UiFont::Normal), gfx_.bodyFont(true, 1)}) {
            gfx_.selectFont(font);
            TEXTMETRICW metrics{};
            GetTextMetricsW(gfx_.dc(), &metrics);
        }
        if (saved) SelectObject(gfx_.dc(), saved);
    }
    smartWarm_ = gfx_.ready();
}

void PreviewWindow::trimIdle() noexcept {
    if (opened_ || opening_ || residencyMode_ == ResidencyMode::Instant || !smartWarm_) return;
    smartWarm_ = false;
    releaseDevice();
    D2DContext::trimWorkingSet();
}

void PreviewWindow::activate(HWND expected) {
    const HWND foreground = GetForegroundWindow();
    if (foreground && foreground != window_ && expected && foreground != expected) return;
    activateWindow(window_);
    if (GetForegroundWindow() == window_ && GetFocus() != window_) SetFocus(window_);
}

bool PreviewWindow::usesText() const noexcept {
    return doc_.kind == PreviewKind::Text || doc_.kind == PreviewKind::Graphviz ||
        (doc_.kind == PreviewKind::Markdown && markdownSource_) || (doc_.kind == PreviewKind::Image && svgSource_);
}
bool PreviewWindow::usesTable() const noexcept {
    return doc_.kind == PreviewKind::Table || doc_.kind == PreviewKind::Folder || doc_.kind == PreviewKind::Archive ||
        doc_.kind == PreviewKind::Sqlite || table_.hasSheets();
}
bool PreviewWindow::usesMarkdown() const noexcept {
    return (doc_.kind == PreviewKind::Markdown && !markdownSource_) || doc_.kind == PreviewKind::Notebook ||
        (doc_.kind == PreviewKind::Office && !table_.hasSheets());
}
bool PreviewWindow::usesMedia() const noexcept {
    return doc_.kind == PreviewKind::Video || doc_.kind == PreviewKind::Audio;
}
RasterView* PreviewWindow::raster() noexcept {
    if (rasterMode_ != WorkerMode::Primary) return &workerView_;
    if (doc_.kind == PreviewKind::Pdf) return &pdf_.view();
    if (doc_.kind == PreviewKind::Video && !media_.playingSurface()) return &media_.view();
    return nullptr;
}

WorkerRequest PreviewWindow::openingRichRequest(const PreviewDocument& source, HWND anchor, bool preserveBounds) const {
    WorkerRequest request{source.kind, source.sourcePath, source.identity};
    if (source.kind != PreviewKind::Pdf && source.kind != PreviewKind::Video) return request;
    UINT dpi = dpi_;
    RECT client{};
    if (fullscreen_ || preserveBounds) {
        GetClientRect(window_, &client);
    } else {
        const auto bounds = PreviewLayout::openingBounds(anchor, source, dpi, style_, exStyle_);
        UINT monitorDpi = 0, dpiY = 0;
        if (SUCCEEDED(GetDpiForMonitor(MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST),
                                      MDT_EFFECTIVE_DPI, &monitorDpi, &dpiY)) && monitorDpi) dpi = monitorDpi;
        RECT frame{};
        AdjustWindowRectExForDpi(&frame, style_, FALSE, exStyle_, dpi);
        client.right = (bounds.right - bounds.left) - (frame.right - frame.left);
        client.bottom = (bounds.bottom - bounds.top) - (frame.bottom - frame.top);
    }
    const float dip = 96.0f / static_cast<float>(dpi);
    const float width = static_cast<float>(client.right) * dip;
    const float body = static_cast<float>(client.bottom) * dip - tokens_.metrics.topBarHeight;
    if (source.kind == PreviewKind::Pdf) {
        // Allow for the page inset, but not the optional rail until the page count is known.
        setRasterSize(request, rasterRequestSize(width - 12.0f, body, dpi));
    } else {
        // The video's transport sits below the poster. Small windows omit it.
        const float bottom = std::min(tokens_.spacing.lg, body * .1f);
        const float timeline = tokens_.metrics.mediaTimelineHeight;
        const float height = width >= 180.0f && body - bottom >= timeline + 49.0f && body > timeline + 70.0f + bottom ?
            body - bottom - timeline - 70.0f : body;
        setRasterSize(request, rasterRequestSize(width, height, dpi));
    }
    return request;
}

void PreviewWindow::startRich(uint32_t page) {
    WorkerRequest request{doc_.kind, doc_.sourcePath, doc_.identity, page};
    request.mode = rasterMode_;
    if (rasterMode_ == WorkerMode::Raw) { request.width = 1440; request.height = 1080; }
    if (rasterMode_ == WorkerMode::Font) { request.width = 960; request.height = 640; }
    if (doc_.kind == PreviewKind::Pdf) {
        const auto view = pdf_.content();
        setRasterSize(request, rasterRequestSize(view.right - view.left, view.bottom - view.top, dpi_,
                                                 pdfRasterTier(pdf_.view().scale())));
    }
    startRich(std::move(request));
}

void PreviewWindow::startRich(WorkerRequest request) {
    if (request.kind == PreviewKind::Pdf) {
        if (richRequest_ && richRequest_->kind == request.kind && richRequest_->page == request.page &&
            richRequest_->width >= request.width && richRequest_->height >= request.height &&
            sameIdentity(richRequest_->identity, request.identity)) return;
        pdfCopyPage_ = 0;
        pdf_.requested(request.page);
    }
    if (request.kind == PreviewKind::Video) media_.probe(request);
    queueRich(std::move(request));
}

void PreviewWindow::zoomPdf(int direction) noexcept {
    pdf_.view().zoom(direction);
    if (direction > 0 && pdf_.view().scale() > 1.0f) SetTimer(window_, pdfRasterTimer, pdfRasterDelayMs, nullptr);
}

void PreviewWindow::refreshPdfRaster() {
    if (opened_ && !opening_ && doc_.kind == PreviewKind::Pdf && richRequest_) return;
    KillTimer(window_, pdfRasterTimer);
    if (!opened_ || opening_ || IsIconic(window_) || doc_.kind != PreviewKind::Pdf || !doc_.pdfPage) return;
    const auto view = pdf_.content();
    const auto size = rasterRequestSize(view.right - view.left, view.bottom - view.top, dpi_,
                                        pdfRasterTier(pdf_.view().scale()));
    const auto current = pdf_.view().requestSize();
    if (size.cx <= current.cx && size.cy <= current.cy) return;
    WorkerRequest request{doc_.kind, doc_.sourcePath, doc_.identity, doc_.pdfPage};
    setRasterSize(request, {std::max(size.cx, current.cx), std::max(size.cy, current.cy)});
    // Keep the page, selection and zoom live while its sharper raster is produced.
    queueRich(std::move(request));
}

void PreviewWindow::queueRich(WorkerRequest request) {
    richRequest_ = request;
    // An initial open publishes its generation only after successful presentation.
    richGeneration_ = generation_ + (opening_ && !opened_ ? 1 : 0);
    richVersion_ = contentVersion_;
    richQueue_.request(std::move(request), window_);
    SetTimer(window_, richTimer, media_.probing() ? 15 : 250, nullptr);
    if (!richQueue_.signal()) PostMessageW(window_, richReadyMessage, 0, 0);
}

void PreviewWindow::pollRich() {
    if (!opened_ || opening_ || !richRequest_ ||
        richGeneration_ != generation_ || richVersion_ != contentVersion_) return;
    const bool probing = media_.probing();
    const bool poster = doc_.kind == PreviewKind::Video && richRequest_->mode == WorkerMode::Primary &&
        media_.pollPoster(doc_);
    if (poster) {
        richQueue_.cancel();
        lastCacheHit_ = true;
    } else if (probing && !media_.probing()) SetTimer(window_, richTimer, 250, nullptr);
    auto payload = poster ? std::optional<WorkerPayload>{WorkerPayload{}} : richQueue_.poll();
    if (!payload && richQueue_.signal()) return;
    KillTimer(window_, richTimer);
    if (!payload) {
        payload.emplace();
        payload->kind = doc_.kind;
    }
    const auto decoded = qpcNow();
    if (rasterMode_ != WorkerMode::Primary)
        workerRasterFailed_ = !payload->result || !workerRaster_.store(std::move(payload->result.frame), *richRequest_);
    else if (doc_.kind == PreviewKind::Pdf) pdf_.accept(*payload, doc_, *richRequest_);
    else if (usesMedia()) {
        if (richRequest_->mode == WorkerMode::VideoFrame) {
            if (!media_.acceptStep(richRequest_->timestampMs, std::move(payload->result.frame)))
                showToast(doc_.zh ? L"无法定位此帧" : L"Could not load this frame");
        } else if (richRequest_->mode == WorkerMode::VideoCopy) {
            if (clipboardSequence_ == GetClipboardSequenceNumber()) {
                const bool copied = payload->result && media_.copyFrame(window_, payload->result.frame);
                showToast(copied ? (doc_.zh ? L"已复制当前帧" : L"Frame copied") :
                    (doc_.zh ? L"无法复制当前帧" : L"Could not copy this frame"));
            }
        } else if (!poster) media_.accept(*payload, doc_, *richRequest_);
    }
    richRequest_.reset();
    const auto arranged = qpcNow();
    if (pendingOpenSince_) {
        timings_.decodeUs += payload->decodeUs + elapsedUs(decoded, arranged);
        arrange();
        const auto paint = qpcNow();
        timings_.layoutUs += elapsedUs(arranged, paint);
        const bool painted = renderFrame() && presentFrame();
        if (painted) ValidateRect(window_, nullptr);
        else if (!hostPath_.empty()) { hideWindow(false, HostMarker::Failed); return; }
        const auto ready = qpcNow();
        timings_.paintUs += elapsedUs(paint, ready);
        timings_.totalReadyUs = elapsedUs(pendingOpenSince_, ready);
        pendingOpenSince_ = 0;
        hostReady();
    } else redraw();
}

bool PreviewWindow::waitForContent() {
    const auto version = contentVersion_;
    const auto deadline = GetTickCount64() + 12000;
    while (opened_ && version == contentVersion_ && pendingOpenSince_) {
        pollRich();
        if (!pendingOpenSince_) break;
        const auto now = GetTickCount64();
        if (now >= deadline) return false;
        const auto event = richQueue_.signal();
        const auto result = MsgWaitForMultipleObjectsEx(event ? 1u : 0u, event ? &event : nullptr,
            static_cast<DWORD>(deadline - now), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (result == WAIT_FAILED || result == WAIT_TIMEOUT) return false;
        MSG message{};
        while (opened_ && version == contentVersion_ && pendingOpenSince_ &&
               PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                PostQuitMessage(static_cast<int>(message.wParam));
                return false;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return opened_ && version == contentVersion_;
}

void PreviewWindow::turnPdf(int direction) {
    if (const auto page = pdf_.turn(direction)) { startRich(page); redraw(); }
}

void PreviewWindow::wakePdfAux() {
    if (!pdfAuxActive_ && doc_.kind == PreviewKind::Pdf && pdf_.hasPendingWork())
        pdfAuxActive_ = SetTimer(window_, pdfAuxTimer, 25, nullptr) != 0;
}

void PreviewWindow::tickPdfAux() {
    if (opened_ && !opening_ && doc_.kind == PreviewKind::Pdf) {
        if (pdf_.poll()) redraw();
        if (pdfCopyPage_ && clipboardSequence_ != GetClipboardSequenceNumber()) pdfCopyPage_ = 0;
        if (pdfCopyPage_ && pdfCopyPage_ == pdf_.page()) {
            if (const auto text = pdf_.copyCurrentPageData(); !text.empty()) {
                pdfCopyPage_ = 0;
                if (copyUnicodeText(window_, text)) showToast(doc_.zh ? L"已复制页面文字" : L"Page text copied");
                else showToast(doc_.zh ? L"无法复制" : L"Could not copy");
            } else if (!pdf_.textPending()) {
                pdfCopyPage_ = 0;
                showToast(doc_.zh ? L"此页没有可复制的文字" : L"No copyable text on this page");
            }
        }
        if (pdf_.hasPendingWork()) return;
    }
    KillTimer(window_, pdfAuxTimer);
    pdfAuxActive_ = false;
}

void PreviewWindow::copyPdfPage() {
    const auto selection = pdf_.copyText();
    const auto text = pdf_.searchOpen() && !selection.empty() ? selection : pdf_.copyCurrentPageData();
    if (!text.empty()) {
        if (copyUnicodeText(window_, text)) showToast(doc_.zh ? L"已复制页面文字" : L"Page text copied");
        else showToast(doc_.zh ? L"无法复制" : L"Could not copy");
        return;
    }
    pdfCopyPage_ = pdf_.page();
    clipboardSequence_ = GetClipboardSequenceNumber();
    const bool expected = pdf_.requestText();
    wakePdfAux();
    if (!expected || !pdfAuxActive_) {
        pdfCopyPage_ = 0;
        showToast(doc_.zh ? L"此页没有可复制的文字" : L"No copyable text on this page");
    }
}

void PreviewWindow::queueVideoFrame(WorkerMode mode, uint64_t timestamp) {
    WorkerRequest request{doc_.kind, doc_.sourcePath, doc_.identity, 1, 1280, 720};
    request.mode = mode;
    request.timestampMs = timestamp;
    queueRich(std::move(request));
}

void PreviewWindow::stepMedia(int direction) {
    if (doc_.kind != PreviewKind::Video || pendingOpenSince_) return;
    if (const auto time = media_.stepTimestamp(direction)) queueVideoFrame(WorkerMode::VideoFrame, *time);
    redraw();
}

void PreviewWindow::copyMedia() {
    if (doc_.kind != PreviewKind::Video || pendingOpenSince_) return;
    if (media_.copyFrame(window_)) showToast(doc_.zh ? L"已复制当前帧" : L"Frame copied");
    else if (const auto time = media_.copyTimestamp()) {
        // Don't replace an outstanding step: its frame can be copied once visible.
        if (richRequest_ && richRequest_->mode == WorkerMode::VideoFrame) return;
        clipboardSequence_ = GetClipboardSequenceNumber();
        queueVideoFrame(WorkerMode::VideoCopy, *time);
    } else showToast(doc_.zh ? L"无法复制当前帧" : L"Could not copy this frame");
}

void PreviewWindow::cancelVideoFrame() noexcept {
    if (richRequest_ && richRequest_->mode == WorkerMode::VideoFrame) {
        richQueue_.cancel();
        richRequest_.reset();
        KillTimer(window_, richTimer);
    }
}

void PreviewWindow::toggleMarkdown() {
    if (doc_.kind != PreviewKind::Markdown) return;
    if (markdownSource_) {
        if (draftVeto()) return;
        closeSearch();
        if (markdownStale_) markdown_.load(doc_, true);
        markdownStale_ = false;
        text_.reset();
        markdownSource_ = false;
    } else {
        markdownSource_ = true;
        text_.load(doc_);
        if (doc_.editable && !doc_.readOnly) text_.toggleEdit(doc_);
        const auto heading = markdown_.currentHeading();
        if (!heading.empty()) {
            const auto at = doc_.textBody.find(heading);
            if (at != doc_.textBody.npos) text_.jumpTo(at);
        }
    }
    focus_ = Action::None;
    redraw();
}

void PreviewWindow::toggleSvg() {
    if (doc_.kind != PreviewKind::Image || doc_.extension != L"svg") return;
    svgSource_ = !svgSource_;
    if (svgSource_) text_.load(doc_);
    else {
        closeSearch();
        text_.reset();
    }
    redraw();
}

void PreviewWindow::checkSource() {
    if (saving_.valid()) return; // Reconcile after publishing the replacement identity.
    if (!opened_ || opening_ || !hostPath_.empty() || !doc_.identity.valid) return;
    const auto current = probeSource(doc_.sourcePath);
    if (!current.valid) {
        if (sourceNotice_ != SourceNotice::Unavailable) onExternalSourceChange(false);
    } else if (!sameIdentity(current, doc_.identity)) {
        if (sourceNotice_ != SourceNotice::Changed) onExternalSourceChange(true);
    } else if (sourceNotice_ == SourceNotice::Unavailable) {
        // A transient disconnect did not change this version. Reopen clean
        // previews to restart a decoder that may have paused on missing input.
        onExternalSourceChange(true);
    }
}

void PreviewWindow::startSourceWatch() {
    if (!opened_ || opening_ || !hostPath_.empty() || !doc_.identity.valid) return;
    const auto hwnd = window_;
    const auto version = static_cast<WPARAM>(contentVersion_);
    bool watching = false;
    try {
        watching = sourceWatcher_.start(doc_.sourcePath, doc_.identity, [hwnd, version](bool available) {
            PostMessageW(hwnd, sourceChangeMessage, version, static_cast<LPARAM>(available));
        });
    } catch (...) {}
    if (!watching) SetTimer(window_, sourceTimer, 1200, nullptr);
}

void PreviewWindow::onExternalSourceChange(bool available) {
    if (!opened_ || opening_ || !hostPath_.empty() || !doc_.identity.valid) return;
    if (peeking_) return; // Key-up validates the source before committing.
    if (available && !text_.dirty() && !documents_.pending()) {
        reloadSource(false);
        return;
    }
    sourceNotice_ = available ? SourceNotice::Changed : SourceNotice::Unavailable;
    confirmReload_ = false;
    KillTimer(window_, saveTimer);
    redraw();
}

void PreviewWindow::reloadSource(bool discardDraft) {
    if (saving_.valid()) return;
    if (!opened_ || opening_ || doc_.sourcePath.empty() || !hostPath_.empty() || (text_.dirty() && !discardDraft))
        return;
    const auto path = doc_.sourcePath;
    const auto originalVersion = contentVersion_;
    const auto version = probeSource(path);
    // Guard against an inaccessible file or a second replacement while
    // building the new model. The current view and any draft remain live.
    const bool readable = [&] {
        if (!version.valid) return false;
        const auto input = LocalInput::open(path, version);
        return input && (doc_.readOnlyReason != L"directory-link" ||
            (!linkedSourcePath_.empty() && pathEqual(linkedSourcePath_, input.path)));
    }();
    if (readable && showDocumentImpl(path, requestedReadOnly_, window_, selection_, 0, &version) == OpenResult::Opened)
        return;
    if (opened_ && contentVersion_ == originalVersion) onExternalSourceChange(false);
}

void PreviewWindow::arrangeSourceNotice() {
    sourceNoticeBounds_ = sourceNoticeLabel_ = {};
    if (sourceNotice_ == SourceNotice::None) return;
    const float width = viewport_.right;
    const bool draft = text_.dirty();
    const bool narrow = width < (draft ? 620.0f : 438.0f);
    const float top = viewport_.bottom - (narrow ? 61.0f : 37.0f);
    const float buttonTop = narrow ? top + 26 : top + 4;
    float right = width - 8.0f;
    const auto add = [&](Action key, float size, const wchar_t* en, const wchar_t* zh) {
        if (draft && width < 312.0f) size *= std::clamp((width - 24.0f) / 280.0f, .75f, 1.0f);
        const auto label = doc_.zh ? zh : en;
        buttons_.add({key, {right - size, buttonTop, right, viewport_.bottom - 4.0f}, label, label});
        right -= size + 4.0f;
    };
    if (sourceNotice_ == SourceNotice::Unavailable) add(Action::RetrySource, 66, L"Retry", L"重试");
    else if (confirmReload_) add(Action::ReloadSource, 120, L"Discard & reload", L"丢弃并重载");
    else add(Action::ReloadSource, 68, L"Reload", L"重新加载");
    if (draft) {
        add(Action::KeepDraft, 80, L"Keep draft", L"保留草稿");
        add(Action::CopyDraft, 80, L"Copy draft", L"复制草稿");
    }
    sourceNoticeBounds_ = {0, top, width, viewport_.bottom};
    sourceNoticeLabel_ = {10, top + 2, narrow ? width - 8.0f : right - 4.0f,
        narrow ? top + 25 : viewport_.bottom - 2.0f};
}

void PreviewWindow::openTableChild() {
    if (!hostPath_.empty()) return;
    auto path = table_.childPath(doc_);
    if (path.empty() || folderTrail_.size() >= 64) return;
    if (openHtmlInBrowser(path)) return;
    folderTrail_.push_back({doc_.sourcePath, table_.position()});
    movingWithinFolder_ = true;
    struct Reset { bool& value; ~Reset() { value = false; } } reset{movingWithinFolder_};
    const auto version = contentVersion_;
    if (showDocument(path, requestedReadOnly_, window_) != OpenResult::Opened &&
        version == contentVersion_ && !folderTrail_.empty())
        folderTrail_.pop_back();
}

void PreviewWindow::backToFolder() {
    if (folderTrail_.empty() || draftVeto()) return;
    const auto level = folderTrail_.back();
    movingWithinFolder_ = true;
    struct Reset { bool& value; ~Reset() { value = false; } } reset{movingWithinFolder_};
    if (showDocument(level.path, requestedReadOnly_, window_) != OpenResult::Opened || folderTrail_.empty()) return;
    folderTrail_.pop_back();
    if (doc_.kind == PreviewKind::Folder) table_.restore(level.position);
    redraw();
}

void PreviewWindow::hostReady() {
    if (!hostPath_.empty() && !hostReady_)
        hostReady_ = writeHostProtocolMarker(hostPath_, HostMarker::Ready);
}

void PreviewWindow::loadPhase3(std::optional<HostProtocolRequest>& host, DocumentJob* prepared) {
    switch (doc_.kind) {
    case PreviewKind::Sqlite: {
        auto data = host ? std::move(*host->sqlite) : std::move(prepared->sqlite);
        if (!data.noticeCode.empty()) {
            if (data.noticeCode == L"unsupported-type") data.noticeCode = L"unsupported";
            setPhase3Notice(doc_, std::move(data.noticeCode));
        } else table_.loadSqlite(doc_, std::move(data), 0, !host);
        break;
    }
    case PreviewKind::Office:
        if (host) markdown_.load(doc_);
        else {
            auto& office = prepared->office;
            if (!office.noticeCode.empty()) setPhase3Notice(doc_, std::move(office.noticeCode));
            else {
                doc_.truncated = office.truncated;
                if (office.kind == OfficeKind::Excel) {
                    if (office.sheets.empty()) setPhase3Notice(doc_, L"invalid-office");
                    else table_.loadWorkbook(doc_, std::move(office.sheets));
                } else {
                    doc_.textBody = std::move(office.markdown);
                    if (prepared->slides) markdown_.load(std::move(prepared->model), doc_.truncated, false, true);
                    else markdown_.load(doc_);
                    if (office.kind == OfficeKind::PowerPoint) markdown_.toggleOutline();
                }
            }
        }
        break;
    case PreviewKind::Notebook: {
        auto book = host ? std::move(*host->notebook) : std::move(prepared->notebook);
        if (!book.noticeCode.empty()) setPhase3Notice(doc_, std::move(book.noticeCode));
        else markdown_.load(notebookMarkdown(std::move(book), doc_.zh), doc_.truncated);
        break;
    }
    case PreviewKind::Graphviz: {
        auto graph = host ? stagedGraph(doc_.textBody, doc_.truncated) : readGraphviz(doc_.sourcePath);
        if (graph.status == GraphvizStatus::InvalidText) setPhase3Notice(doc_, L"invalid-text");
        else {
            graphLabel_ = graphSummary(graph, doc_.zh);
            doc_.lineNumbers = true;
            doc_.textBody = std::move(graph.source);
        }
        break;
    }
    case PreviewKind::Folder: case PreviewKind::Archive:
        if (host) table_.loadOverview(doc_, hostOverview(std::move(*host->overview)));
        else {
            const bool pending = prepared->overview.statisticsPending;
            table_.loadOverview(doc_, std::move(prepared->overview));
            if (pending) {
                folderTotals_ = std::make_shared<FolderTotals>();
                folderTotals_->version = contentVersion_;
            }
        }
        break;
    default: break;
    }
}

void PreviewWindow::pollFolderTotals() {
    if (!folderTotals_ || !folderTotals_->ready.load(std::memory_order_acquire)) return;
    KillTimer(window_, folderTimer);
    auto totals = std::exchange(folderTotals_, {});
    if (opened_ && totals->version == contentVersion_ && !totals->cancel &&
        doc_.kind == PreviewKind::Folder && !totals->result.kind.empty()) {
        table_.updateFolderSummary(doc_.zh, totals->result);
        overlay_.invalidateText();
        redraw();
    }
}

void PreviewWindow::selectCatalog(size_t index) {
    if (doc_.kind == PreviewKind::Sqlite && hostPath_.empty()) {
        if (prepareDepth_ >= 4 || opening_) return;
        const auto version = contentVersion_;
        auto job = std::make_shared<DocumentJob>();
        job->kind = PreviewKind::Sqlite;
        job->input = doc_.sourcePath;
        job->index = index;
        const bool ready = prepareDocument(documents_, prepareDepth_, job);
        if (!ready || !opened_ || version != contentVersion_ ||
            !sameIdentity(doc_.identity, probeSource(job->input))) return;
        auto& data = job->sqlite;
        if (!data.noticeCode.empty()) setPhase3Notice(doc_, std::move(data.noticeCode));
        else table_.loadSqlite(doc_, std::move(data), index, true);
    } else if (table_.hasSheets() && hostPath_.empty() && doc_.extension == L"xlsx") {
        if (prepareDepth_ >= 4 || opening_) return;
        const auto version = contentVersion_;
        auto job = std::make_shared<DocumentJob>();
        job->kind = PreviewKind::Office;
        job->input = doc_.sourcePath;
        job->index = index;
        if (!prepareDocument(documents_, prepareDepth_, job) || !opened_ || version != contentVersion_ ||
            !sameIdentity(doc_.identity, probeSource(job->input))) return;
        if (!job->office.noticeCode.empty() || index >= job->office.sheets.size()) {
            showToast(doc_.zh ? L"无法加载工作表" : L"Could not load sheet");
            return;
        }
        doc_.truncated = job->office.truncated;
        table_.loadWorkbook(doc_, std::move(job->office.sheets), index);
    } else if (table_.hasSheets()) table_.selectSheet(doc_, index);
    redraw();
}

void PreviewWindow::syncTheme() {
    const bool dark = isSystemDarkTheme();
    if (window_ && (!appearanceSet_ || dark != dark_)) {
        D2DContext::setWindowAppearance(window_, dark, fullscreen_);
        appearanceSet_ = true;
    }
    dark_ = dark;
    reducedMotion_ = isSystemReducedMotion();
    if (searchBox_) InvalidateRect(searchBox_, nullptr, TRUE);
    redraw();
}

void PreviewWindow::showSearch(bool pageJump) {
    if (searchBox_ && pageJump_ != pageJump) closeSearch(false);
    if (!searchBox_) {
        const HWND edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | (pageJump ? ES_NUMBER : 0),
                                          0, 0, 0, 0, window_, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!edit) return;
        if (!SetWindowSubclass(edit, searchProcedure, 1, reinterpret_cast<DWORD_PTR>(this))) {
            DestroyWindow(edit);
            return;
        }
        searchBox_ = edit;
        pageJump_ = pageJump;
        if (doc_.kind == PreviewKind::Pdf && !pageJump) pdf_.setSearchOpen(true);
        SendMessageW(edit, EM_LIMITTEXT, pageJump ? 10 : 256, 0);
        SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
        SendMessageW(edit, EM_SETCUEBANNER, TRUE,
            reinterpret_cast<LPARAM>(pageJump ? (doc_.zh ? L"输入页码" : L"Page number") :
                (doc_.zh ? L"在当前页查找" : L"Find on this page")));
        arrange();
        ShowWindow(edit, SW_SHOWNOACTIVATE);
    }
    focus_ = Action::None;
    SetFocus(searchBox_);
    SendMessageW(searchBox_, EM_SETSEL, 0, -1);
    redraw();
}

void PreviewWindow::closeSearch(bool restoreFocus) noexcept {
    if (!searchBox_) return;
    const auto edit = std::exchange(searchBox_, nullptr);
    if (restoreFocus && GetFocus() == edit) SetFocus(window_);
    DestroyWindow(edit);
    if (doc_.kind == PreviewKind::Pdf && !pageJump_) pdf_.setSearchOpen(false);
    pageJump_ = false;
    text_.clearSearch();
    redraw();
}

void PreviewWindow::arrangeSearch(float width) {
    float top = tokens_.metrics.topBarHeight + 5.0f;
    float right = width - 10;
    float left = std::max(10.0f, right - 302);
    if (pageJump_) {
        if (const auto* jump = buttons_.find(Action::PdfJump)) {
            const float center = (jump->bounds.left + jump->bounds.right) * .5f;
            left = center - 66;
            right = center + 66;
            top = jump->bounds.top - 40;
        }
    }
    searchBounds_ = {left, top, right, top + 31};
    searchCountBounds_ = {right - 82, top + 1, right - 4, top + 30};
    const auto font = gfx_.font(UiFont::Normal);
    if (reinterpret_cast<HFONT>(SendMessageW(searchBox_, WM_GETFONT, 0, 0)) != font)
        SendMessageW(searchBox_, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    const auto desired = gfx_.pixels({left + 9, top + 7, right - (pageJump_ ? 9.0f : 85.0f), top + 26});
    RECT now{};
    GetWindowRect(searchBox_, &now);
    MapWindowPoints(HWND_DESKTOP, window_, reinterpret_cast<POINT*>(&now), 2);
    if (!EqualRect(&now, &desired))
        SetWindowPos(searchBox_, nullptr, desired.left, desired.top, desired.right - desired.left,
                     desired.bottom - desired.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

void PreviewWindow::submitPageJump() {
    wchar_t digits[11]{};
    const int count = GetWindowTextW(searchBox_, digits, ARRAYSIZE(digits));
    const auto number = pdf_.jumpPage({digits, static_cast<size_t>(count)});
    if (!number) {
        MessageBeep(MB_ICONWARNING);
        SendMessageW(searchBox_, EM_SETSEL, 0, -1);
        return;
    }
    closeSearch();
    if (number != pdf_.page()) startRich(number);
}

void PreviewWindow::showToast(std::wstring_view text) {
    toast_ = text;
    if (!SetTimer(window_, toastTimer, 1600, nullptr)) toast_.clear();
    redraw();
}

void PreviewWindow::updateSearch() {
    if (pageJump_) return;
    wchar_t term[257]{};
    const int count = GetWindowTextW(searchBox_, term, ARRAYSIZE(term));
    const std::wstring_view query(term, static_cast<size_t>(count));
    if (doc_.kind == PreviewKind::Pdf) { pdf_.search(query); wakePdfAux(); }
    else text_.search(doc_, query);
    redraw();
}

void PreviewWindow::stepSearch(int direction) {
    if (doc_.kind == PreviewKind::Pdf) pdf_.stepSearch(direction);
    else text_.stepSearch(direction);
    redraw();
}

LRESULT CALLBACK PreviewWindow::searchProcedure(HWND window, UINT msg, WPARAM wp, LPARAM lp,
                                                UINT_PTR id, DWORD_PTR data) try {
    auto& self = *reinterpret_cast<PreviewWindow*>(data);
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && self.mockupKey(wp, lp)) return 0;
    if (msg == WM_KEYDOWN) {
        if ((!down(VK_CONTROL) && (wp == VK_ESCAPE || wp == VK_RETURN || wp == VK_F3)) ||
            (down(VK_CONTROL) && (wp == 'F' || wp == 'S' || (wp == 'T' && down(VK_SHIFT))))) {
            if (self.key(wp, lp, false)) return 0;
        }
    } else if (msg == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE || wp == 6 || wp == 19)) {
        self.suppressReturn_ = false;
        return 0;
    } else if (msg == WM_SYSKEYDOWN && wp == VK_RETURN && self.key(wp, lp, true)) {
        return 0;
    } else if (msg == WM_SYSCHAR && wp == VK_RETURN) {
        return 0;
    } else if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
        self.redraw();
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(window, searchProcedure, id);
    }
    return DefSubclassProc(window, msg, wp, lp);
} catch (...) {
    return 0;
}

void PreviewWindow::syncTextInput() noexcept {
    if (!window_ || inputEnabled_ == text_.editing()) return;
    // Restoring the thread default also covers source mode and draft reloads.
    const bool enable = text_.editing();
    inputEnabled_ = enable; // Context changes can synchronously send window messages.
    if (!ImmAssociateContextEx(window_, nullptr, enable ? IACE_DEFAULT : 0))
        inputEnabled_ = !enable;
}

void PreviewWindow::redraw(bool layout, bool controlsOnly) noexcept {
    if (layout) syncTextInput();
    layoutDirty_ |= layout;
    if (controlsOnly && !layoutDirty_ && opened_ && !opening_ && gfx_.ready()) {
        RECT rect = gfx_.pixels(viewport_);
        rect.top = std::max(0, gfx_.px(media_.controlsTop()));
        frameDirty_ = true;
        InvalidateRect(window_, &rect, FALSE);
        return;
    }
    frameDirty_ = true;
    if (window_ && opened_ && !opening_) InvalidateRect(window_, nullptr, FALSE);
}

void PreviewWindow::arrange() {
    if (!gfx_.ready()) return;
    const auto size = gfx_.size();
    viewport_ = {0, 0, size.width, size.height};
    buttons_.clear();
    const bool editable = usesText() && doc_.editable && !doc_.readOnly && !svgSource_;
    const bool editing = editable && text_.editing();
    const TopOverlay::EditState edit{editable, editing, editing && text_.dirty(),
        editing && text_.dirty() && sourceNotice_ == SourceNotice::None,
        editable ? text_.editStatus(doc_.zh) : std::wstring_view{}};
    overlay_.arrange(gfx_, buttons_, size.width, doc_,
        doc_.kind == PreviewKind::Folder ? std::wstring_view{} : std::wstring_view(sizeLabel_),
        usesTable() ? table_.summary() : std::wstring_view{}, edit, fullscreen_, markdownSource_,
        usesMarkdown() && markdown_.hasOutline(), markdown_.outline(), svgSource_, windowPinned_, pdf_.thumbs());
    arrangeSourceNotice();
    auto body = viewport_;
    body.top = std::min(body.bottom, tokens_.metrics.topBarHeight);
    if (sourceNotice_ != SourceNotice::None) body.bottom = sourceNoticeBounds_.top;
    imageBounds_ = body;
    if (rasterMode_ != WorkerMode::Primary) {
        // Raster-only content has no layout or controls to allocate.
    } else if (usesText()) {
        auto content = body;
        if (searchBox_) {
            arrangeSearch(size.width);
            content.top = searchBounds_.bottom + 3;
        }
        graphBounds_ = {};
        if (!graphLabel_.empty()) {
            const float top = content.top;
            graphBounds_ = {0, top, size.width, top + 32};
            content.top = graphBounds_.bottom;
        }
        text_.arrange(gfx_, buttons_, doc_, content);
    }
    else if (usesMarkdown()) markdown_.arrange(gfx_, body);
    else if (usesTable()) table_.arrange(body);
    else if (doc_.kind == PreviewKind::Pdf) {
        pdf_.arrange(gfx_, buttons_, doc_, body);
        if (searchBox_) arrangeSearch(size.width);
        wakePdfAux();
    }
    else if (doc_.kind == PreviewKind::Image) {
        image_.arrange(gfx_, buttons_, doc_, body, svgSource_);
        if (opened_ && !opening_ && !svgSource_ && !detailTried_ && hostPath_.empty() &&
            (doc_.extension == L"jpg" || doc_.extension == L"jpeg" || doc_.extension == L"png") &&
            image_.needsDetail()) SetTimer(window_, detailTimer, 110, nullptr);
    }
    else if (usesMedia()) media_.arrange(gfx_, buttons_, doc_, body);
    if (focus_ != Action::None) {
        const auto* item = buttons_.find(focus_);
        if (!item || !item->enabled) focus_ = Action::None;
    }
    layoutDirty_ = false;
    updateHover();
}

void PreviewWindow::updateHover() {
    const Action next = pointerInside_ ? buttons_.hit(pointer_) : Action::None;
    if (next != hover_) {
        hover_ = next;
        tipShown_ = false;
        KillTimer(window_, tipTimer);
        if (hover_ != Action::None && overlay_.isAction(hover_)) SetTimer(window_, tipTimer, 500, nullptr);
    }
}

bool PreviewWindow::presentFrame() {
    struct WindowDC {
        HWND window;
        HDC dc = GetDC(window);
        ~WindowDC() { if (dc) ReleaseDC(window, dc); }
    } target{window_};
    return presentFrame(target.dc, {0, 0, static_cast<LONG>(gfx_.width()), static_cast<LONG>(gfx_.height())});
}

bool PreviewWindow::presentFrame(HDC dc, RECT update) {
    if (!dc || !gfx_.ready()) return false;
    // The first band was prepared before show. Keep one destination DC for the
    // entire update, including WM_PRINTCLIENT; never reflow between bands.
    const UINT end = std::min(gfx_.height(), static_cast<UINT>(std::max(0L, update.bottom)));
    const UINT rows = gfx_.bandRows();
    UINT top = static_cast<UINT>(std::max(0L, update.top)) / rows * rows;
    while (top < end) {
        if (gfx_.bandTop() != top && !renderFrame(top)) return false;
        if (!gfx_.present(dc, update)) return false;
        if (opening_) ++firstFrameBlits_;
        top = gfx_.bandBottom();
    }
    return true;
}

bool PreviewWindow::renderFrame(UINT bandTop) {
    if (!gfx_.ready() || !gfx_.setBand(bandTop)) return false;
    const HWND focused = GetFocus();
    const bool keyFocused = focused == window_;
    // Keep the opaque frame clear in the GDI command stream instead of
    // flushing and faulting every DIB page through a separate CPU fill.
    if (usesText() || usesMarkdown() || usesTable()) gfx_.fill(viewport_, palette().background);
    else if (doc_.kind != PreviewKind::Image || svgSource_) gfx_.clear(palette().background);
    if (rasterMode_ != WorkerMode::Primary) {
        gfx_.fill(imageBounds_, palette().mediaMatte);
        if (const auto* pixels = workerRaster_.pixels()) {
            const auto& frame = workerRaster_.header();
            workerView_.draw(gfx_, pixels, frame.width, frame.height, imageBounds_);
            if (rasterMode_ == WorkerMode::Font && (frame.reserved & worker_protocol::fontHasCjk)) {
                const D2D1_RECT_F badge{14, tokens_.metrics.topBarHeight + 12, 70, tokens_.metrics.topBarHeight + 38};
                gfx_.rounded(badge, tokens_.metrics.badgeRadius, &palette().selected, &palette().border);
                drawLabel(gfx_, UiFont::Meta, L"CJK", badge, palette().link, true);
            }
        } else {
            const auto* label = workerRasterFailed_
                ? (doc_.zh ? L"无法解码此预览" : L"Could not decode this preview")
                : (doc_.zh ? L"正在准备预览…" : L"Preparing preview…");
            drawLabel(gfx_, UiFont::Heading, label, imageBounds_, palette().foreground, true);
        }
    } else if (usesText()) {
        text_.draw(gfx_, palette(), doc_, keyFocused && focus_ == Action::None);
        if (!graphLabel_.empty()) {
            gfx_.fill(graphBounds_, palette().codePanel);
            auto label = graphBounds_;
            label.left += 12;
            label.right -= 8;
            drawLabel(gfx_, UiFont::Title, graphLabel_, label, palette().foreground);
        }
    }
    else if (doc_.kind == PreviewKind::Image)
        image_.draw(gfx_, palette(), imageBounds_);
    else if (usesMarkdown())
        markdown_.draw(gfx_, palette(), doc_, pointer_);
    else if (usesTable())
        table_.draw(gfx_, palette(), doc_);
    else if (doc_.kind == PreviewKind::Pdf)
        pdf_.draw(gfx_, palette(), doc_);
    else if (usesMedia())
        media_.draw(gfx_, palette(), doc_, reducedMotion_);
    else
        status_.draw(gfx_, palette(), doc_, imageBounds_);
    overlay_.draw(gfx_, palette(), viewport_.right, doc_);
    if (sourceNotice_ != SourceNotice::None) {
        gfx_.fill(sourceNoticeBounds_, palette().warningSurface);
        const auto& r = sourceNoticeBounds_;
        gfx_.fill({r.left, r.top, r.right, r.top + gfx_.pixelDip()}, palette().warningBorder);
        const auto* label = sourceNotice_ == SourceNotice::Unavailable
            ? (doc_.zh ? L"源文件不可用，已保留当前预览" : L"Source unavailable · Showing last preview")
            : confirmReload_ ? (doc_.zh ? L"重新加载将丢弃草稿" : L"Reloading discards the draft")
            : keepDraft_ ? (doc_.zh ? L"已保留草稿，自动保存已暂停" : L"Draft kept · Autosave paused")
            : (doc_.zh ? L"磁盘上的文件已更改" : L"File changed on disk");
        drawLabel(gfx_, UiFont::Title, label, sourceNoticeLabel_, palette().warningFg);
    }
    buttons_.draw(gfx_, palette(), hover_, pressed_, keyFocused ? focus_ : Action::None, overlay_);
    const Action hint = keyFocused && TopOverlay::isAction(focus_) ? focus_ : tipShown_ ? hover_ : Action::None;
    if (TopOverlay::isAction(hint))
        if (const auto* button = buttons_.find(hint)) overlay_.drawTip(gfx_, palette(), viewport_.right, *button);
    if (searchBox_ && gfx_.intersectsBand(searchBounds_.top, searchBounds_.bottom)) {
        const auto count = doc_.kind == PreviewKind::Pdf ? pdf_.searchCount(doc_.zh) :
            std::to_wstring(text_.matchPosition()) + L" / " + std::to_wstring(text_.matchCount());
        const auto& edge = focused == searchBox_ ? palette().ring : palette().border;
        gfx_.rounded(searchBounds_, 6, &palette().noticeSurface, &edge);
        if (!pageJump_) drawLabel(gfx_, UiFont::Meta, count, searchCountBounds_, palette().secondaryForeground, true);
    }
    if (!zoomLabel_.empty()) {
        const float x = viewport_.right - 72;
        const float top = searchBox_ ? searchBounds_.bottom + 6 : tokens_.metrics.topBarHeight + 4;
        const D2D1_RECT_F bubble{x - 4, top, x + 60, top + 28};
        gfx_.rounded(bubble, 5, &palette().noticeSurface, &palette().border);
        drawLabel(gfx_, UiFont::Normal, zoomLabel_, bubble, palette().foreground, true);
    }
    if (!toast_.empty()) {
        const float middle = viewport_.right * .5f;
        const float top = viewport_.bottom - 104.0f;
        const float halfWidth = std::min(146.0f, middle - 8.0f);
        const D2D1_RECT_F bubble{middle - halfWidth, top, middle + halfWidth, top + 32};
        gfx_.floatingPill(bubble, tokens_.metrics.badgeRadius, palette().pill, palette().pillEdge,
                          tokens_.elevation.badgeShadowAlpha);
        drawLabel(gfx_, UiFont::Normal, toast_, bubble, palette().foreground, true);
    }
    if (dev_) dev_->draw(gfx_, palette());
    frameDirty_ = false;
    return true;
}

void PreviewWindow::toggleFullscreen() {
    if (!opened_) return;
    if (!fullscreen_) {
        GetWindowRect(window_, &normalBounds_);
        const auto area = PreviewLayout::fullscreenBounds(window_);
        fullscreen_ = true;
        SetWindowLongPtrW(window_, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowPos(window_, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                     SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOZORDER);
    } else {
        fullscreen_ = false;
        SetWindowLongPtrW(window_, GWL_STYLE, style_ | WS_VISIBLE);
        SetWindowPos(window_, nullptr, normalBounds_.left, normalBounds_.top,
                     normalBounds_.right - normalBounds_.left, normalBounds_.bottom - normalBounds_.top,
                     SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOZORDER);
    }
    D2DContext::setWindowAppearance(window_, dark_, fullscreen_);
    redraw();
}

void PreviewWindow::navigate(int direction) {
    if (!opened_ || !hostPath_.empty() || doc_.sourcePath.empty() || draftVeto()) return;
    if (selection_.paths.size() > 1 && selection_.focusedIndex >= 0) {
        const auto index = static_cast<size_t>(selection_.focusedIndex);
        const size_t count = selection_.paths.size();
        const auto path = selection_.paths[(index + (direction < 0 ? count - 1 : 1)) % count];
        showDocument(path, requestedReadOnly_, window_, selection_);
    } else {
        std::wstring next;
        if (findDirectoryNeighbor(doc_.sourcePath, direction, next))
            showDocument(next, requestedReadOnly_, window_);
    }
}

void PreviewWindow::page(TextChunkAction direction) {
    if (!usesText() || !doc_.textPaging || draftVeto()) return;
    bool loaded;
    {
        const TextKindScope source(doc_);
        loaded = loadTextChunk(doc_, direction);
    }
    if (loaded) {
        if (markdownSource_) markdownStale_ = true;
        text_.load(doc_);
        if (searchBox_) updateSearch();
        redraw();
    } else {
        const auto title = doc_.zh ? L"无法加载这一页" : L"Could not load this page";
        MessageBoxW(window_, title, L"FlashPeek", MB_OK | MB_ICONWARNING);
    }
}

void PreviewWindow::shellAction(bool locate) {
    if (locate ? !doc_.locatable : !doc_.openable) return;
    if (!locate && draftVeto()) return;
    if (!hostPath_.empty()) {
        hideWindow(true, locate && !hostLegacyLocate_ ? HostMarker::Locate : HostMarker::Open);
        return;
    }
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) return;
    struct ApartmentScope {
        bool initialized;
        ~ApartmentScope() { if (initialized) CoUninitialize(); }
    } scope{SUCCEEDED(apartment)};
    if (!locate) {
        ShellExecuteW(window_, L"open", doc_.sourcePath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else {
        PIDLIST_ABSOLUTE item = nullptr;
        if (SUCCEEDED(SHParseDisplayName(doc_.sourcePath.c_str(), nullptr, &item, 0, nullptr))) {
            SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
            CoTaskMemFree(item);
        }
    }
}

void PreviewWindow::action(Action command) {
    switch (command) {
    case Action::Previous: navigate(-1); break;
    case Action::Next: navigate(1); break;
    case Action::WindowPin:
        if (SetWindowPos(window_, windowPinned_ ? HWND_NOTOPMOST : HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) windowPinned_ = !windowPinned_;
        break;
    case Action::Open: shellAction(false); break;
    case Action::Locate: shellAction(true); break;
    case Action::Fullscreen: toggleFullscreen(); break;
    case Action::Close: hideWindow(); break;
    case Action::Outline: markdown_.toggleOutline(); break;
    case Action::MarkdownMode: toggleMarkdown(); break;
    case Action::SvgMode: toggleSvg(); break;
    case Action::ImageZoomOut: image_.zoom(-1); break;
    case Action::ImageFit: image_.toggleFit(); break;
    case Action::ImageZoomIn: image_.zoom(1); break;
    case Action::ImageRotate: image_.rotate(1); break;
    case Action::ImageCopy:
        if (image_.copy(window_)) showToast(doc_.zh ? L"已复制图像" : L"Image copied");
        else showToast(doc_.zh ? L"无法复制图像" : L"Could not copy image");
        break;
    case Action::ImageInfo: image_.toggleInfo(); break;
    case Action::CopyDraft:
        if (!text_.copyDraft(window_)) MessageBeep(MB_ICONWARNING);
        break;
    case Action::KeepDraft:
        keepDraft_ = true;
        confirmReload_ = false;
        break;
    case Action::ReloadSource:
        if (text_.dirty() && !confirmReload_) confirmReload_ = true;
        else reloadSource(text_.dirty());
        break;
    case Action::RetrySource:
        if (text_.dirty()) checkSource();
        else reloadSource(false);
        break;
    case Action::PdfPrev: turnPdf(-1); break;
    case Action::PdfNext: turnPdf(1); break;
    case Action::PdfThumbs:
        pdf_.toggleThumbs();
        if (pdf_.view().scale() > 1.0f) SetTimer(window_, pdfRasterTimer, pdfRasterDelayMs, nullptr);
        break;
    case Action::PdfJump: showSearch(true); break;
    case Action::PdfZoomOut: zoomPdf(-1); break;
    case Action::PdfZoomIn: zoomPdf(1); break;
    case Action::PdfSearch: showSearch(); break;
    case Action::MediaPlay:
        cancelVideoFrame();
        if (media_.toggle(window_, doc_)) SetTimer(window_, mediaTimer, 150, nullptr);
        else KillTimer(window_, mediaTimer);
        break;
    case Action::MediaPrevFrame: stepMedia(-1); break;
    case Action::MediaNextFrame: stepMedia(1); break;
    case Action::MediaCopy: copyMedia(); break;
    case Action::MediaSpeed: media_.cycleSpeed(); break;
    case Action::MediaMute: media_.mute(); break;
    case Action::Edit:
        if (text_.dirty()) draftVeto();
        else text_.toggleEdit(doc_);
        focus_ = Action::None;
        break;
    case Action::Save: {
        if (saving_.valid()) { saveRequested_ = true; break; }
        KillTimer(window_, saveTimer);
        if (sourceNotice_ != SourceNotice::None) break;
        const uint64_t oldSize = doc_.fileSize;
        const bool wasDirty = text_.dirty();
        {
            const TextKindScope source(doc_);
            text_.save(doc_);
        }
        if (text_.saveConflict()) {
            sourceNotice_ = probeSource(doc_.sourcePath).valid ? SourceNotice::Changed : SourceNotice::Unavailable;
            confirmReload_ = false;
        }
        if (wasDirty && !text_.dirty()) sourceWatcher_.markSelfSave(doc_.identity);
        if (wasDirty && text_.dirty() && sourceNotice_ == SourceNotice::None)
            showToast(text_.editStatus(doc_.zh));
        if (markdownSource_ && wasDirty && !text_.dirty()) markdownStale_ = true;
        if (doc_.fileSize != oldSize) {
            sizeLabel_ = humanSize(doc_.fileSize, doc_.zh);
            overlay_.invalidateText();
        }
        break;
    }
    case Action::Discard:
        if (saving_.valid()) { draftVeto(); break; }
        KillTimer(window_, saveTimer);
        if (!text_.dirty() || MessageBoxW(window_, doc_.zh ? L"放弃所有未保存的修改？" : L"Discard all unsaved changes?",
                        L"FlashPeek", MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING) == IDYES) {
            text_.discard(doc_);
            if (searchBox_) text_.refreshSearch(doc_);
            if (markdownSource_) toggleMarkdown();
            else if (text_.editing()) text_.toggleEdit(doc_);
            if (sourceNotice_ != SourceNotice::None) reloadSource(false);
        } else if (sourceNotice_ == SourceNotice::None && text_.canAutosave(doc_)) SetTimer(window_, saveTimer, 450, nullptr);
        break;
    case Action::Head: page(TextChunkAction::Head); break;
    case Action::PrevPage: page(TextChunkAction::Prev); break;
    case Action::NextPage: page(TextChunkAction::Next); break;
    case Action::Tail: page(TextChunkAction::Tail); break;
    case Action::None: break;
    }
    redraw();
}

void PreviewWindow::scroll(float dip) {
    if (!usesText()) return;
    if (text_.scroll(dip, !reducedMotion_)) {
        if (!reducedMotion_) SetTimer(window_, scrollTimer, 15, nullptr);
        else redraw();
    }
}

void PreviewWindow::startAutosave() {
    if (saving_.valid() || sourceNotice_ != SourceNotice::None || !text_.canAutosave(doc_)) return;
    try {
        const TextKindScope source(doc_);
        auto snapshot = textSaveSnapshot(doc_, text_.draft());
        if (SetTimer(window_, savePollTimer, 30, nullptr)) {
            saving_ = std::async(std::launch::async, [snapshot = std::move(snapshot), revision = draftRevision_]() mutable {
                const auto status = saveTextDocument(snapshot, snapshot.textBody);
                return SaveResult{std::move(snapshot), status, revision};
            });
            return;
        }
    } catch (...) { KillTimer(window_, savePollTimer); }
    text_.savedSnapshot(SaveOutcome::Error, false);
    showToast(text_.editStatus(doc_.zh));
    redraw();
}

void PreviewWindow::pollAutosave() {
    if (!saving_.valid() || saving_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    KillTimer(window_, savePollTimer);
    SaveResult result{{}, SaveOutcome::Error, 0};
    try { result = saving_.get(); } catch (...) {}
    const bool requested = std::exchange(saveRequested_, false);
    auto& saved = result.snapshot;
    const bool current = result.revision == draftRevision_ && saved.textBody == text_.draft();
    // Keep the draft dirty throughout I/O. A newer edit still needs the committed
    // baseline for its next conflict check and for an eventual explicit discard.
    if (result.outcome == SaveOutcome::Saved) {
        doc_.identity = saved.identity;
        doc_.fileSize = saved.fileSize;
        doc_.encoding = std::move(saved.encoding);
        doc_.textBody = std::move(saved.textBody);
        doc_.syntaxSpans = std::move(saved.syntaxSpans);
        sourceWatcher_.markSelfSave(doc_.identity);
        if (markdownSource_) markdownStale_ = true;
        sizeLabel_ = humanSize(doc_.fileSize, doc_.zh);
        overlay_.invalidateText();
    }
    text_.savedSnapshot(result.outcome, current);
    if (result.outcome == SaveOutcome::Conflict) {
        sourceNotice_ = probeSource(doc_.sourcePath).valid ? SourceNotice::Changed : SourceNotice::Unavailable;
        confirmReload_ = false;
    } else if (result.outcome != SaveOutcome::Saved) showToast(text_.editStatus(doc_.zh));
    checkSource();
    if (sourceNotice_ == SourceNotice::None && text_.canAutosave(doc_)) {
        if (requested) startAutosave();
        else SetTimer(window_, saveTimer, 450, nullptr);
    }
    redraw();
}

void PreviewWindow::edited() {
    ++draftRevision_;
    documents_.cancel();
    KillTimer(window_, saveTimer);
    confirmReload_ = false;
    if (sourceNotice_ == SourceNotice::None && text_.canAutosave(doc_)) SetTimer(window_, saveTimer, 450, nullptr);
    redraw();
}

void PreviewWindow::setPointer(LPARAM info, bool nonClient) {
    POINT point{GET_X_LPARAM(info), GET_Y_LPARAM(info)};
    if (nonClient) ScreenToClient(window_, &point);
    const float scale = 96.0f / static_cast<float>(dpi_);
    previous_ = pointer_;
    pointer_ = {static_cast<float>(point.x) * scale, static_cast<float>(point.y) * scale};
    RECT client{};
    pointerInside_ = GetClientRect(window_, &client) && PtInRect(&client, point);
    TRACKMOUSEEVENT track{sizeof(track), static_cast<DWORD>(TME_LEAVE | (nonClient ? TME_NONCLIENT : 0)),
                          window_, 0};
    TrackMouseEvent(&track);
}

void PreviewWindow::buttonFocus(Action focus) {
    focus_ = focus;
    tipShown_ = false;
    redraw();
}

bool PreviewWindow::key(WPARAM keyCode, LPARAM detail, bool system) {
    if (!opened_ || opening_) return false;
    const bool ctrl = down(VK_CONTROL), shift = down(VK_SHIFT), alt = down(VK_MENU);
    if (system && alt && keyCode == VK_RETURN) {
        if (!repeated(detail)) toggleFullscreen();
        return true;
    }
    if (system && alt && (keyCode == VK_LEFT || keyCode == VK_RIGHT)) {
        if (!repeated(detail)) navigate(keyCode == VK_LEFT ? -1 : 1);
        return true;
    }
    if (system || alt) return false;
    if (ctrl && shift && keyCode == 'T') {
        if (!repeated(detail)) action(Action::WindowPin);
        return true;
    }
    if (ctrl && doc_.kind == PreviewKind::Pdf) {
        if (keyCode == 'C') { if (!repeated(detail)) copyPdfPage(); return true; }
        if (keyCode == 'A' && pdf_.selectAllText()) { redraw(); return true; }
    }
    if (doc_.kind == PreviewKind::Image && rasterMode_ == WorkerMode::Primary && !svgSource_) {
        if (keyCode == 'R' || (!ctrl && keyCode == 'L')) {
            if (!repeated(detail)) { image_.rotate(keyCode == 'R' ? 1 : -1); redraw(); }
            return true;
        }
        if (!ctrl && keyCode == 'I') { if (!repeated(detail)) action(Action::ImageInfo); return true; }
        if (ctrl && keyCode == 'C') { if (!repeated(detail)) action(Action::ImageCopy); return true; }
    }
    if (doc_.kind == PreviewKind::Video) {
        if (ctrl && keyCode == 'C') { if (!repeated(detail)) copyMedia(); return true; }
        if (!ctrl && (keyCode == VK_OEM_COMMA || keyCode == VK_OEM_PERIOD)) {
            if (!repeated(detail)) stepMedia(keyCode == VK_OEM_COMMA ? -1 : 1);
            return true;
        }
    }
    if (ctrl && keyCode == 'E' && doc_.kind == PreviewKind::Image && doc_.extension == L"svg") {
        if (!repeated(detail)) toggleSvg();
        return true;
    }
    if (ctrl && keyCode == 'E' && doc_.kind == PreviewKind::Markdown) {
        if (!repeated(detail)) toggleMarkdown();
        return true;
    }
    if (ctrl && keyCode == 'E' && usesText() && doc_.editable && !doc_.readOnly) {
        if (!repeated(detail)) action(Action::Edit);
        return true;
    }
    if (usesMedia() && !ctrl && (keyCode == VK_UP || keyCode == VK_DOWN)) {
        media_.volume(keyCode == VK_UP ? 1 : -1);
        redraw();
        return true;
    }
    if (ctrl && keyCode == 'F' && (doc_.kind == PreviewKind::Pdf || usesText() || doc_.kind == PreviewKind::Markdown ||
        (doc_.kind == PreviewKind::Image && doc_.extension == L"svg"))) {
        if (!repeated(detail)) {
            if (!usesText() && doc_.kind != PreviewKind::Pdf) {
                if (doc_.kind == PreviewKind::Image) toggleSvg(); else toggleMarkdown();
            }
            showSearch();
        }
        return true;
    }
    if (searchBox_ && !ctrl) {
        if (keyCode == VK_ESCAPE) {
            if (!repeated(detail)) closeSearch();
            return true;
        }
        if (keyCode == VK_F3 || keyCode == VK_RETURN) {
            if (pageJump_) {
                if (keyCode == VK_RETURN) submitPageJump();
            } else stepSearch(shift ? -1 : 1);
            if (keyCode == VK_RETURN) suppressReturn_ = true;
            return true;
        }
    }
    if (keyCode == VK_SPACE && usesMedia() && !ctrl && !shift) {
        if (!repeated(detail)) action(Action::MediaPlay);
        return true;
    }
    if (!folderTrail_.empty() && !ctrl && !shift &&
        (keyCode == VK_ESCAPE || (!text_.editing() && (keyCode == VK_BACK || keyCode == VK_SPACE)))) {
        if (!repeated(detail)) backToFolder();
        return true;
    }
    if (keyCode == VK_ESCAPE || (keyCode == VK_SPACE && !text_.editing() && !ctrl && !shift)) {
        if (!repeated(detail)) hideWindow();
        return true;
    }
    if (keyCode == VK_TAB && !ctrl) {
        buttonFocus(buttons_.step(focus_, shift));
        return true;
    }
    if (keyCode == VK_RETURN && focus_ != Action::None && !ctrl) {
        if (!repeated(detail)) action(focus_);
        suppressReturn_ = true;
        return true;
    }
    if (!ctrl && keyCode == VK_RETURN && doc_.kind == PreviewKind::Folder) {
        if (!repeated(detail)) openTableChild();
        return true;
    }
    if (ctrl) {
        if (keyCode == VK_ADD || keyCode == VK_OEM_PLUS || keyCode == VK_SUBTRACT ||
            keyCode == VK_OEM_MINUS || keyCode == '0' || keyCode == VK_NUMPAD0) {
            const int direction = (keyCode == '0' || keyCode == VK_NUMPAD0) ? 0 :
                (keyCode == VK_ADD || keyCode == VK_OEM_PLUS) ? 1 : -1;
            float zoom;
            if (usesText()) { text_.zoom(direction); zoom = text_.scale(); }
            else if (doc_.kind == PreviewKind::Image && rasterMode_ == WorkerMode::Primary) {
                image_.zoom(direction); zoom = image_.scale();
            }
            else if (usesMarkdown()) { markdown_.zoom(direction); zoom = markdown_.scale(); }
            else if (doc_.kind == PreviewKind::Pdf) { zoomPdf(direction); zoom = pdf_.view().scale(); }
            else if (auto* view = raster()) { view->zoom(direction); zoom = view->scale(); }
            else return true;
            zoomLabel_ = std::to_wstring(static_cast<int>(std::lround(zoom * 100.0f))) + L"%";
            SetTimer(window_, zoomTimer, 900, nullptr);
            redraw();
            return true;
        }
        if (usesText()) {
            switch (keyCode) {
            case 'S': action(Action::Save); return true;
            case 'C': text_.copy(window_, doc_); return true;
            case 'A': buttonFocus(Action::None); text_.selectAll(doc_); redraw(); return true;
            case 'X':
                if (text_.editing()) {
                    if (text_.hasSelection() && text_.copy(window_, doc_) && text_.erase(doc_, false)) edited();
                    return true;
                }
                break;
            case 'V':
                if (text_.editing() && text_.paste(window_, doc_)) edited();
                return text_.editing();
            default: break;
            }
        }
    }
    if (doc_.kind == PreviewKind::Pdf &&
        (keyCode == VK_LEFT || keyCode == VK_RIGHT || keyCode == VK_PRIOR || keyCode == VK_NEXT)) {
        if (!repeated(detail)) turnPdf(keyCode == VK_LEFT || keyCode == VK_PRIOR ? -1 : 1);
        return true;
    }
    if (usesTable() && !ctrl && !shift && (keyCode == VK_UP || keyCode == VK_DOWN)) {
        if (const auto index = table_.railStep(keyCode == VK_UP ? -1 : 1)) {
            selectCatalog(*index);
            buttonFocus(Action::None);
            return true;
        }
    }
    if (usesTable()) {
        const auto prior = table_.scrollState();
        const auto selected = table_.selection();
        if (table_.key(keyCode)) {
            if (prior != table_.scrollState() || selected != table_.selection() || focus_ != Action::None)
                buttonFocus(Action::None);
            return true;
        }
    }
    if (usesMarkdown()) {
        switch (keyCode) {
        case VK_UP: markdown_.scroll(-42); redraw(); return true;
        case VK_DOWN: markdown_.scroll(42); redraw(); return true;
        case VK_PRIOR: markdown_.scroll(-markdown_.page() * .9f); redraw(); return true;
        case VK_NEXT: markdown_.scroll(markdown_.page() * .9f); redraw(); return true;
        case VK_HOME: case VK_END: markdown_.scrollTo(keyCode == VK_END); redraw(); return true;
        default: break;
        }
    }
    if (text_.editing()) {
        if (keyCode == VK_BACK || keyCode == VK_DELETE) {
            buttonFocus(Action::None);
            if (text_.erase(doc_, keyCode == VK_BACK)) edited();
            return true;
        }
        if (gfx_.ready() && text_.moveCaret(gfx_, doc_, keyCode, shift, ctrl)) {
            buttonFocus(Action::None);
            return true;
        }
    } else if (keyCode == VK_LEFT || keyCode == VK_RIGHT) {
        if (!repeated(detail)) navigate(keyCode == VK_LEFT ? -1 : 1);
        return true;
    } else if (usesText()) {
        switch (keyCode) {
        case VK_UP: scroll(-text_.lineHeight() * 2.0f); return true;
        case VK_DOWN: scroll(text_.lineHeight() * 2.0f); return true;
        case VK_PRIOR: scroll(-text_.page() * 0.9f); return true;
        case VK_NEXT: scroll(text_.page() * 0.9f); return true;
        case VK_HOME: case VK_END: text_.scrollTo(keyCode == VK_END); redraw(); return true;
        default: break;
        }
    }
    return false;
}

bool PreviewWindow::character(wchar_t c, LPARAM detail) {
    const bool suppressed = suppressReturn_ && c == L'\r';
    suppressReturn_ = false;
    if (suppressed) return true;
    if (!opened_ || !text_.editing()) return false;
    if (c == L'\r' && focus_ != Action::None) return true;
    if (down(VK_CONTROL) && !down(VK_MENU)) return true;
    if (c == L'\r') c = L'\n';
    if (c < L' ' && c != L'\n') return true;
    if (c >= 0xd800 && c <= 0xdbff) { pendingSurrogate_ = c; return true; }
    const bool low = c >= 0xdc00 && c <= 0xdfff;
    if (low && !pendingSurrogate_) return true;
    const wchar_t pair[2]{pendingSurrogate_, c};
    const std::wstring_view input = low ? std::wstring_view(pair, 2) : std::wstring_view(&c, 1);
    pendingSurrogate_ = 0;
    if (focus_ != Action::None) buttonFocus(Action::None);
    if (text_.insert(doc_, input)) {
        for (UINT repeats = LOWORD(detail); repeats > 1; --repeats)
            if (!text_.insert(doc_, input)) break;
        edited();
    }
    return true;
}

LRESULT CALLBACK PreviewWindow::procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) try {
    if (msg == WM_NCCREATE) {
        const auto self = static_cast<PreviewWindow*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    const auto self = reinterpret_cast<PreviewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->window_ = nullptr;
        self->appearanceSet_ = false;
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return self->message(msg, wp, lp);
} catch (...) {
    return 0;
}

LRESULT PreviewWindow::message(UINT msg, WPARAM wp, LPARAM lp) {
    if (peeking_ && msg == WM_MOUSEACTIVATE) return MA_NOACTIVATEANDEAT;
    switch (msg) {
    case WM_GETMINMAXINFO: {
        auto* sizes = reinterpret_cast<MINMAXINFO*>(lp);
        const UINT dpi = GetDpiForWindow(window_);
        sizes->ptMinTrackSize.x = MulDiv(280, static_cast<int>(dpi ? dpi : 96), 96);
        sizes->ptMinTrackSize.y = MulDiv(200, static_cast<int>(dpi ? dpi : 96), 96);
        return 0;
    }
    case WM_NCCALCSIZE:
        // Paint up to the DWM-rounded edge. Let Windows inset the frame only
        // when maximized, where the invisible resize margins sit off screen.
        if (fullscreen_ || !IsZoomed(window_)) return 0;
        break;
    case WM_NCACTIVATE:
        // Prevent DefWindowProcW from painting a classic white/gray WS_THICKFRAME border on activation.
        if (!IsIconic(window_)) return TRUE;
        break;
    case WM_NCPAINT:
        if (fullscreen_ || !IsZoomed(window_)) return 0;
        break;
    case WM_NCHITTEST: {
        if (fullscreen_) return HTCLIENT;
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (!IsZoomed(window_)) {
            RECT frame{};
            GetWindowRect(window_, &frame);
            const auto edge = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi_) +
                              GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi_);
            const bool left = p.x < frame.left + edge, right = p.x >= frame.right - edge;
            if (p.y < frame.top + edge) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
            if (p.y >= frame.bottom - edge) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
            if (left || right) return left ? HTLEFT : HTRIGHT;
        }
        ScreenToClient(window_, &p);
        const auto scale = 96.0f / static_cast<float>(dpi_);
        const D2D1_POINT_2F point{static_cast<float>(p.x) * scale, static_cast<float>(p.y) * scale};
        if (opened_ && point.y >= 0.0f && point.y < tokens_.metrics.topBarHeight && buttons_.hit(point) == Action::None)
            return HTCAPTION;
        return HTCLIENT;
    }
    case WM_COMMAND:
        if (searchBox_ && reinterpret_cast<HWND>(lp) == searchBox_ && HIWORD(wp) == EN_CHANGE) {
            updateSearch();
            return 0;
        }
        break;
    case WM_CTLCOLOREDIT:
        if (searchBox_ && reinterpret_cast<HWND>(lp) == searchBox_) {
            const auto dc = reinterpret_cast<HDC>(wp);
            const auto background = rgb(palette().noticeSurface);
            SetBkColor(dc, background);
            SetTextColor(dc, rgb(palette().foreground));
            SetDCBrushColor(dc, background);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT: {
        if (opened_ && !opening_ && gfx_.ready()) {
            if (frameDirty_) {
                if (layoutDirty_) arrange();
                renderFrame();
            }
            RECT client{};
            GetClientRect(window_, &client);
            presentFrame(reinterpret_cast<HDC>(wp), client);
        }
        return 0;
    }
    case WM_PAINT: {
        struct PaintDC {
            HWND window;
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(window, &ps);
            ~PaintDC() { EndPaint(window, &ps); }
        } paint{window_};
        if ((!opened_ && !opening_) || IsIconic(window_) || !paint.dc || IsRectEmpty(&paint.ps.rcPaint)) return 0;
        if (opening_) {
            RECT current{};
            GetClientRect(window_, &current);
            // A partial show notification cannot satisfy the initial present.
            // The caller always commits a full frame after placement in this case.
            if (presentedOnShow_ || !EqualRect(&current, &paint.ps.rcPaint) ||
                current.right != static_cast<LONG>(gfx_.width()) || current.bottom != static_cast<LONG>(gfx_.height()))
                return 0;
        }
        if (!opening_ && frameDirty_) {
            if (!gfx_.ready() && !recoverDevice()) return 0;
            if (layoutDirty_) arrange();
            const auto top = static_cast<UINT>(std::max(0L, paint.ps.rcPaint.top));
            if (!renderFrame(top / gfx_.bandRows() * gfx_.bandRows())) {
                if (!recoverDevice()) return 0;
                arrange();
                if (!renderFrame()) return 0;
            }
        }
        if (!frameDirty_) {
            const auto start = opening_ ? qpcNow() : 0;
            const bool copied = presentFrame(paint.dc, paint.ps.rcPaint);
            if (opening_) {
                showBlitUs_ += elapsedUs(start, qpcNow());
                presentedOnShow_ = copied;
            }
        }
        return 0;
    }
    case WM_SIZE:
        if (opened_ && !opening_ && wp != SIZE_MINIMIZED && gfx_.ready()) {
            RECT size{};
            GetClientRect(window_, &size);
            if (!resizeSurface(size))
                recoverDevice();
            if (doc_.kind == PreviewKind::Pdf && pdf_.view().scale() > 1.0f)
                SetTimer(window_, pdfRasterTimer, pdfRasterDelayMs, nullptr);
            redraw();
        }
        return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wp);
        if (!opening_) {
            const auto* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(window_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOACTIVATE | SWP_NOZORDER);
            if (opened_ && gfx_.ready()) {
                RECT size{};
                GetClientRect(window_, &size);
                if (!resizeSurface(size))
                    recoverDevice();
                if (doc_.kind == PreviewKind::Pdf) SetTimer(window_, pdfRasterTimer, pdfRasterDelayMs, nullptr);
                redraw();
            }
        }
        return 0;
    }
    case WM_SETTINGCHANGE: case WM_THEMECHANGED: syncTheme(); return 0;
    case WM_CLOSE: hideWindow(); return 0;
    case closePreviewMessage: return hideWindow() ? 1 : 0;
    case WM_COPYDATA: {
        const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (data && (data->dwData == dismissHostData || data->dwData == dismissHostData + 1) &&
            data->lpData && data->cbData % sizeof(wchar_t) == 0 && opened_ && hostReady_) {
            const auto n = static_cast<int>(data->cbData / sizeof(wchar_t));
            if (n == static_cast<int>(hostPath_.size()) &&
                CompareStringOrdinal(static_cast<const wchar_t*>(data->lpData), n, hostPath_.data(), n, TRUE) == CSTR_EQUAL) {
                if (data->dwData != dismissHostData || !text_.editing()) {
                    if (searchBox_ && data->dwData == dismissHostData + 1) closeSearch();
                    else hideWindow();
                }
                return 1;
            }
        }
        return 0;
    }
    case WM_SETFOCUS: case WM_KILLFOCUS:
        if (text_.editing() || focus_ != Action::None) redraw();
        return 0;
    case WM_SYSKEYDOWN: case WM_KEYDOWN:
        if (mockupKey(wp, lp)) return 0;
        if (key(wp, lp, msg == WM_SYSKEYDOWN)) return 0;
        break;
    case WM_SYSCHAR:
        if (wp == VK_RETURN) return 0;
        break;
    case WM_CHAR:
        if (wp == 6 && searchBox_) return 0;
        if (character(static_cast<wchar_t>(wp), lp) || wp == VK_ESCAPE || wp == VK_TAB ||
            wp == VK_RETURN || wp == VK_SPACE) return 0;
        break;
    case WM_UNICHAR:
        if (wp == UNICODE_NOCHAR) return TRUE;
        if (wp <= 0xffffu) character(static_cast<wchar_t>(wp), lp);
        else if (wp <= 0x10ffffu) {
            const auto code = wp - 0x10000u;
            character(static_cast<wchar_t>(0xd800u + (code >> 10)), lp);
            character(static_cast<wchar_t>(0xdc00u + (code & 0x3ffu)), lp);
        }
        return 0;
    case WM_PASTE:
        if (text_.paste(window_, doc_)) edited();
        return 0;
    case WM_COPY:
        if (usesText()) text_.copy(window_, doc_);
        else if (doc_.kind == PreviewKind::Pdf) copyPdfPage();
        else if (doc_.kind == PreviewKind::Image && rasterMode_ == WorkerMode::Primary) action(Action::ImageCopy);
        else if (doc_.kind == PreviewKind::Video) copyMedia();
        return 0;
    case WM_MOUSEMOVE: case WM_NCMOUSEMOVE: {
        setPointer(lp, msg == WM_NCMOUSEMOVE);
        if (drag_ == Drag::Image) image_.pan(pointer_.x - previous_.x, pointer_.y - previous_.y);
        if (drag_ == Drag::Raster)
            if (auto* view = raster()) view->pan(pointer_.x - previous_.x, pointer_.y - previous_.y);
        if (drag_ == Drag::Text && gfx_.ready()) text_.pointCaret(gfx_, doc_, pointer_, true);
        bool mediaHover = false;
        if (drag_ == Drag::MediaSeek) media_.seek(pointer_, true);
        else if (drag_ == Drag::MediaVolume) media_.setVolumeAt(pointer_, true);
        else if (usesMedia()) {
            const bool active = media_.hoverActive();
            mediaHover = media_.hoverTimestamp(pointer_).has_value() || active != media_.hoverActive();
        }
        bool pdfHover = false;
        if (doc_.kind == PreviewKind::Pdf) {
            pdfHover = pdf_.setPointer(pointer_);
            if (drag_ == Drag::PdfThumb) pdf_.seekThumbs(pointer_);
            if (drag_ == Drag::PdfText && gfx_.ready()) pdf_.extendTextSelection(gfx_, pointer_);
        }
        const Action hit = pointerInside_ ? buttons_.hit(pointer_) : Action::None;
        const bool tableHover = usesTable() && table_.setPointer(pointer_);
        const bool moved = pointer_.x != previous_.x || pointer_.y != previous_.y;
        const bool hoverChanged = hit != hover_;
        if (hoverChanged) updateHover();
        if (drag_ != Drag::None && moved) redraw();
        else if (hoverChanged || pdfHover || tableHover || mediaHover || (usesMarkdown() && moved &&
            markdown_.hoverTarget(previous_) != markdown_.hoverTarget(pointer_)))
            redraw(false, mediaHover && !hoverChanged);
        if (msg == WM_MOUSEMOVE) return 0;
        break;
    }
    case WM_MOUSELEAVE: case WM_NCMOUSELEAVE: {
        const bool mediaHover = usesMedia() && media_.clearHover();
        POINT p{};
        if (GetCursorPos(&p) && ScreenToClient(window_, &p)) {
            const float scale = 96.0f / static_cast<float>(dpi_);
            pointer_ = {static_cast<float>(p.x) * scale, static_cast<float>(p.y) * scale};
            pointerInside_ = contains(viewport_, pointer_);
        } else pointerInside_ = false;
        if (usesTable()) table_.setPointer(pointerInside_ ? pointer_ : D2D1_POINT_2F{-1, -1});
        const auto prior = hover_;
        updateHover();
        if (!usesMedia() || mediaHover || prior != hover_) redraw(false);
        return 0;
    }
    case WM_LBUTTONDBLCLK:
        if (opened_ && doc_.kind == PreviewKind::Folder) {
            setPointer(lp, false);
            if (buttons_.hit(pointer_) == Action::None && table_.select(pointer_)) {
                openTableChild();
                return 0;
            }
        }
        [[fallthrough]];
    case WM_LBUTTONDOWN:
        if (opened_ && gfx_.ready()) {
            SetFocus(window_);
            setPointer(lp, false);
            arrange();
            if (const Action hit = buttons_.hit(pointer_); hit != Action::None) {
                pressed_ = hit;
                drag_ = Drag::Button;
            } else if (doc_.kind == PreviewKind::Pdf && pdf_.seekThumbs(pointer_)) {
                drag_ = Drag::PdfThumb;
                buttonFocus(Action::None);
            } else if (doc_.kind == PreviewKind::Pdf && contains(pdf_.thumbViewport(), pointer_)) {
                if (const auto target = pdf_.thumbPage(pointer_); target && target != pdf_.page())
                    startRich(target);
                buttonFocus(Action::None);
            } else if (doc_.kind == PreviewKind::Pdf && pdf_.beginTextSelection(gfx_, pointer_)) {
                buttonFocus(Action::None);
                drag_ = Drag::PdfText;
            } else if (usesText() && text_.hitText(pointer_)) {
                buttonFocus(Action::None);
                text_.pointCaret(gfx_, doc_, pointer_, down(VK_SHIFT));
                drag_ = Drag::Text;
            } else if (doc_.kind == PreviewKind::Image && !svgSource_ && image_.canPan()) {
                buttonFocus(Action::None);
                drag_ = Drag::Image;
            } else if (usesMarkdown() && markdown_.click(pointer_, window_)) {
                buttonFocus(Action::None);
            } else if (usesTable()) {
                if (const auto index = table_.railHit(pointer_)) selectCatalog(*index);
                else if (!table_.sortHeader(pointer_)) table_.select(pointer_);
                buttonFocus(Action::None);
            } else if (usesMedia() && media_.setVolumeAt(pointer_)) {
                buttonFocus(Action::None);
                drag_ = Drag::MediaVolume;
            } else if (usesMedia() && media_.seek(pointer_)) {
                cancelVideoFrame();
                buttonFocus(Action::None);
                drag_ = Drag::MediaSeek;
            } else if (const auto* view = raster(); view && view->canPan() &&
                       contains(rasterMode_ != WorkerMode::Primary ? imageBounds_ :
                           doc_.kind == PreviewKind::Pdf ? pdf_.content() : media_.content(), pointer_)) {
                buttonFocus(Action::None);
                drag_ = Drag::Raster;
            }
            if (drag_ != Drag::None) SetCapture(window_);
            redraw();
        }
        return 0;
    case WM_LBUTTONUP: {
        setPointer(lp, false);
        if (drag_ == Drag::MediaVolume) media_.setVolumeAt(pointer_, true);
        if (drag_ == Drag::MediaSeek && !pendingOpenSince_) {
            if (pointer_.x != previous_.x) media_.seek(pointer_, true);
            if (const auto time = media_.seekFrameTimestamp()) queueVideoFrame(WorkerMode::VideoFrame, *time);
        }
        const auto invoke = drag_ == Drag::Button && pressed_ == buttons_.hit(pointer_) ? pressed_ : Action::None;
        drag_ = Drag::None;
        pressed_ = Action::None;
        if (GetCapture() == window_) ReleaseCapture();
        if (invoke != Action::None) {
            buttonFocus(Action::None);
            action(invoke);
        }
        redraw();
        return 0;
    }
    case WM_CAPTURECHANGED: case WM_CANCELMODE:
        drag_ = Drag::None;
        pressed_ = Action::None;
        if (msg == WM_CANCELMODE && GetCapture() == window_) ReleaseCapture();
        redraw();
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            const auto* view = raster();
            const auto cursor = hover_ != Action::None ||
                (usesTable() && table_.headerHit(pointer_)) ||
                (usesMedia() && media_.hitVolume(pointer_)) ? IDC_HAND :
                usesText() && text_.hitText(pointer_) ? IDC_IBEAM :
                ((doc_.kind == PreviewKind::Image && !svgSource_ && image_.canPan()) || (view && view->canPan())) ?
                    IDC_SIZEALL : IDC_ARROW;
            SetCursor(LoadCursorW(nullptr, cursor));
            return TRUE;
        }
        break;
    case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        if (usesText() && msg == WM_MOUSEWHEEL) {
            wheelRemainder_ += GET_WHEEL_DELTA_WPARAM(wp);
            const int ticks = wheelRemainder_ / WHEEL_DELTA;
            wheelRemainder_ %= WHEEL_DELTA;
            if (!ticks) return 0;
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            const float distance = lines == WHEEL_PAGESCROLL ? text_.page() * 0.9f :
                text_.lineHeight() * static_cast<float>(lines);
            scroll(-static_cast<float>(ticks) * distance);
        } else if (doc_.kind == PreviewKind::Pdf && msg == WM_MOUSEWHEEL) {
            POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(window_, &point);
            const float dip = gfx_.pixelDip();
            const D2D1_POINT_2F pos{static_cast<float>(point.x) * dip, static_cast<float>(point.y) * dip};
            const float distance = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) * -.75f;
            if (contains(pdf_.thumbViewport(), pos)) {
                if (pdf_.scrollThumbs(distance)) { wakePdfAux(); redraw(false); }
            } else if (contains(pdf_.textViewport(), pos)) {
                if (pdf_.scrollText(distance)) redraw(false);
            } else if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) {
                const auto prior = pdf_.view().scale();
                zoomPdf(distance < 0 ? 1 : -1);
                if (prior != pdf_.view().scale()) redraw();
            }
        } else if (usesTable() || usesMarkdown()) {
            POINT point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(window_, &point);
            const float dip = gfx_.pixelDip();
            const bool horizontal = msg == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0;
            const float distance = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) *
                (msg == WM_MOUSEHWHEEL ? .75f : -.75f);
            if (usesTable()) {
                const auto prior = table_.scrollState();
                if (horizontal) table_.scrollX(distance);
                else if (!table_.railWheel({static_cast<float>(point.x) * dip, static_cast<float>(point.y) * dip}, distance))
                    table_.scroll(distance);
                if (prior != table_.scrollState()) redraw(false);
                return 0;
            } else markdown_.wheel({static_cast<float>(point.x) * dip, static_cast<float>(point.y) * dip},
                                   distance, horizontal);
            redraw();
        }
        return 0;
    case refineImageMessage:
        if (wp == static_cast<WPARAM>(contentVersion_) && image_.overview())
            SendMessageW(window_, WM_TIMER, detailTimer, 0);
        return 0;
    case richReadyMessage:
        // The handle is an opaque wake token; only poll() can take a ready, uncanceled job.
        if (wp == reinterpret_cast<WPARAM>(richQueue_.signal())) pollRich();
        return 0;
    case WM_TIMER:
        if (wp == saveTimer) { KillTimer(window_, saveTimer); startAutosave(); }
        else if (wp == folderTimer) pollFolderTotals();
        else if (wp == savePollTimer) pollAutosave();
        else if (wp == scrollTimer) {
            if (text_.tick()) redraw();
            else KillTimer(window_, scrollTimer);
        } else if (wp == tipTimer) {
            KillTimer(window_, tipTimer);
            tipShown_ = true;
            redraw(false);
        } else if (wp == zoomTimer) {
            KillTimer(window_, zoomTimer);
            zoomLabel_.clear();
            redraw();
        } else if (wp == toastTimer) {
            KillTimer(window_, toastTimer);
            toast_.clear();
            redraw();
        } else if (wp == detailTimer) {
            KillTimer(window_, detailTimer);
            const bool overview = image_.overview();
            if (!opened_ || detailTried_ || (!overview && !image_.needsDetail()) ||
                doc_.kind != PreviewKind::Image || !hostPath_.empty() || !doc_.identity.valid) return 0;
            if (opening_ || prepareDepth_ || documents_.pending()) {
                if (overview) SetTimer(window_, detailTimer, 15, nullptr);
                return 0;
            }
            detailTried_ = true;
            const auto version = contentVersion_;
            auto job = std::move(refinement_);
            if (!job) {
                job = std::make_shared<DocumentJob>();
                job->kind = PreviewKind::Image;
                job->target = overview ? PreviewLayout::imageTarget(window_, dpi_, style_, exStyle_) :
                    SIZE{4096, 4096}; // Zoom is still capped at 3 MP.
                job->imageDoc.sourcePath = doc_.sourcePath;
                job->imageDoc.extension = doc_.extension;
                job->imageDoc.identity = doc_.identity;
            }
            const bool ready = prepareDocument(documents_, prepareDepth_, job);
            if (!opened_ || contentVersion_ != version) return 0;
            const bool valid = ready && job->decoded == S_OK &&
                job->imageDoc.imageWidth == doc_.imageWidth && job->imageDoc.imageHeight == doc_.imageHeight &&
                sameIdentity(doc_.identity, probeSource(doc_.sourcePath));
            if (valid && (overview || (image_.needsDetail() && job->image->surfaceBytes() > image_.surfaceBytes()))) {
                const auto position = image_.position();
                image_.adoptStill(*job->image);
                image_.restore(position);
                detailTried_ = !overview;
                if (!overview) redraw();
            } else if (overview) {
                image_.reset();
                imageFailure(doc_);
            }
            if (overview) {
                // The overview is not "ready" for CLI consumers, copy or
                // benchmarking. Do not charge overlapping work to the first blit.
                if (ready && job->decodeEnd) timings_.decodeUs += elapsedUs(job->decodeStart, job->decodeEnd);
                const auto layoutStart = qpcNow();
                redraw();
                UpdateWindow(window_);
                const auto finished = qpcNow();
                timings_.paintUs += elapsedUs(layoutStart, finished);
                if (pendingOpenSince_) timings_.totalReadyUs = elapsedUs(pendingOpenSince_, finished);
                pendingOpenSince_ = 0;
            }
        } else if (wp == surfaceTimer) {
            KillTimer(window_, surfaceTimer);
            if (opened_ && !opening_) retireSurface();
        } else if (wp == heapTimer) {
            KillTimer(window_, heapTimer);
            HEAP_OPTIMIZE_RESOURCES_INFORMATION info{HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION, 0};
            HeapSetInformation(GetProcessHeap(), HeapOptimizeResources, &info, sizeof(info));
        } else if (wp == trimTimer) {
            if (!opened_ && !opening_ && reclaimAt_ && GetTickCount64() >= reclaimAt_) reclaimIdle();
        } else if (wp == pdfRasterTimer) {
            refreshPdfRaster();
        } else if (wp == watchStartTimer) {
            KillTimer(window_, watchStartTimer);
            startSourceWatch();
        } else if (wp == sourceTimer) {
            if (opened_ && !opening_ && !IsIconic(window_)) checkSource();
        } else if (wp == animTimer) {
            if (opened_ && !opening_ && !IsIconic(window_)) {
                KillTimer(window_, animTimer);
                if (image_.advance()) {
                    if (!svgSource_) redraw(false);
                    SetTimer(window_, animTimer, image_.animationDelay(), nullptr);
                }
            }
        } else if (wp == richTimer) {
            pollRich();
        } else if (wp == pdfAuxTimer) {
            tickPdfAux();
        } else if (wp == mediaTimer) {
            bool layout = false;
            if (media_.tick(layout)) redraw(layout, !layout && doc_.kind == PreviewKind::Video);
            if (!media_.playerActive()) KillTimer(window_, mediaTimer);
        } else if (wp == mediaReleaseTimer) {
            KillTimer(window_, mediaReleaseTimer);
            if (!media_.playerActive()) {
                MediaRenderer::retireRuntime();
                if (!opened_ && !smartWarm_ && residencyMode_ != ResidencyMode::Instant) D2DContext::trimWorkingSet();
            }
        }
        return 0;
    default: break;
    }
    if (msg == devTokensChangedMessage) {
        reloadDevTokens();
        return 0;
    }
    if (msg == sourceChangeMessage) {
        if (opened_ && !opening_ && wp == static_cast<WPARAM>(contentVersion_)) {
            // Disappearance can also mean the watch handle failed. Let the
            // polling fallback reconcile the path and detect its return.
            if (!lp || IsIconic(window_)) SetTimer(window_, sourceTimer, 1200, nullptr);
            if (!IsIconic(window_)) checkSource();
        }
        return 0;
    }
    return DefWindowProcW(window_, msg, wp, lp);
}
}  // namespace fp::ui
