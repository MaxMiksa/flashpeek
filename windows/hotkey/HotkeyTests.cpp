#include "GestureDispatch.h"
#include "HotkeyShortcut.h"
#include "ClipboardPreview.h"
#include "Preferences.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace {
using hotkey::Shortcut;
using hotkey::ShortcutError;

constexpr Shortcut space{VK_SPACE, 0};
constexpr Shortcut ctrlSpace{VK_SPACE, hotkey::Ctrl};
constexpr Shortcut altSpace{VK_SPACE, hotkey::Alt};
constexpr Shortcut f8{VK_F8, 0};
constexpr Shortcut ctrlShiftF9{VK_F9, hotkey::Ctrl | hotkey::Shift};

bool check(bool passed, const char* message) {
    if (!passed) std::fprintf(stderr, "HotkeyTests: %s\n", message);
    return passed;
}

bool bindings() {
    const auto noConflict = [](Shortcut) { return false; };
    if (!check(hotkey::DefaultShortcut == space, "default shortcut is not Space")) return false;
    const struct { const char* text; Shortcut expected; } valid[] = {
        {"Space", space}, {"  cTrL+sPaCe  ", ctrlSpace}, {"Alt+Space", altSpace},
        {"F8", f8}, {"Shift+Ctrl+f9", ctrlShiftF9},
    };
    for (const auto& entry : valid) {
        Shortcut parsed{};
        Shortcut roundTrip{};
        if (!check(hotkey::parseShortcut(entry.text, parsed) == ShortcutError::None && parsed == entry.expected, entry.text) ||
            !check(hotkey::validateShortcut(parsed, noConflict) == ShortcutError::None, entry.text) ||
            !check(hotkey::parseShortcut(hotkey::formatShortcut(parsed), roundTrip) == ShortcutError::None &&
                roundTrip == parsed, "formatted shortcut did not round-trip")) return false;
    }
    for (const char* text : {"", "Ctrl+", "Space+Ctrl", "Ctrl++Space", "Ctrl+Ctrl+Space"}) {
        Shortcut parsed{};
        if (!check(hotkey::parseShortcut(text, parsed) == ShortcutError::Invalid, "accepted a malformed chord")) return false;
    }

    const Shortcut rejected[] = {
        {'A', 0}, {'1', 0}, {VK_SPACE, hotkey::Shift}, {VK_SPACE, hotkey::Win},
        {VK_SPACE, hotkey::Ctrl | hotkey::Alt}, {VK_TAB, hotkey::Alt}, {VK_F4, hotkey::Alt}, {VK_F12, 0},
    };
    for (const auto shortcut : rejected) {
        if (!check(hotkey::validateShortcut(shortcut, noConflict) != ShortcutError::None,
                "accepted a forbidden or reserved chord")) return false;
    }
    const auto occupied = [](Shortcut shortcut) { return shortcut == ctrlSpace; };
    return check(hotkey::validateShortcut(ctrlSpace, occupied) == ShortcutError::InUse &&
        hotkey::validateShortcut(altSpace, occupied) == ShortcutError::None,
        "conflict check did not distinguish the occupied chord");
}

bool clipboardPaths() {
    using clipboard_preview::pathFromText;
    if (!check(pathFromText(L" \r\n\"D:\\项目 文件\\预算.xlsx\"\r\n") == L"D:\\项目 文件\\预算.xlsx" &&
        pathFromText(L"\"D:\\\"") == L"D:\\" && pathFromText(L"d:/docs/a & b.md") == L"d:/docs/a & b.md",
        "clipboard path lost quotes, spaces, Unicode or drive root")) return false;
    for (const auto text : {L"", L"hello", L"D:relative", L"file:///D:/file", L"https://example.org",
        L"\\\\host\\share", L"\\\\?\\D:\\file", L"D:\\a\nD:\\b", L"\"D:\\a\" \"D:\\b\"",
        L"D:\\a:stream", L"D:\\*.txt", L"--close", L"\"D:\\a", L"..\\file"})
        if (!check(pathFromText(text).empty(), "accepted non-path clipboard text")) return false;
    return true;
}

