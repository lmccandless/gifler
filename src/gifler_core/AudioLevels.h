#pragma once

#include "gifler_core/Audio.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>

namespace gifler::core {

struct AudioSampleFormat {
    std::size_t bytes;
    bool floating;
};

inline std::optional<AudioSampleFormat> audio_sample_format(const AudioRecording& audio) {
    if (audio.waveFormat.size() < 16) return {};
    const auto word = [&](std::size_t offset) {
        std::uint16_t value = 0;
        std::memcpy(&value, audio.waveFormat.data() + offset, sizeof(value));
        return value;
    };
    auto tag = word(0);
    if (tag == 0xfffe) {
        if (audio.waveFormat.size() < 40 || word(16) < 22) return {};
        constexpr unsigned char tail[]{0, 0, 16, 0, 128, 0, 0, 170, 0, 56, 155, 113};
        if (std::memcmp(audio.waveFormat.data() + 28, tail, sizeof(tail)) != 0 || word(26) != 0) return {};
        tag = word(24);
    }
    const auto bits = word(14);
    if (tag == 3 && (bits == 32 || bits == 64)) return AudioSampleFormat{static_cast<std::size_t>(bits / 8), true};
    if (tag == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32))
        return AudioSampleFormat{static_cast<std::size_t>(bits / 8), false};
    return {};
}

inline double read_audio_sample(const std::byte* data, AudioSampleFormat format) {
    if (format.floating) {
        if (format.bytes == 4) { float value; std::memcpy(&value, data, 4); return value; }
        double value; std::memcpy(&value, data, 8); return value;
    }
    if (format.bytes == 1) return (static_cast<int>(std::to_integer<unsigned char>(*data)) - 128) / 128.0;
    std::uint32_t raw = 0;
    std::memcpy(&raw, data, format.bytes);
    const auto shift = static_cast<unsigned>(32 - format.bytes * 8);
    const auto signedValue = std::bit_cast<std::int32_t>(raw << shift);
    return static_cast<double>(signedValue) / 2147483648.0;
}

inline void apply_audio_gain(std::span<std::byte> samples, const AudioRecording& audio) {
    if (audio.levelGain == 1) return;
    const auto format = audio_sample_format(audio);
    if (!format || !std::isfinite(audio.levelGain) || audio.levelGain < 0.25 || audio.levelGain > 64 ||
        samples.size() % format->bytes != 0) throw std::runtime_error("Invalid calibrated audio format or gain");
    for (std::size_t offset = 0; offset < samples.size(); offset += format->bytes) {
        auto value = read_audio_sample(samples.data() + offset, *format) * audio.levelGain;
        value = std::isfinite(value) ? std::clamp(value, -1.0, 1.0) : 0;
        if (format->floating) {
            if (format->bytes == 4) {
                const auto converted = static_cast<float>(value);
                std::memcpy(samples.data() + offset, &converted, 4);
            } else std::memcpy(samples.data() + offset, &value, 8);
        } else if (format->bytes == 1) {
            samples[offset] = static_cast<std::byte>(std::clamp(static_cast<int>(std::lround(value * 128 + 128)), 0, 255));
        } else {
            const auto magnitude = std::int64_t{1} << (format->bytes * 8 - 1);
            const auto converted = static_cast<std::int32_t>(std::clamp<std::int64_t>(
                std::llround(value * static_cast<double>(magnitude)), -magnitude, magnitude - 1));
            std::memcpy(samples.data() + offset, &converted, format->bytes);
        }
    }
}

inline double device_audio_gain(const std::wstring& device, const std::wstring& calibratedDevice, double gain) {
    return !device.empty() && device == calibratedDevice && std::isfinite(gain) && gain >= 0.25 && gain <= 64 ? gain : 1;
}

inline std::byte audio_silence_byte(const AudioRecording& audio) {
    const auto format = audio_sample_format(audio);
    return format && !format->floating && format->bytes == 1 ? std::byte{128} : std::byte{};
}

} // namespace gifler::core
