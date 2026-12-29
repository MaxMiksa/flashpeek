#include "IpcChannel.h"

#include <algorithm>
#include <mutex>
#include <deque>
#include <cstring>
#include <memory>
#include <sddl.h>
#include <system_error>
#include <utility>

namespace fp {
namespace {

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) noexcept : value_(value) {}
    ~Handle() { if (*this) CloseHandle(value_); }
    Handle(Handle&& other) noexcept : value_(other.release()) {}
    void swap(Handle& other) noexcept { std::swap(value_, other.value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const noexcept { return value_ && value_ != INVALID_HANDLE_VALUE; }
    operator HANDLE() const noexcept { return value_; }
    HANDLE release() noexcept { return std::exchange(value_, nullptr); }
private:
    HANDLE value_;
};

struct LocalMemory {
    HLOCAL value = nullptr;
    ~LocalMemory() { LocalFree(value); }
};

std::wstring currentUserSid() {
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) return {};
    const Handle token(rawToken);
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (size == 0) return {};
    auto info = std::make_unique_for_overwrite<unsigned char[]>(size);
    if (!GetTokenInformation(token, TokenUser, info.get(), size, &size)) return {};
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(info.get())->User.Sid, &sid)) return {};
    const LocalMemory allocation{sid};
    return sid;
}

std::wstring pipeName(const std::wstring& executable, const std::wstring& sid) {
    if (executable.empty() || executable.find(L'\0') != executable.npos || sid.empty()) return {};
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return {};

    std::wstring source = executable;
    std::replace(source.begin(), source.end(), L'/', L'\\');
    if (source.starts_with(L"\\\\?\\UNC\\")) source.replace(0, 8, L"\\\\");
    else if (source.starts_with(L"\\\\?\\") && source.size() >= 7 && source[5] == L':') source.erase(0, 4);
    const DWORD capacity = GetFullPathNameW(source.c_str(), 0, nullptr, nullptr);
    if (capacity == 0 || capacity > 32768) return {};
    std::wstring fullPath(capacity, L'\0');
    const DWORD length = GetFullPathNameW(source.c_str(), capacity, fullPath.data(), nullptr);
    if (length == 0 || length >= capacity) return {};
    const int foldedSize = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
        fullPath.data(), static_cast<int>(length), nullptr, 0, nullptr, nullptr, 0);
    if (foldedSize <= 0) return {};
    std::wstring folded(static_cast<size_t>(foldedSize), L'\0');
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, fullPath.data(), static_cast<int>(length),
        folded.data(), foldedSize, nullptr, nullptr, 0) != foldedSize) return {};

    uint64_t hash = 14695981039346656037ull;
    for (const uint16_t ch : folded) {
        hash = (hash ^ (ch & 0xffu)) * 1099511628211ull;
        hash = (hash ^ (ch >> 8)) * 1099511628211ull;
    }
    wchar_t hex[17]{};
    for (size_t i = 16; i > 0; --i) {
        hex[i - 1] = L"0123456789abcdef"[hash & 0xf];
        hash >>= 4;
    }
    return L"\\\\.\\pipe\\FlashPeek.Native.v1." + sid + L"." + std::to_wstring(session) + L"." + hex;
}

// Fixed-width, padding-free headers on a byte pipe. The receiver reads
// directly into the result strings regardless of the sender's write boundaries.
constexpr uint32_t requestTag = 0x31515046;  // FPQ1
constexpr uint32_t responseTag = 0x31525046;  // FPR1
constexpr uint32_t maxPathUnits = 32767;
constexpr uint32_t maxResponseBytes = 1024 * 1024;
constexpr uint32_t waitFlag = 1, newFlag = 2, readOnlyFlag = 4, closeFlag = 8, traceFlag = 16;
constexpr uint32_t allFlags = waitFlag | newFlag | readOnlyFlag | closeFlag | traceFlag;
constexpr DWORD serverIoMs = 5000;

struct RequestHeader {
    uint32_t tag;
    uint32_t pathUnits;
    uint32_t flags;
    uint32_t reserved;
    uint64_t hwnd;
};

