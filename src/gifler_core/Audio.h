#pragma once
#include <cstdint>
#include <vector>
#include <cstddef>
#include <string>

namespace gifler::core {
struct AudioRecording {
    std::vector<std::byte> waveFormat;
    std::vector<std::byte> samples;
    std::uint32_t sampleRate = 0;
    std::uint16_t blockAlign = 0;
    std::wstring deviceId;
    double levelGain = 1.0;
};
}
