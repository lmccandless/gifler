#include "gifler_win32/PlaybackVolumePopup.h"

#include <CommCtrl.h>
#include <algorithm>
#include <string>

namespace gifler::win32 {
namespace {
constexpr wchar_t ClassName[] = L"GiflerPlaybackVolume";
LRESULT CALLBACK slider_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (message == WM_KEYDOWN && wp == VK_ESCAPE) {
        ShowWindow(GetParent(hwnd), SW_HIDE);
        return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(hwnd, slider_proc, 1);
    return DefSubclassProc(hwnd, message, wp, lp);
}
}

void PlaybackVolumePopup::show(HWND owner, const RECT& anchor, int volume, std::function<void(int, bool)> changed) {
    changed_ = std::move(changed);
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner, GWLP_HINSTANCE));
    if (!hwnd_) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = window_proc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        wc.lpszClassName = ClassName;
        RegisterClassExW(&wc);
        hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, ClassName, L"Playback volume",
            WS_POPUP | WS_BORDER, 0, 0, 1, 1, owner, nullptr, instance, this);
        if (!hwnd_) return;
        slider_ = CreateWindowExW(0, TRACKBAR_CLASSW, L"Playback volume",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS,
            0, 0, 1, 1, hwnd_, reinterpret_cast<HMENU>(1), instance, nullptr);
        label_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTER,
            0, 0, 1, 1, hwnd_, reinterpret_cast<HMENU>(2), instance, nullptr);
        SetWindowSubclass(slider_, slider_proc, 1, 0);
        SendMessageW(slider_, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
        SendMessageW(slider_, TBM_SETPAGESIZE, 0, 10);
    }
    const auto dpi = GetDpiForWindow(owner);
    const auto scale = [dpi](int value) { return MulDiv(value, static_cast<int>(dpi), 96); };
    const int width = scale(200), height = scale(46);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitor);
    const int x = std::clamp(anchor.left, monitor.rcWork.left, std::max(monitor.rcWork.left, monitor.rcWork.right - width));
    const int y = anchor.bottom + height > monitor.rcWork.bottom ? anchor.top - height : anchor.bottom;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE);
    MoveWindow(slider_, scale(8), scale(8), scale(142), scale(30), TRUE);
    MoveWindow(label_, scale(153), scale(14), scale(41), scale(22), TRUE);
    SendMessageW(slider_, TBM_SETPOS, TRUE, std::clamp(volume, 0, 100));
    update_label();
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    SetFocus(slider_);
}

void PlaybackVolumePopup::update_label() {
    const auto volume = static_cast<int>(SendMessageW(slider_, TBM_GETPOS, 0, 0));
    const auto text = std::to_wstring(volume) + L"%";
    SetWindowTextW(label_, text.c_str());
}
void PlaybackVolumePopup::close() {
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = slider_ = label_ = nullptr;
    changed_ = {};
}

LRESULT CALLBACK PlaybackVolumePopup::window_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<PlaybackVolumePopup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<PlaybackVolumePopup*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(hwnd, message, wp, lp);
    if (message == WM_HSCROLL && reinterpret_cast<HWND>(lp) == self->slider_) {
        self->update_label();
        if (self->changed_) self->changed_(static_cast<int>(SendMessageW(self->slider_, TBM_GETPOS, 0, 0)),
                                         LOWORD(wp) != TB_THUMBTRACK);
        return 0;
    }
    if (message == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) {
        if (self->changed_ && self->slider_)
            self->changed_(static_cast<int>(SendMessageW(self->slider_, TBM_GETPOS, 0, 0)), true);
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    if (message == WM_CLOSE) { ShowWindow(hwnd, SW_HIDE); return 0; }
    if (message == WM_NCDESTROY) {
        self->hwnd_ = self->slider_ = self->label_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

} // namespace gifler::win32
