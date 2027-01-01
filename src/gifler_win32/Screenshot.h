#pragma once

#include "gifler_core/Frame.h"
#include "gifler_win32/Win32Util.h"

#include <functional>

namespace gifler::win32 {

// With no renderer, capture the visible desktop intersection of the screen rectangle.
// A renderer receives a DC whose coordinates match the supplied client rectangle.
gifler::core::BgraFrame screenshot_pixels(gifler::core::PixelRect rect,
                                        const std::function<bool(HDC)>& render = {});
std::filesystem::path save_screenshot_png(const gifler::core::BgraFrame& frame, std::filesystem::path directory, int percent);
bool reveal_screenshot(const std::filesystem::path& path);

} // namespace gifler::win32