bool gestureSafety() {
    hotkey::Gesture gesture;
    int published = 0;
    const auto publish = [&] { ++published; };
    const auto accept = [] { return true; };
    const auto reject = [] { return false; };
    // A key first pressed with the shortcut paused or in an edit field
    // stays unclaimed even if the next repeat becomes eligible.
    if (!check(!gesture.down(VK_F8, reject) && !gesture.down(VK_F8, accept) &&
        !gesture.up(VK_F8, publish), "a repeat claimed a previously rejected key")) return false;
    if (!check(gesture.down(VK_F8, accept), "custom key down did not capture")) return false;
    gesture.cancel();
    if (!check(gesture.up(VK_F8, publish) && published == 0, "reconfiguration published a held key")) return false;
    if (!check(gesture.down(VK_F8, accept), "custom key did not re-arm after release")) return false;
    gesture.releaseCapture(); // Focus left the file list before a repeat/release.
    return check(!gesture.down(VK_F8, accept) && !gesture.up(VK_F8, publish) && published == 0 &&
        gesture.down(VK_F8, accept) && gesture.up(VK_F8, publish) && published == 1,
        "focus loss consumed input or broke the next gesture");
}

bool writeFixture(const std::wstring& path, std::string_view json) {
    std::ofstream file(std::filesystem::path{path}, std::ios::binary | std::ios::trunc);
    file << json;
    file.close();
    return check(static_cast<bool>(file), "could not write a test preference fixture");
}

bool hasConfig(const std::wstring& path, Shortcut shortcut, bool enabled, const char* message) {
    const auto config = preferences::shortcut(path);
    return check(config.shortcut == shortcut && config.enabled == enabled, message);
}

bool unrelatedFieldsSurvive(const std::wstring& path) {
    std::ifstream file(std::filesystem::path{path}, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    return check(preferences::mode(path) == residency::Mode::Smart &&
        preferences::enabled(path, preferences::Setting::Font) &&
        bytes.find("\"other\"") != std::string::npos && bytes.find("\"keep-me\"") != std::string::npos,
        "shortcut write changed Smart residency, font preview, or unrelated preferences");
}

bool stagePreferences(const std::wstring& path, const std::wstring& fixture) {
    return writeFixture(fixture, R"({"previewShortcut":"F8"})") &&
        hasConfig(fixture, f8, true, "missing enabled field did not default to true") &&
        writeFixture(fixture, R"({"previewShortcut":"broken","previewShortcutEnabled":false})") &&
        hasConfig(fixture, space, false, "invalid chord did not fall back independently of disabled flag") &&
        writeFixture(path, R"({"residencyMode":"smart","enableFontPreview":true,"other":{"label":"keep-me"}})") &&
        hasConfig(path, space, true, "legacy settings did not default to enabled Space") &&
        check(preferences::setShortcutEnabled(path, false), "could not disable the shortcut") &&
        hasConfig(path, space, false, "disabled shortcut did not retain Space") &&
        check(preferences::setShortcut(path, ctrlSpace), "could not change the shortcut while disabled") &&
        hasConfig(path, ctrlSpace, false, "changing the shortcut unexpectedly enabled it") &&
        unrelatedFieldsSurvive(path);
}

bool verifyPreferences(const std::wstring& path) {
    return hasConfig(path, ctrlSpace, false, "fresh process did not load the changed, disabled shortcut") &&
        check(preferences::resetShortcut(path), "could not reset the shortcut") &&
        hasConfig(path, space, true, "reset did not restore enabled Space") &&
        unrelatedFieldsSurvive(path);
}
}

int wmain(int argc, wchar_t* argv[]) {
    const bool verify = argc == 3 && std::wstring_view{argv[2]} == L"--check-persisted";
    if (argc != 2 && !verify) {
        std::fputs("Usage: HotkeyTests <test-root> [--check-persisted]\n", stderr);
        return 1;
    }
    const std::filesystem::path root{argv[1]};
    const auto path = (root / L"hotkey-preferences.json").wstring();
    if (verify) {
        if (!verifyPreferences(path)) return 1;
        std::puts("Hotkey restart persistence and reset tests passed.");
    } else {
        const auto fixture = (root / L"hotkey-preference-fixture.json").wstring();
        if (!bindings() || !clipboardPaths() || !gestureSafety() || !stagePreferences(path, fixture)) return 1;
        std::puts("Hotkey parsing, validation, conflict and preference tests passed.");
    }
    return 0;
}
