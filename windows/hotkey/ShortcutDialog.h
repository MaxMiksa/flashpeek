#pragma once

#include <windows.h>
#include <string>
#include <vector>
#include "Preferences.h"

namespace hotkey {
// Use the standard Windows dialog manager for keyboard navigation, focus,
// editing and accessible control names; no custom shortcut-capture mode.
class ShortcutDialog {
    enum : WORD { Chord = 101, Feedback = 102 };
    const bool chinese;
    const std::wstring& path;
    bool (*const occupied)(Shortcut);
    const wchar_t* label(const wchar_t* zh, const wchar_t* en) const { return chinese ? zh : en; }

    std::vector<WORD> layout() const {
        std::vector<WORD> words;
        const auto word = [&](WORD value) { words.push_back(value); };
        const auto dword = [&](DWORD value) { word(LOWORD(value)); word(HIWORD(value)); };
        const auto text = [&](const wchar_t* value) {
            while (*value) word(*value++);
            word(0);
        };
        const auto control = [&](DWORD style, WORD x, WORD y, WORD w, WORD h, WORD id,
            WORD type, const wchar_t* title) {
            if (words.size() % 2) word(0); // Each DLGITEMTEMPLATE starts on a DWORD boundary.
            dword(WS_CHILD | WS_VISIBLE | style); dword(0);
            word(x); word(y); word(w); word(h); word(id);
            word(0xffff); word(type); text(title); word(0);
        };
        dword(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER | DS_SETFONT);
        dword(0); word(6);
        word(0); word(0); word(268); word(118);
        word(0); word(0); text(label(L"预览快捷键", L"Preview shortcut"));
        word(9); text(L"Segoe UI");
        control(SS_LEFT, 10, 9, 248, 11, 0xffff, 0x82, label(L"快捷键(&K)", L"Short&cut"));
        control(WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, 10, 23, 248, 14, Chord, 0x81, L"");
        control(SS_LEFT, 10, 42, 248, 26, 0xffff, 0x82, label(
            L"使用 Space 或 F7–F9，可搭配 Ctrl、Alt 或 Ctrl+Shift。\n仅在桌面或文件列表中替换该按键的原有操作。",
            L"Use Space or F7–F9, with optional Ctrl, Alt or Ctrl+Shift.\nOverrides the key only on the desktop and in file lists."));
        control(SS_LEFT, 10, 70, 248, 22, Feedback, 0x82, L"");
        control(WS_TABSTOP | BS_DEFPUSHBUTTON, 150, 94, 52, 14, IDOK, 0x80, label(L"保存", L"Save"));
        control(WS_TABSTOP | BS_PUSHBUTTON, 206, 94, 52, 14, IDCANCEL, 0x80, label(L"取消", L"Cancel"));
        return words;
    }

    void save() const {
        wchar_t text[49]{};
        GetDlgItemTextW(window, Chord, text, ARRAYSIZE(text));
        std::string ascii;
        for (auto p = text; *p; ++p) ascii += *p <= 0x7f ? static_cast<char>(*p) : '?';
        Shortcut chord{};
        auto error = parseShortcut(ascii, chord);
        if (error == ShortcutError::None) error = validateShortcut(chord, occupied);
        const wchar_t* feedback = nullptr;
        switch (error) {
        case ShortcutError::Invalid:
            feedback = label(L"请输入类似 Ctrl+Space 或 F8 的快捷键。", L"Enter a shortcut such as Ctrl+Space or F8.");
            break;
        case ShortcutError::Reserved:
            feedback = label(L"此组合有冲突风险，请使用上面列出的按键。", L"This combination may conflict. Use the keys listed above.");
            break;
        case ShortcutError::InUse:
            feedback = label(L"该快捷键已被占用，请换一个。", L"This shortcut is already in use. Choose another.");
            break;
        case ShortcutError::None:
            if (preferences::setShortcut(path, chord)) { EndDialog(window, IDOK); return; }
            feedback = label(L"无法保存快捷键，请重试。", L"Could not save the shortcut. Try again.");
            break;
        }
        SetDlgItemTextW(window, Feedback, feedback);
        SetFocus(GetDlgItem(window, Chord));
        SendDlgItemMessageW(window, Chord, EM_SETSEL, 0, -1);
    }

    static INT_PTR CALLBACK procedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) try {
        if (message == WM_INITDIALOG) {
            const auto self = reinterpret_cast<ShortcutDialog*>(lParam);
            SetWindowLongPtrW(hwnd, DWLP_USER, lParam);
            self->window = hwnd;
            const auto key = formatShortcut(preferences::shortcut(self->path).shortcut);
            SetDlgItemTextW(hwnd, Chord, std::wstring(key.begin(), key.end()).c_str());
            SendDlgItemMessageW(hwnd, Chord, EM_SETLIMITTEXT, 48, 0);
            SetFocus(GetDlgItem(hwnd, Chord));
            SendDlgItemMessageW(hwnd, Chord, EM_SETSEL, 0, -1);
            return FALSE; // Focus was assigned explicitly.
        }
        const auto self = reinterpret_cast<ShortcutDialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
        if (self && message == WM_COMMAND) {
            if (LOWORD(wParam) == IDOK) { self->save(); return TRUE; }
            if (LOWORD(wParam) == IDCANCEL) { EndDialog(hwnd, IDCANCEL); return TRUE; }
            if (LOWORD(wParam) == Chord && HIWORD(wParam) == EN_CHANGE) SetDlgItemTextW(hwnd, Feedback, L"");
        }
        return FALSE;
    } catch (...) {
        EndDialog(hwnd, -1);
        return TRUE;
    }

public:
    HWND window{};
    ShortcutDialog(bool isChinese, const std::wstring& preferencesPath, bool (*isOccupied)(Shortcut)) :
        chinese(isChinese), path(preferencesPath), occupied(isOccupied) {}

    INT_PTR open(HWND owner) try {
        const auto words = layout();
        const auto result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr),
            reinterpret_cast<const DLGTEMPLATE*>(words.data()), owner, procedure, reinterpret_cast<LPARAM>(this));
        window = nullptr;
        return result;
    } catch (...) { return -1; }
};
}
