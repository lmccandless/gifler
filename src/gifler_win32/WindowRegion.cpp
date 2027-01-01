#include "gifler_win32/WindowRegion.h"

#include "gifler_win32/Win32Util.h"
#include <dwmapi.h>

namespace gifler::win32 {

std::optional<gifler::core::PixelRect> visible_window_bounds(HWND window) {
    if (!IsWindow(window) || !IsWindowVisible(window) || IsIconic(window)) return std::nullopt;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return std::nullopt;
    RECT rect{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect))) &&
        !GetWindowRect(window, &rect)) return std::nullopt;
    if (rect.right <= rect.left || rect.bottom <= rect.top) return std::nullopt;
    return gifler::core::PixelRect{rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top};
}

HWND window_under_point_excluding(POINT point, HWND excluded) {
    struct Search { POINT point; HWND excludedRoot; HWND result = nullptr; } search{
        point, GetAncestor(excluded, GA_ROOTOWNER)};
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto& state = *reinterpret_cast<Search*>(data);
        if (GetAncestor(window, GA_ROOTOWNER) == state.excludedRoot || window == GetShellWindow()) return TRUE;
        const auto style = GetWindowLongPtrW(window, GWL_EXSTYLE);
        if (style & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) return TRUE;
        const auto bounds = visible_window_bounds(window);
        if (!bounds || !gifler::core::contains(*bounds, {state.point.x, state.point.y})) return TRUE;
        wchar_t name[64]{};
        GetClassNameW(window, name, 64);
        if (wcscmp(name, L"WorkerW") == 0 || wcscmp(name, L"Progman") == 0 ||
            wcscmp(name, L"Shell_TrayWnd") == 0 || wcscmp(name, L"Shell_SecondaryTrayWnd") == 0) return TRUE;
        state.result = window;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.result;
}

void flush_window_composition(HWND hwnd) {
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    DwmFlush();
}

bool apply_viewfinder_hole_region(HWND hwnd, gifler::core::PixelRect clientHoleRect, std::wstring* error) {
    RECT windowRect{};
    RECT clientRect{};
    if (!GetWindowRect(hwnd, &windowRect) || !GetClientRect(hwnd, &clientRect)) {
        if (error != nullptr) {
            *error = last_error_message();
        }
        return false;
    }

    POINT clientOrigin{0, 0};
    ClientToScreen(hwnd, &clientOrigin);

    const int windowWidth = windowRect.right - windowRect.left;
    const int windowHeight = windowRect.bottom - windowRect.top;
    const int clientOffsetX = clientOrigin.x - windowRect.left;
    const int clientOffsetY = clientOrigin.y - windowRect.top;

    HRGN outer = CreateRectRgn(0, 0, windowWidth, windowHeight);
    HRGN hole = CreateRectRgn(clientOffsetX + clientHoleRect.x, clientOffsetY + clientHoleRect.y,
                              clientOffsetX + clientHoleRect.right(), clientOffsetY + clientHoleRect.bottom());
    if (outer == nullptr || hole == nullptr) {
        if (outer != nullptr) {
            DeleteObject(outer);
        }
        if (hole != nullptr) {
            DeleteObject(hole);
        }
        if (error != nullptr) {
            *error = last_error_message();
        }
        return false;
    }

    CombineRgn(outer, outer, hole, RGN_DIFF);
    DeleteObject(hole);

    // On success, the system owns the region handle.
    if (!SetWindowRgn(hwnd, outer, TRUE)) {
        DeleteObject(outer);
        if (error != nullptr) {
            *error = last_error_message();
        }
        return false;
    }
    return true;
}

bool clear_window_region(HWND hwnd, std::wstring* error) {
    if (!SetWindowRgn(hwnd, nullptr, TRUE)) {
        if (error != nullptr) {
            *error = last_error_message();
        }
        return false;
    }
    return true;
}

bool set_window_excluded_from_capture(HWND hwnd, bool excluded, std::wstring* error) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) {
        if (error != nullptr) {
            *error = L"user32.dll is not loaded.";
        }
        return false;
    }

    using SetWindowDisplayAffinityFn = BOOL(WINAPI*)(HWND, DWORD);
    auto fn = reinterpret_cast<SetWindowDisplayAffinityFn>(GetProcAddress(user32, "SetWindowDisplayAffinity"));
    if (fn == nullptr) {
        if (error != nullptr) {
            *error = L"SetWindowDisplayAffinity is not available on this Windows version.";
        }
        return false;
    }

    constexpr DWORD noAffinity = 0x00000000;
    constexpr DWORD excludeFromCapture = 0x00000011;
    if (!fn(hwnd, excluded ? excludeFromCapture : noAffinity)) {
        if (error != nullptr) {
            *error = last_error_message();
        }
        return false;
    }
    return true;
}

gifler::core::PixelRect client_rect_to_screen_pixels(HWND hwnd, gifler::core::PixelRect clientRect) {
    POINT topLeft{clientRect.x, clientRect.y};
    ClientToScreen(hwnd, &topLeft);
    return {topLeft.x, topLeft.y, clientRect.width, clientRect.height};
}

} // namespace gifler::win32
