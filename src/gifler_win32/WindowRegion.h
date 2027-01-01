#pragma once

#include "gifler_core/Geometry.h"

#include <Windows.h>

#include <string>
#include <optional>

namespace gifler::win32 {

bool apply_viewfinder_hole_region(HWND hwnd, gifler::core::PixelRect clientHoleRect, std::wstring* error = nullptr);
bool clear_window_region(HWND hwnd, std::wstring* error = nullptr);
void flush_window_composition(HWND hwnd);
HWND window_under_point_excluding(POINT point, HWND excluded);
std::optional<gifler::core::PixelRect> visible_window_bounds(HWND window);
bool set_window_excluded_from_capture(HWND hwnd, bool excluded, std::wstring* error = nullptr);

gifler::core::PixelRect client_rect_to_screen_pixels(HWND hwnd, gifler::core::PixelRect clientRect);

} // namespace gifler::win32
