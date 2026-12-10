#include "Updater.h"
#include "Phase3Models.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <optional>

namespace fp {
namespace {
constexpr size_t jsonLimit = 64u << 10;
constexpr DWORD timeoutMs = 4000;

bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool alpha(wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'); }
bool hex(wchar_t c) { return digit(c) || (c >= L'A' && c <= L'F') || (c >= L'a' && c <= L'f'); }
bool digits(std::wstring_view text) {
    if (text.empty()) return false;
    for (auto c : text) if (!digit(c)) return false;
    return true;
}

std::wstring_view part(std::wstring_view& text) {
    const auto dot = text.find(L'.');
    const auto piece = text.substr(0, dot);
    text.remove_prefix(dot == text.npos ? text.size() : dot + 1);
    return piece;
}

bool identifiers(std::wstring_view rest, bool prerelease) {
    if (rest.empty() || rest.back() == L'.') return false;
    while (!rest.empty()) {
        const auto id = part(rest);
        if (id.empty() || (prerelease && id.size() > 1 && id[0] == L'0' && digits(id))) return false;
        for (auto c : id) if (!alpha(c) && !digit(c) && c != L'-') return false;
    }
    return true;
}

struct SemVer {
    std::array<std::wstring_view, 3> numbers;
    std::wstring_view pre;
    bool valid = false;
    explicit SemVer(std::wstring_view text) {
        if (text.empty() || text.size() > 256) return;
        if (const auto plus = text.find(L'+'); plus != text.npos) {
            if (!identifiers(text.substr(plus + 1), false)) return;
            text = text.substr(0, plus);
        }
        if (const auto dash = text.find(L'-'); dash != text.npos) {
            pre = text.substr(dash + 1);
            if (!identifiers(pre, true)) return;
            text = text.substr(0, dash);
        }
        if (text.empty() || text.back() == L'.') return;
        for (auto& number : numbers) {
            number = part(text);
            if (!digits(number) || (number.size() > 1 && number[0] == L'0')) return;
        }
        valid = text.empty();
    }
};

bool newer(const SemVer& left, const SemVer& right) {
    const auto numeric = [](std::wstring_view a, std::wstring_view b) {
        return a.size() == b.size() ? a > b : a.size() > b.size();
    };
    for (size_t i = 0; i < left.numbers.size(); ++i)
        if (left.numbers[i] != right.numbers[i]) return numeric(left.numbers[i], right.numbers[i]);
    auto a = left.pre, b = right.pre;
    if (a.empty() || b.empty()) return a.empty() && !b.empty();
    while (!a.empty() && !b.empty()) {
        const auto x = part(a), y = part(b);
        if (x == y) continue;
        const bool nx = digits(x), ny = digits(y);
        if (nx != ny) return ny;
        return nx ? numeric(x, y) : x > y;
    }
    return !a.empty();
}

bool httpsUrl(std::wstring_view url) {
    if (url.size() <= 8 || url.size() > 4096 ||
        CompareStringOrdinal(url.data(), 8, L"https://", 8, TRUE) != CSTR_EQUAL) return false;
    for (size_t i = 0; i < url.size(); ++i) {
        const auto c = url[i];
        if (c <= 32 || c >= 127 || c == L'\\' || c == L'#' || c == L'"' ||
            c == L'<' || c == L'>' || c == L'\x60' || c == L'{' || c == L'}') return false;
        if (c == L'%' && (i + 2 >= url.size() || !hex(url[i + 1]) || !hex(url[i + 2]))) return false;
    }
    auto authority = url.substr(8);
    authority = authority.substr(0, authority.find_first_of(L"/?"));
    std::wstring_view host;
    if (authority.starts_with(L"[")) {
        const auto close = authority.find(L']');
        if (close == authority.npos || close <= 1) return false;
        host = authority.substr(1, close - 1);
        if (host.find(L':') == host.npos) return false;
        for (const auto c : host) if (!hex(c) && c != L':' && c != L'.') return false;
        authority.remove_prefix(close + 1);
    } else {
        const auto colon = authority.find(L':');
        host = authority.substr(0, colon);
        authority.remove_prefix(host.size());
        for (const auto c : host) if (!alpha(c) && !digit(c) && c != L'-' && c != L'.') return false;
        if (host.empty() || host.front() == L'.' || host.front() == L'-' || host.ends_with(L"..") ||
            host.find(L"..") != host.npos) return false;
    }
    if (authority.empty()) return true;
    if (authority.front() != L':') return false;
    const auto port = authority.substr(1);
    if (!digits(port) || port.size() > 5) return false;
    unsigned value = 0;
    for (const auto c : port) value = value * 10 + static_cast<unsigned>(c - L'0');
    return value > 0 && value <= 65535;
}

UpdateResult status(UpdateStatus value) {
    UpdateResult result;
    result.status = value;
    return result;
}

template<class T> T proc(HMODULE dll, const char* name) {
    const auto address = GetProcAddress(dll, name);
    T result{};
    static_assert(sizeof(result) == sizeof(address));
    std::memcpy(&result, &address, sizeof(result));
    return result;
}

struct Http {
    // Keep the module reference for the process lifetime: a timed-out request
    // can still have callbacks queued after its handles are closed.
    HMODULE dll = LoadLibraryExW(L"winhttp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#define FP_WINHTTP(name) decltype(&WinHttp##name) name = dll ? proc<decltype(name)>(dll, "WinHttp" #name) : nullptr
    FP_WINHTTP(CrackUrl);
    FP_WINHTTP(Open);
    FP_WINHTTP(Connect);
    FP_WINHTTP(OpenRequest);
    FP_WINHTTP(SetTimeouts);
    FP_WINHTTP(SetOption);
    FP_WINHTTP(SetStatusCallback);
    FP_WINHTTP(SendRequest);
    FP_WINHTTP(ReceiveResponse);
    FP_WINHTTP(QueryHeaders);
    FP_WINHTTP(ReadData);
    FP_WINHTTP(CloseHandle);
#undef FP_WINHTTP
    explicit operator bool() const {
        return CrackUrl && Open && Connect && OpenRequest && SetTimeouts && SetOption && SetStatusCallback &&
            SendRequest && ReceiveResponse && QueryHeaders && ReadData && CloseHandle;
    }
};

struct Completion {
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::atomic_uint refs{1}; // caller plus the registered request
    std::atomic<DWORD> notification{0}, count{0}, error{0};
    std::array<char, 8192> buffer{};
    ~Completion() { if (event) CloseHandle(event); }
    void release() { if (refs.fetch_sub(1) == 1) delete this; }
    static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD code, void* info, DWORD bytes) {
        if (!context) return;
        auto& self = *reinterpret_cast<Completion*>(context);
        if (code == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
            self.release();
        } else if (code != WINHTTP_CALLBACK_STATUS_HANDLE_CREATED) {
            self.count.store(bytes, std::memory_order_relaxed);
            if (code == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR && bytes >= sizeof(WINHTTP_ASYNC_RESULT))
                self.error.store(static_cast<const WINHTTP_ASYNC_RESULT*>(info)->dwError, std::memory_order_relaxed);
            self.notification.store(code, std::memory_order_release);
            SetEvent(self.event);
        }
    }
};

UpdateStatus httpError(DWORD code) {
    return code == ERROR_WINHTTP_TIMEOUT ? UpdateStatus::TimedOut : UpdateStatus::NetworkError;
}
} // namespace

bool isNewerSemVer(std::wstring_view candidate, std::wstring_view current) {
    const SemVer a(candidate), b(current);
    return a.valid && b.valid && newer(a, b);
}

UpdateResult parseUpdateManifest(std::string_view json, std::wstring_view currentVersion) {
    const SemVer current(currentVersion);
    if (!current.valid) return status(UpdateStatus::InvalidVersion);
    if (json.size() > jsonLimit) return status(UpdateStatus::TooLarge);
    phase3_detail::Json document;
    using Kind = phase3_detail::Json::Kind;
    if (phase3_detail::parseJson(json, document) != phase3_detail::InputStatus::Ok || document.kind != Kind::Object)
        return status(UpdateStatus::InvalidManifest);
    const auto* version = document.get(L"version");
    const auto* installer = document.get(L"installerUrl");
    const auto* sha = document.get(L"sha256");
    const auto* notes = document.get(L"notes");
    if (!version || version->kind != Kind::String || !installer || installer->kind != Kind::String ||
        !httpsUrl(installer->text) || !sha || sha->kind != Kind::String || sha->text.size() != 64 ||
        (notes && notes->kind != Kind::String)) return status(UpdateStatus::InvalidManifest);
    for (const auto c : sha->text) if (!hex(c)) return status(UpdateStatus::InvalidManifest);
    const SemVer candidate(version->text);
    if (!candidate.valid) return status(UpdateStatus::InvalidManifest);
    return {newer(candidate, current) ? UpdateStatus::Available : UpdateStatus::UpToDate,
        version->text, installer->text, sha->text, notes ? notes->text : L""};
}

UpdateResult checkForUpdate(std::wstring_view feedUrl, std::wstring_view currentVersion) {
    if (!SemVer(currentVersion).valid) return status(UpdateStatus::InvalidVersion);
    if (!httpsUrl(feedUrl)) return status(UpdateStatus::InvalidUrl);
    const auto deadline = GetTickCount64() + timeoutMs;
    static const Http http;
    if (!http) return status(UpdateStatus::NetworkError);
    URL_COMPONENTSW parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
    if (!http.CrackUrl(feedUrl.data(), static_cast<DWORD>(feedUrl.size()), 0, &parts) ||
        parts.nScheme != INTERNET_SCHEME_HTTPS || !parts.dwHostNameLength) return status(UpdateStatus::InvalidUrl);
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring target = parts.dwUrlPathLength ? std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) : L"/";
    if (parts.dwExtraInfoLength) target.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    const auto release = [](Completion* state) { state->release(); };
    const std::unique_ptr<Completion, decltype(release)> state(new Completion, release);
    if (!state->event) return status(UpdateStatus::NetworkError);
    const auto close = [](HINTERNET handle) { http.CloseHandle(handle); };
    using Internet = std::unique_ptr<void, decltype(close)>;
    const Internet session(http.Open(L"FlashPeek Native", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC), close);
    if (!session || !http.SetTimeouts(session.get(), timeoutMs, timeoutMs, timeoutMs, timeoutMs))
        return status(UpdateStatus::NetworkError);
    const Internet connection(http.Connect(session.get(), host.c_str(), parts.nPort, 0), close);
    if (!connection) return status(UpdateStatus::NetworkError);
    const Internet request(http.OpenRequest(connection.get(), L"GET", target.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE), close);
    if (!request) return status(UpdateStatus::NetworkError);
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    BOOL rejectUserInfo = TRUE;
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(state.get());
    if (!http.SetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect)) ||
        !http.SetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !http.SetOption(request.get(), WINHTTP_OPTION_REJECT_USERPWD_IN_URL, &rejectUserInfo, sizeof(rejectUserInfo)) ||
        !http.SetOption(request.get(), WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) ||
        http.SetStatusCallback(request.get(), Completion::callback, WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE |
            WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE | WINHTTP_CALLBACK_FLAG_READ_COMPLETE |
            WINHTTP_CALLBACK_FLAG_REQUEST_ERROR | WINHTTP_CALLBACK_FLAG_HANDLES, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
        return status(UpdateStatus::NetworkError);
    state->refs.fetch_add(1);
    const auto wait = [&](BOOL started, DWORD expected) -> std::optional<UpdateStatus> {
        if (!started) return httpError(GetLastError());
        const auto now = GetTickCount64();
        if (now >= deadline) return UpdateStatus::TimedOut;
        const auto waited = WaitForSingleObject(state->event, static_cast<DWORD>(deadline - now));
        if (waited == WAIT_TIMEOUT) return UpdateStatus::TimedOut;
        if (waited != WAIT_OBJECT_0) return UpdateStatus::NetworkError;
        if (state->notification.load(std::memory_order_acquire) != expected) return httpError(state->error.load());
        return std::nullopt;
    };
    if (const auto error = wait(http.SendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
        WINHTTP_NO_REQUEST_DATA, 0, 0, context), WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE)) return status(*error);
    if (const auto error = wait(http.ReceiveResponse(request.get(), nullptr), WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE))
        return status(*error);
    DWORD code = 0, bytes = sizeof(code);
    if (!http.QueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &code, &bytes, WINHTTP_NO_HEADER_INDEX) || code != 200)
        return status(UpdateStatus::NetworkError);
    std::string json;
    for (;;) {
        if (GetTickCount64() >= deadline) return status(UpdateStatus::TimedOut);
        // At the exact limit only read a single byte to distinguish EOF from overflow.
        const auto want = std::min(state->buffer.size(), jsonLimit + 1 - json.size());
        if (const auto error = wait(http.ReadData(request.get(), state->buffer.data(), static_cast<DWORD>(want),
            nullptr), WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) return status(*error);
        const auto count = state->count.load(std::memory_order_relaxed);
        if (!count) break;
        if (count > want || count > jsonLimit - json.size()) return status(UpdateStatus::TooLarge);
        json.append(state->buffer.data(), count);
    }
    return parseUpdateManifest(json, currentVersion);
}
} // namespace fp
