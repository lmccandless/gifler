#include "gifler_app/FpsDialog.h"
#include "gifler_win32/Dpi.h"
#include <CommCtrl.h>
#include <string>

namespace gifler::app {
namespace {
constexpr int InputId = 1701;
constexpr int ErrorId = 1702;
struct DialogState { int value; int minimum; int maximum; const wchar_t* label; HFONT font = nullptr; };

INT_PTR CALLBACK dialog_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<DialogState*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (message == WM_INITDIALOG) {
        state = reinterpret_cast<DialogState*>(lp);
        SetWindowLongPtrW(hwnd, DWLP_USER, lp);
        const unsigned dpi = win32::dpi_for_window_or_default(hwnd);
        const auto px = [dpi](int value) { return win32::scale_for_dpi(value, dpi); };
        state->font = CreateFontW(-px(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        RECT size{0, 0, px(300), px(162)};
        AdjustWindowRectExForDpi(&size, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE,
                                 static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE)), dpi);
        RECT owner{};
        GetWindowRect(GetParent(hwnd), &owner);
        SetWindowPos(hwnd, nullptr, owner.left + ((owner.right - owner.left) - (size.right - size.left)) / 2,
                     owner.top + ((owner.bottom - owner.top) - (size.bottom - size.top)) / 2,
                     size.right - size.left, size.bottom - size.top, SWP_NOZORDER);
        const auto child = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id, int x, int y, int w, int h) {
            HWND control = CreateWindowExW(cls == std::wstring(L"EDIT") ? WS_EX_CLIENTEDGE : 0,
                cls, text, WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(state->font), TRUE);
            return control;
        };
        child(L"STATIC", state->label, 0, -1, 18, 16, 264, 22);
        HWND input = child(L"EDIT", std::to_wstring(state->value).c_str(), WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL, InputId, 18, 44, 264, 28);
        SendMessageW(input, EM_SETLIMITTEXT, 3, 0);
        HWND spin = child(UPDOWN_CLASSW, L"", UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_SETBUDDYINT, 1703, 0, 0, 0, 0);
        SendMessageW(spin, UDM_SETBUDDY, reinterpret_cast<WPARAM>(input), 0);
        SendMessageW(spin, UDM_SETRANGE32, state->minimum, state->maximum);
        SendMessageW(spin, UDM_SETPOS32, 0, state->value);
        child(L"STATIC", L"", 0, ErrorId, 18, 80, 264, 22);
        child(L"BUTTON", L"Cancel", WS_TABSTOP | BS_PUSHBUTTON, IDCANCEL, 110, 116, 80, 28);
        child(L"BUTTON", L"Apply", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, 200, 116, 82, 28);
        SendMessageW(hwnd, DM_SETDEFID, IDOK, 0);
        SetFocus(input);
        SendMessageW(input, EM_SETSEL, 0, -1);
        return FALSE;
    }
    if (message == WM_COMMAND && LOWORD(wp) == IDOK) {
        wchar_t text[16]{};
        const int length = GetDlgItemTextW(hwnd, InputId, text, 16);
        bool valid = length > 0 && length <= 3;
        int value = 0;
        for (int i = 0; i < length && valid; ++i) {
            valid = text[i] >= L'0' && text[i] <= L'9';
            if (valid) value = value * 10 + (text[i] - L'0');
        }
        if (!valid || value < state->minimum || value > state->maximum) {
            SetDlgItemTextW(hwnd, ErrorId, L"Enter a whole number in range.");
            SetFocus(GetDlgItem(hwnd, InputId));
        } else {
            state->value = value;
            EndDialog(hwnd, IDOK);
        }
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        EndDialog(hwnd, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}
}

static std::optional<int> prompt_number(HWND owner, const wchar_t* title, DialogState state) {
    struct Template {
        DLGTEMPLATE dialog{};
        WORD menu = 0;
        WORD windowClass = 0;
        wchar_t title[32]{};
    } layout;
    layout.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME;
    layout.dialog.cx = 200;
    layout.dialog.cy = 110;
    wcscpy_s(layout.title, title);
    const auto result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &layout.dialog, owner, dialog_proc,
                                               reinterpret_cast<LPARAM>(&state));
    if (state.font) DeleteObject(state.font);
    return result == IDOK ? std::make_optional(state.value) : std::nullopt;
}

std::optional<int> prompt_custom_fps(HWND owner, int current) {
    return prompt_number(owner, L"Custom frame rate", {current, 1, 240, L"Frames per second (1-240)"});
}

std::optional<int> prompt_output_percent(HWND owner, int current) {
    return prompt_number(owner, L"Output size", {current, 10, 200, L"Scale in percent (10-200)"});
}
}