struct ResponseHeader {
    uint32_t tag;
    int32_t exitCode;
    uint32_t stdoutBytes;
    uint32_t stderrBytes;
    StageTimings timings;
};

static_assert(sizeof(wchar_t) == 2 && sizeof(RequestHeader) == 24 && sizeof(ResponseHeader) == 56);

struct Deadline {
    uint64_t until;
    explicit Deadline(DWORD ms) : until(GetTickCount64() + ms) {}
    DWORD remaining() const {
        const uint64_t now = GetTickCount64();
        return now >= until ? 0 : static_cast<DWORD>((std::min)(until - now, uint64_t{INFINITE - 1}));
    }
};

class PipeIo {
public:
    PipeIo(HANDLE pipe, HANDLE event, HANDLE stopEvent = nullptr) : pipe_(pipe), event_(event), stop_(stopEvent) {}

    bool connect() {
        if (stopped()) return false;
        OVERLAPPED operation = prepare();
        if (ConnectNamedPipe(pipe_, &operation)) return true;
        const DWORD error = GetLastError();
        DWORD transferred = 0;
        return error == ERROR_PIPE_CONNECTED ||
            (error == ERROR_IO_PENDING && complete(operation, INFINITE, transferred));
    }

    bool read(void* data, DWORD size, const Deadline& deadline) {
        auto* bytes = static_cast<unsigned char*>(data);
        while (size != 0) {
            if (stopped()) return false;
            OVERLAPPED operation = prepare();
            DWORD count = 0;
            if (!ReadFile(pipe_, bytes, size, &count, &operation) &&
                (GetLastError() != ERROR_IO_PENDING || !complete(operation, deadline.remaining(), count))) return false;
            if (count == 0) return false;
            bytes += count;
            size -= count;
        }
        return true;
    }

    bool write(const void* data, DWORD size, const Deadline& deadline) {
        auto* bytes = static_cast<const unsigned char*>(data);
        while (size != 0) {
            if (stopped()) return false;
            OVERLAPPED operation = prepare();
            DWORD count = 0;
            if (!WriteFile(pipe_, bytes, size, &count, &operation) &&
                (GetLastError() != ERROR_IO_PENDING || !complete(operation, deadline.remaining(), count))) return false;
            if (count == 0) return false;
            bytes += count;
            size -= count;
        }
        return true;
    }

private:
    bool stopped() const { return stop_ && WaitForSingleObject(stop_, 0) == WAIT_OBJECT_0; }

    OVERLAPPED prepare() const {
        ResetEvent(event_);
        OVERLAPPED operation{};
        operation.hEvent = event_;
        return operation;
    }

    bool complete(OVERLAPPED& operation, DWORD timeout, DWORD& count) const {
        const HANDLE events[] = {stop_, event_};
        const DWORD result = stop_ ? WaitForMultipleObjects(2, events, FALSE, timeout) :
            WaitForSingleObject(event_, timeout);
        if (result == WAIT_OBJECT_0 + (stop_ ? 1u : 0u))
            return GetOverlappedResult(pipe_, &operation, &count, FALSE) != FALSE;
        CancelIoEx(pipe_, &operation);
        // The stack OVERLAPPED and caller's buffer must outlive cancellation.
        GetOverlappedResult(pipe_, &operation, &count, TRUE);
        return false;
    }

    HANDLE pipe_, event_, stop_;
};

bool readRequest(PipeIo& pipe, CliRequest& req) {
    const Deadline deadline(serverIoMs);
    RequestHeader frame{};
    if (!pipe.read(&frame, sizeof(frame), deadline) || frame.tag != requestTag ||
        frame.pathUnits > maxPathUnits || (frame.flags & ~allFlags) != 0 || frame.reserved != 0) return false;
    req.path.resize(frame.pathUnits);
    if (!pipe.read(req.path.data(), frame.pathUnits * sizeof(wchar_t), deadline) ||
        req.path.find(L'\0') != req.path.npos) return false;
    req.wait = (frame.flags & waitFlag) != 0;
    req.newWindow = (frame.flags & newFlag) != 0;
    req.readOnly = (frame.flags & readOnlyFlag) != 0;
    req.close = (frame.flags & closeFlag) != 0;
    req.benchTrace = (frame.flags & traceFlag) != 0;
    req.foregroundHwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(frame.hwnd));
    return true;
}

