#include "gifler_record/AudioLevelCalibration.h"
#include "gifler_record/LoopbackAudio.h"
#include "gifler_core/AudioLevels.h"
#include "gifler_win32/AudioPreviewPlayer.h"

#include <Windows.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <array>
#include <chrono>
#include <cmath>
#include <thread>

namespace gifler::record {

AudioLevelCalibration calibrate_loopback_level() {
    AudioLevelCalibration result;
    try {
        const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(com) && com != RPC_E_CHANGED_MODE) throw std::runtime_error("COM unavailable");
        struct ComGuard { bool owned; ~ComGuard() { if (owned) CoUninitialize(); } } comGuard{SUCCEEDED(com)};
        gifler::core::AudioRecording reference;
        const WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 2, 44100, 352800, 8, 32, 0};
        const auto* bytes = reinterpret_cast<const std::byte*>(&format);
        reference.waveFormat.assign(bytes, bytes + sizeof(format));
        reference.sampleRate = format.nSamplesPerSec;
        reference.blockAlign = format.nBlockAlign;
        reference.samples.resize(reference.sampleRate * reference.blockAlign);
        constexpr double amplitude = 0.01;
        constexpr double tau = 6.283185307179586;
        constexpr std::array<double, 2> frequencies{997, 1733};
        for (std::size_t i = 0; i < reference.sampleRate; ++i) {
            const auto value = static_cast<float>(amplitude * (std::sin(tau * frequencies[0] * i / reference.sampleRate) +
                                                               std::sin(tau * frequencies[1] * i / reference.sampleRate)));
            std::memcpy(reference.samples.data() + i * 8, &value, 4);
            std::memcpy(reference.samples.data() + i * 8 + 4, &value, 4);
        }
        LoopbackAudio capture;
        capture.start(clock_100ns());
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        gifler::core::BgraFrame frame;
        frame.durationTicks = 10'000'000;
        const std::vector<gifler::core::BgraFrame> frames{frame};
        gifler::win32::AudioPreviewPlayer player;
        player.set_volume(100);
        if (!player.start(reference, frames, 0, true)) throw std::runtime_error("Reference unavailable");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        player.stop();
        capture.stop();
        const auto& audio = capture.recording();
        if (!capture.error().empty() || !player.error().empty()) {
            result.error = capture.error().empty() ? player.error() : capture.error();
            return result;
        }
        const auto sampleFormat = gifler::core::audio_sample_format(audio);
        if (!sampleFormat || audio.deviceId.empty() || audio.sampleRate < 8000 || !audio.blockAlign)
            throw std::runtime_error("Unsupported capture format");
        const auto channelCount = audio.blockAlign / sampleFormat->bytes;
        if (channelCount != 2) throw std::runtime_error("Stereo output is required for level calibration");
        const auto count = audio.samples.size() / audio.blockAlign;
        const auto window = audio.sampleRate / 4;
        std::vector<double> levels;
        for (std::size_t channel = 0; channel < channelCount; ++channel) {
            for (const auto frequency : frequencies) {
                std::vector<double> estimates;
                for (std::size_t start = window; start + window <= count; start += window / 2) {
                    double sine = 0, cosine = 0;
                    for (std::size_t i = 0; i < window; ++i) {
                        const auto value = gifler::core::read_audio_sample(audio.samples.data() +
                            (start + i) * audio.blockAlign + channel * sampleFormat->bytes, *sampleFormat);
                        const auto phase = tau * frequency * i / audio.sampleRate;
                        sine += value * std::sin(phase);
                        cosine += value * std::cos(phase);
                    }
                    estimates.push_back(2 * std::hypot(sine, cosine) / window);
                }
                if (estimates.size() < 3) throw std::runtime_error("Not enough calibration samples");
                std::sort(estimates.begin(), estimates.end());
                levels.push_back(estimates[estimates.size() / 2]);
            }
        }
        const auto [lowest, highest] = std::minmax_element(levels.begin(), levels.end());
        if (!std::isfinite(*lowest) || !std::isfinite(*highest) || *lowest < amplitude / 64 ||
            *highest > amplitude * 4 || 20 * std::log10(*highest / *lowest) > 3)
            throw std::runtime_error("Calibration is noisy or the device changes tone balance");
        double logarithm = 0;
        for (const auto level : levels) logarithm += std::log(amplitude / level);
        result.gain = std::exp(logarithm / levels.size());
        if (std::abs(20 * std::log10(result.gain)) < 0.5) result.gain = 1;
        using Microsoft::WRL::ComPtr;
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> endpoint;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
            FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint)))
            throw std::runtime_error("Audio device changed during calibration");
        LPWSTR id = nullptr;
        if (FAILED(endpoint->GetId(&id))) throw std::runtime_error("Audio device unavailable");
        struct IdGuard { LPWSTR id; ~IdGuard() { CoTaskMemFree(id); } } idGuard{id};
        if (audio.deviceId != id) throw std::runtime_error("Audio device changed during calibration");
        result.deviceId = audio.deviceId;
        result.success = true;
    } catch (const std::exception& error) {
        const std::string message = error.what();
        result.error = std::wstring(message.begin(), message.end()) + L". Pause other audio and retry.";
    } catch (...) {
        result.error = L"Could not calibrate audio. The previous recording level has not changed.";
    }
    return result;
}

} // namespace gifler::record
