#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include "LaunchArguments.h"
#include "PolicySync.h"
#include "../hotkey/Preferences.h"

namespace {
struct LeaseProbe { const wchar_t* name; HANDLE started; bool acquired{}; };
DWORD WINAPI probeLease(void* data) {
    auto& probe = *static_cast<LeaseProbe*>(data);
    SetEvent(probe.started);
    PolicySyncLease lease(true, probe.name, 100);
    probe.acquired = lease.acquired;
    return 0;
}
bool policyCoordination() {
    const auto name = L"Local\\FlashPeek.ResidencySync.Test." + std::to_wstring(GetCurrentProcessId());
    const HANDLE started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!started) return false;
    LeaseProbe probe{name.c_str(), started};
    bool ok = false;
    {
        PolicySyncLease first(true, name.c_str(), 1000);
        PolicySyncLease request(false, name.c_str(), 0);
        const HANDLE thread = CreateThread(nullptr, 0, probeLease, &probe, 0, nullptr);
        if (thread) {
            ok = first.acquired && request.acquired && WaitForSingleObject(started, 1000) == WAIT_OBJECT_0 &&
                WaitForSingleObject(thread, 2000) == WAIT_OBJECT_0 && !probe.acquired;
            WaitForSingleObject(thread, INFINITE);
            CloseHandle(thread);
        }
    }
    PolicySyncLease next(true, name.c_str(), 1000);
    CloseHandle(started);
    return ok && next.acquired;
}
bool parse(const wchar_t* line, bool expected, bool newWindow = false,
    std::initializer_list<std::wstring_view> values = {}) {
    int count = 0;
    const auto args = CommandLineToArgvW(line, &count);
    if (!args) return false;
    preview_launch::Arguments parsed;
    const bool result = preview_launch::parseArguments(count, args, parsed);
    const bool ok = result == expected && (!result || (parsed.newWindow == newWindow &&
        parsed.values == std::vector<std::wstring_view>(values)));
    LocalFree(args);
    return ok;
}

bool arguments() {
    const auto path = L"D:\\My Files\\a.txt";
    const auto request = L"D:\\requests\\request.previewreq";
    return parse(LR"(FlashPeek.exe "D:\My Files\a.txt")", true, false, {path}) &&
        parse(LR"(FlashPeek.exe --new-window "D:\My Files\a.txt" --read-only)", true, true, {path, L"--read-only"}) &&
        parse(LR"(FlashPeek.exe "D:\My Files\a.txt" --new-window)", true, true, {path}) &&
        parse(LR"(FlashPeek.exe --new-window D:\requests\request.previewreq)", true, true, {request}) &&
        parse(LR"(FlashPeek.exe D:\requests\request.previewreq --new-window)", true, true, {request}) &&
        parse(LR"(FlashPeek.exe --new-window -- --new-window)", true, true, {L"--", L"--new-window"}) &&
        parse(LR"(FlashPeek.exe --lang --new-window a.txt)", true, false, {L"--lang", L"--new-window", L"a.txt"}) &&
        parse(LR"(FlashPeek.exe --new-window --new-window a.txt)", false) &&
        parse(LR"(FlashPeek.exe --new-window --close)", false) &&
        parse(LR"(FlashPeek.exe --new-window)", false);
}

bool write(const std::wstring& path, std::string_view bytes) {
    preferences::File file{CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)};
    DWORD written = 0;
    return file.value != INVALID_HANDLE_VALUE &&
        WriteFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
}

bool settings() {
    wchar_t temp[MAX_PATH]{}, dir[MAX_PATH]{};
    if (!GetTempPathW(ARRAYSIZE(temp), temp) || !GetTempFileNameW(temp, L"pvt", 0, dir) ||
        !DeleteFileW(dir)) return false;
    const auto path = std::wstring(dir) + L"\\preferences.json";
    const std::string original = "\xef\xbb\xbf { \"other\":{\"a\":[true,-7.5e+2,\"字体\"]}, \"enable\\u0046ontPreview\":false }\r\n";
    auto expected = original;
    expected.replace(expected.rfind("false"), 5, "true");
    const std::string invalid = "{\"unrelated\":1,}";
    const std::string missingKey = R"({ "inner": {"enableFontPreview":true}, "text":"\"enableFontPreview\":true" })";
    std::string actual;
    const auto same = [&](const std::string& bytes) { return preferences::load(path, actual) && actual == bytes; };
    const auto mode = preferences::Setting::Resident;
    bool ok = preferences::enabled(path, mode) && preferences::toggle(path, mode) &&
        same(R"({"instantResident":false})") && !preferences::enabled(path, mode) &&
        preferences::toggle(path, mode) && same(R"({"instantResident":true})") &&
        write(path, "{}") && !preferences::enabled(path, preferences::Setting::Font) && preferences::toggle(path, preferences::Setting::Font) && same(R"({"enableFontPreview":true})") &&
        preferences::enabled(path, preferences::Setting::Font) && preferences::toggle(path, preferences::Setting::Font) && same(R"({"enableFontPreview":false})") &&
        !preferences::enabled(path, preferences::Setting::Font) && write(path, original) && preferences::toggle(path, preferences::Setting::Font) && same(expected) &&
        preferences::toggle(path, preferences::Setting::Font) && same(original) && write(path, missingKey) && !preferences::enabled(path, preferences::Setting::Font) &&
        preferences::toggle(path, preferences::Setting::Font) && preferences::enabled(path, preferences::Setting::Font) &&
        same(missingKey.substr(0, missingKey.size() - 2) + ",\"enableFontPreview\":true }") &&
        write(path, invalid) && !preferences::enabled(path, preferences::Setting::Font) && !preferences::toggle(path, preferences::Setting::Font) && same(invalid);
    using residency::Mode;
    const std::string smartSeed = "\xef\xbb\xbf { \"instantResident\":false, \"other\":9007199254740993, \"enableFontPreview\":true }\r\n";
    const auto withMode = [&](std::string_view mode) {
        auto updated = smartSeed;
        updated.insert(updated.rfind("true") + 4, ",\"residencyMode\":\"" + std::string(mode) + "\"");
        return updated;
    };
    ok = ok && write(path, "{}") && preferences::mode(path) == Mode::Instant &&
        write(path, smartSeed) && preferences::mode(path) == Mode::LowMemory &&
        preferences::setMode(path, Mode::Smart) && same(withMode("smart")) && preferences::mode(path) == Mode::Smart &&
        preferences::setMode(path, Mode::Instant) && same(withMode("instant")) && preferences::mode(path) == Mode::Instant &&
        preferences::setMode(path, Mode::LowMemory) && same(withMode("low-memory")) && preferences::mode(path) == Mode::LowMemory &&
        write(path, withMode("future")) && preferences::mode(path) == Mode::LowMemory &&
        write(path, invalid) && preferences::mode(path) == Mode::LowMemory &&
        !preferences::setMode(path, Mode::Smart) && same(invalid);
    const bool cleaned = DeleteFileW(path.c_str()) && RemoveDirectoryW(dir);
    return ok && cleaned;
}
}

int main() {
    if (!policyCoordination()) { std::fputs("Policy coordination tests failed\n", stderr); return 1; }
    if (!arguments()) { std::fputs("Launcher argument tests failed\n", stderr); return 1; }
    if (!settings()) { std::fputs("Preferences tests failed\n", stderr); return 1; }
    std::puts("Launcher argument and preferences tests passed.");
}