bool writeResponse(PipeIo& pipe, const CliResponse& resp) {
    if (resp.stdoutText.size() > maxResponseBytes || resp.stderrText.size() > maxResponseBytes - resp.stdoutText.size())
        return false;
    const Deadline deadline(serverIoMs);
    const ResponseHeader frame{responseTag, resp.exitCode, static_cast<uint32_t>(resp.stdoutText.size()),
        static_cast<uint32_t>(resp.stderrText.size()), resp.timings};
    if (!pipe.write(&frame, sizeof(frame), deadline) ||
        !pipe.write(resp.stdoutText.data(), frame.stdoutBytes, deadline) ||
        !pipe.write(resp.stderrText.data(), frame.stderrBytes, deadline)) return false;
    // DisconnectNamedPipe can discard unread bytes. The client's ack confirms
    // delivery without an uncancellable FlushFileBuffers on the server.
    unsigned char ack = 0;
    return pipe.read(&ack, sizeof(ack), deadline) && ack == 0x06;
}

constexpr DWORD pipeCount = 8;
HANDLE listenPipe(const std::wstring& name, PSECURITY_DESCRIPTOR descriptor, bool first) {
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    return CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
        (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        pipeCount, 4096, 4096, 0, &security);
}

// One consumer preserves request order and the resident's single pending call.
// No extra permanent dispatcher thread when the tray is idle.
struct Dispatch {
    struct Call { Handle pipe; CliRequest request; };
    HANDLE stop;
    const CliPipeServer::Handler& handler;
    std::mutex gate;
    std::deque<Call> queue;
    bool busy = false;

    static void CALLBACK drain(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept {
        auto& self = *static_cast<Dispatch*>(context);
        for (;;) {
            std::unique_lock lock(self.gate);
            if (self.queue.empty() || WaitForSingleObject(self.stop, 0) != WAIT_TIMEOUT) {
                self.busy = false;
                return;
            }
            auto call = std::move(self.queue.front());
            self.queue.pop_front();
            lock.unlock();
            try {
                // A client may have timed out while queued. Do not open a stale request.
                DWORD available{};
                if (!PeekNamedPipe(call.pipe, nullptr, 0, nullptr, &available, nullptr)) continue;
                Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
                if (!event) continue;
                PipeIo io(call.pipe, event, self.stop);
                CliResponse response;
                try { response = self.handler(call.request); }
                catch (...) {
                    response.exitCode = 1;
                    response.stderrText = "FlashPeek could not process the request.";
                }
                writeResponse(io, response);
            } catch (...) {}
        }
    }
};

void serve(HANDLE rawPipe, HANDLE rawEvent, HANDLE stopEvent, const CliPipeServer::Handler& handler,
           const std::wstring& name, PSECURITY_DESCRIPTOR descriptor) {
    Handle pipe(rawPipe), event(rawEvent);
    const LocalMemory security{descriptor};
    Dispatch dispatch{stopEvent, handler};
    auto work = CreateThreadpoolWork(Dispatch::drain, &dispatch, nullptr);
    if (!work) return;
    while (WaitForSingleObject(stopEvent, 0) == WAIT_TIMEOUT) {
        PipeIo io(pipe, event, stopEvent);
        try {
            CliRequest request;
            if (io.connect() && readRequest(io, request)) {
                Handle next(listenPipe(name, descriptor, false));
                if (next) {
                    std::lock_guard lock(dispatch.gate);
                    dispatch.queue.push_back({Handle{}, std::move(request)});
                    dispatch.queue.back().pipe.swap(pipe);
                    pipe.swap(next);
                    if (!dispatch.busy) {
                        dispatch.busy = true;
                        SubmitThreadpoolWork(work);
                    }
                    continue;
                }
                // Capacity exhausted: do not execute an unacknowledged request.
                writeResponse(io, {1, {}, "Preview queue busy.", {}});
            }
        } catch (...) { /* Drop only this connection. */ }
        DisconnectNamedPipe(pipe);
    }
    WaitForThreadpoolWorkCallbacks(work, TRUE);
    CloseThreadpoolWork(work);
}

} // namespace

