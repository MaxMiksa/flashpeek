#pragma once

#include <windows.h>
#include <string>
#include <string_view>

namespace hotkey {
enum Modifier : unsigned { Ctrl = 1, Shift = 2, Alt = 4, Win = 8 };

struct Shortcut {
    int key;
    unsigned modifiers;
    constexpr bool operator==(Shortcut other) const { return key == other.key && modifiers == other.modifiers; }
    constexpr bool operator!=(Shortcut other) const { return !(*this == other); }
};

inline constexpr Shortcut DefaultShortcut{VK_SPACE, 0};
inline constexpr int NoReplay = -1; // Custom chords are never replayed as an unmodified key.
enum class ShortcutError { None, Invalid, Reserved, InUse };

constexpr bool triggerKey(int key) { return key == VK_SPACE || (key >= VK_F7 && key <= VK_F9); }

constexpr ShortcutError shortcutPolicy(Shortcut value) {
    // Positive allowlist: no bare typing keys, navigation/editing keys, or
    // Windows/Explorer commands such as F2, F5, Alt+F4 or Shift+F10.
    if (!triggerKey(value.key)) return ShortcutError::Reserved;
    switch (value.modifiers) {
    case 0: case Ctrl: case Alt: case Ctrl | Shift:
        return ShortcutError::None;
    default:
        // Ctrl+Alt can be AltGr; Alt+Shift can switch input languages.
        return ShortcutError::Reserved;
    }
}

inline bool equalToken(std::string_view token, std::string_view name) {
    if (token.size() != name.size()) return false;
    for (size_t i = 0; i < token.size(); ++i) {
        const auto c = token[i];
        if ((c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c) != name[i]) return false;
    }
    return true;
}

inline ShortcutError parseShortcut(std::string_view input, Shortcut& result) {
    Shortcut value{};
    for (;;) {
        const auto plus = input.find('+');
        auto token = input.substr(0, plus);
        const auto first = token.find_first_not_of(" \t");
        if (first == token.npos) return ShortcutError::Invalid;
        token = token.substr(first, token.find_last_not_of(" \t") - first + 1);
        const unsigned bit = equalToken(token, "ctrl") || equalToken(token, "control") ? Ctrl :
            equalToken(token, "shift") ? Shift : equalToken(token, "alt") ? Alt :
            equalToken(token, "win") || equalToken(token, "windows") ? Win : 0;
        if (plus != input.npos) {
            if (!bit || (value.modifiers & bit)) return ShortcutError::Invalid;
            value.modifiers |= bit;
            input.remove_prefix(plus + 1);
            continue;
        }
        if (bit) return ShortcutError::Invalid;
        if (equalToken(token, "space") || equalToken(token, "spacebar")) value.key = VK_SPACE;
        else if (equalToken(token, "esc") || equalToken(token, "escape")) value.key = VK_ESCAPE;
        else if (token.size() == 2 && (token[0] == 'f' || token[0] == 'F') && token[1] >= '1' && token[1] <= '9')
            value.key = VK_F1 + token[1] - '1';
        else if (equalToken(token, "f10")) value.key = VK_F10;
        else if (equalToken(token, "f11")) value.key = VK_F11;
        else if (equalToken(token, "f12")) value.key = VK_F12;
        else if (token.size() == 1 && ((token[0] >= 'a' && token[0] <= 'z') ||
            (token[0] >= 'A' && token[0] <= 'Z') || (token[0] >= '0' && token[0] <= '9')))
            return ShortcutError::Reserved;
        else return ShortcutError::Invalid;
        const auto error = shortcutPolicy(value);
        if (error == ShortcutError::None) result = value;
        return error;
    }
}

inline std::string formatShortcut(Shortcut value) {
    if (shortcutPolicy(value) != ShortcutError::None) return {};
    std::string text;
    if (value.modifiers & Ctrl) text += "Ctrl+";
    if (value.modifiers & Alt) text += "Alt+";
    if (value.modifiers & Shift) text += "Shift+";
    if (value.key == VK_SPACE) text += "Space";
    else { text += 'F'; text += static_cast<char>('1' + value.key - VK_F1); }
    return text;
}

template<class Occupied>
ShortcutError validateShortcut(Shortcut value, Occupied occupied) {
    const auto error = shortcutPolicy(value);
    return error != ShortcutError::None ? error :
        occupied(value) ? ShortcutError::InUse : ShortcutError::None;
}
}
