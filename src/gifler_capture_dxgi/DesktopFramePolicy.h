#pragma once

#include <cstdint>

namespace gifler::capture_dxgi {

enum class DesktopFrameAction { ReadTexture, ReuseCached, WaitForDesktop };

[[nodiscard]] constexpr DesktopFrameAction desktop_frame_action(std::int64_t lastPresentTime, bool matchingCache) {
    if (lastPresentTime != 0) return DesktopFrameAction::ReadTexture;
    return matchingCache ? DesktopFrameAction::ReuseCached : DesktopFrameAction::WaitForDesktop;
}

} // namespace gifler::capture_dxgi