std::wstring buildCliPipeName(const std::wstring& exePath) { return pipeName(exePath, currentUserSid()); }

bool sendCliPipeRequest(const std::wstring& exePath, const CliRequest& req, CliResponse& resp, uint32_t timeoutMs) {
    if (req.path.size() > maxPathUnits || req.path.find(L'\0') != req.path.npos) return false;
    const std::wstring name = buildCliPipeName(exePath);
    if (name.empty()) return false;
    const Deadline deadline(timeoutMs);
    HANDLE rawPipe;
    for (;;) {
        rawPipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (rawPipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_PIPE_BUSY) return false;
        const DWORD remaining = deadline.remaining();
        if (remaining == 0 || !WaitNamedPipeW(name.c_str(), remaining)) return false;
    }
    const Handle pipe(rawPipe), event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) return false;
    PipeIo io(pipe, event);
    const uint32_t flags = (req.wait ? waitFlag : 0) | (req.newWindow ? newFlag : 0) |
        (req.readOnly ? readOnlyFlag : 0) | (req.close ? closeFlag : 0) | (req.benchTrace ? traceFlag : 0);
    const RequestHeader request{requestTag, static_cast<uint32_t>(req.path.size()), flags, 0,
        reinterpret_cast<uintptr_t>(req.foregroundHwnd)};
    ResponseHeader header{};
    // Post the common header and path in one write so the broker need not
    // wake up between them. Keep long paths bounded without a second allocation.
    const DWORD bytes = request.pathUnits * sizeof(wchar_t);
    unsigned char packet[sizeof(request) + MAX_PATH * sizeof(wchar_t)];
    if (request.pathUnits <= MAX_PATH) {
        std::memcpy(packet, &request, sizeof(request));
        if (bytes) std::memcpy(packet + sizeof(request), req.path.data(), bytes);
        if (!io.write(packet, static_cast<DWORD>(sizeof(request)) + bytes, deadline)) return false;
    } else if (!io.write(&request, sizeof(request), deadline) ||
               !io.write(req.path.data(), bytes, deadline)) return false;
    if (!io.read(&header, sizeof(header), deadline) || header.tag != responseTag ||
        header.stdoutBytes > maxResponseBytes || header.stderrBytes > maxResponseBytes - header.stdoutBytes) return false;
    CliResponse result;
    result.exitCode = header.exitCode;
    result.timings = header.timings;
    result.stdoutText.resize(header.stdoutBytes);
    result.stderrText.resize(header.stderrBytes);
    if (!io.read(result.stdoutText.data(), header.stdoutBytes, deadline) ||
        !io.read(result.stderrText.data(), header.stderrBytes, deadline)) return false;
    const unsigned char ack = 0x06;
    io.write(&ack, sizeof(ack), deadline);
    resp = std::move(result);
    return true;
}

CliPipeServer::~CliPipeServer() { stop(); }

bool CliPipeServer::start(const std::wstring& exePath, Handler handler) {
    if (worker_.joinable() || !handler) return false;
    const std::wstring sid = currentUserSid();
    const std::wstring name = pipeName(exePath, sid);
    if (name.empty()) return false;
    const std::wstring sddl = L"D:P(D;;GA;;;NU)(A;;GA;;;" + sid + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
        return false;
    LocalMemory securityDescriptor{descriptor};
    Handle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    Handle ioEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stopEvent || !ioEvent) return false;
    Handle pipe(listenPipe(name, descriptor, true));
    if (!pipe) return false;
    try {
        worker_ = std::thread(serve, static_cast<HANDLE>(pipe), static_cast<HANDLE>(ioEvent),
            static_cast<HANDLE>(stopEvent), std::move(handler), name, descriptor);
    } catch (const std::system_error&) {
        return false;
    }
    securityDescriptor.value = nullptr;
    pipe.release();
    ioEvent.release();
    stopEvent_ = stopEvent.release();
    return true;
}

void CliPipeServer::stop() noexcept {
    if (!worker_.joinable()) return;
    SetEvent(stopEvent_);
    worker_.join();
    CloseHandle(std::exchange(stopEvent_, nullptr));
}

} // namespace fp
