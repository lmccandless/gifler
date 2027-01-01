#pragma once

#include "gifler_core/Frame.h"
#include "gifler_win32/Win32Util.h"

namespace gifler::win32 {

[[nodiscard]] bool draw_cursor_opaque(gifler::core::BgraFrame& frame, HCURSOR cursor,
                                     gifler::core::PixelPoint position, gifler::core::PixelSize size,
                                     std::wstring* error = nullptr);

} // namespace gifler::win32
