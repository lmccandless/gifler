#pragma once

#include <string>

namespace gifler::record {

struct AudioLevelCalibration {
    bool success = false;
    std::wstring deviceId;
    double gain = 1;
    std::wstring error;
};

// Emits a brief quiet reference signal; call only for an explicit calibration command.
[[nodiscard]] AudioLevelCalibration calibrate_loopback_level();

} // namespace gifler::record
