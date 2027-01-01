#include "gifler_win32/AudioPreviewPlayer.h"

#include "gifler_core/PlaybackTimeline.h"
#include "gifler_win32/Win32Util.h"

#include <Windows.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>

namespace gifler::win32 {

bool AudioPreviewPlayer::start(const gifler::core::AudioRecording& audio,
                               const std::vector<gifler::core::BgraFrame>& frames, std::int64_t startTicks, bool referenceSession) {
    stop();
    { std::lock_guard lock(errorMutex_); error_.clear(); }
    if (!audio.sampleRate || !audio.blockAlign || audio.waveFormat.size() < sizeof(WAVEFORMATEX)) return false;
    gifler::core::AudioSampleTimeline timeline(frames, audio.sampleRate);
    if (!timeline.sample_count()) return false;
    stopping_ = false;
    position_ = startTicks;
    worker_ = std::thread([this, &audio, timeline = std::move(timeline), startTicks, referenceSession] {
        const auto require = [](HRESULT result) { if (FAILED(result)) throw result; };
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) {
            std::lock_guard lock(errorMutex_);
            error_ = L"Could not initialize audio playback.";
            return;
        }
        struct ComGuard { ~ComGuard() { CoUninitialize(); } } comGuard;
        try {
            using Microsoft::WRL::ComPtr;
            ComPtr<IMMDeviceEnumerator> enumerator;
            require(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)));
            ComPtr<IMMDevice> endpoint;
            require(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint));
            ComPtr<IAudioClient> client;
            require(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void**>(client.GetAddressOf())));
            const auto* format = reinterpret_cast<const WAVEFORMATEX*>(audio.waveFormat.data());
            if (audio.waveFormat.size() < sizeof(WAVEFORMATEX) + format->cbSize ||
                format->nSamplesPerSec != audio.sampleRate || format->nBlockAlign != audio.blockAlign) {
                throw std::runtime_error("Invalid recorded audio format");
            }
            GUID sessionId{};
            if (referenceSession) require(CoCreateGuid(&sessionId));
            require(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
                (referenceSession ? AUDCLNT_STREAMFLAGS_NOPERSIST : 0),
                400'000, 0, format, referenceSession ? &sessionId : nullptr));
            if (referenceSession) {
                // A temporary reference must not inherit or change the user's preview-session volume.
                ComPtr<ISimpleAudioVolume> referenceVolume;
                require(client->GetService(IID_PPV_ARGS(&referenceVolume)));
                require(referenceVolume->SetMasterVolume(1, nullptr));
                require(referenceVolume->SetMute(FALSE, nullptr));
                ComPtr<IAudioSessionControl> control;
                ComPtr<IAudioSessionControl2> control2;
                if (SUCCEEDED(client->GetService(IID_PPV_ARGS(&control))) && SUCCEEDED(control.As(&control2)))
                    control2->SetDuckingPreference(TRUE);
            }
            ComPtr<IAudioRenderClient> render;
            require(client->GetService(IID_PPV_ARGS(&render)));
            ComPtr<IAudioStreamVolume> streamVolume;
            require(client->GetService(IID_PPV_ARGS(&streamVolume)));
            ComPtr<IAudioClock> clock;
            require(client->GetService(IID_PPV_ARGS(&clock)));
            UINT64 frequency = 0;
            require(clock->GetFrequency(&frequency));
            if (!frequency) throw std::runtime_error("Invalid audio playback clock");
            UINT32 bufferFrames = 0;
            require(client->GetBufferSize(&bufferFrames));
            UINT32 channels = 0;
            require(streamVolume->GetChannelCount(&channels));
            std::vector<float> gains(channels);
            int lastVolume = -1;
            std::int64_t emitted = std::max<std::int64_t>(0, startTicks) * audio.sampleRate / 10'000'000;
            bool started = false;
            struct StopGuard { IAudioClient* client; ~StopGuard() { client->Stop(); } } stopGuard{client.Get()};
            while (!stopping_.load()) {
                const int volume = volume_.load();
                if (volume != lastVolume) {
                    std::fill(gains.begin(), gains.end(), volume / 100.0f);
                    require(streamVolume->SetAllVolumes(channels, gains.data()));
                    lastVolume = volume;
                }
                UINT32 padding = 0;
                require(client->GetCurrentPadding(&padding));
                const auto available = bufferFrames - std::min(bufferFrames, padding);
                if (available) {
                    BYTE* destination = nullptr;
                    require(render->GetBuffer(available, &destination));
                    timeline.read(audio, emitted,
                        std::span<std::byte>(reinterpret_cast<std::byte*>(destination),
                                             static_cast<std::size_t>(available) * audio.blockAlign), true);
                    require(render->ReleaseBuffer(available, 0));
                    emitted += available;
                }
                if (!started) {
                    require(client->Start());
                    started = true;
                    ready_ = true;
                }
                UINT64 played = 0;
                require(clock->GetPosition(&played, nullptr));
                position_ = startTicks + static_cast<std::int64_t>(played / frequency * 10'000'000 +
                                                                 played % frequency * 10'000'000 / frequency);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        } catch (HRESULT result) {
            std::lock_guard lock(errorMutex_);
            error_ = L"Audio playback failed: " + hresult_message(result);
        } catch (...) {
            std::lock_guard lock(errorMutex_);
            error_ = L"Could not play recorded audio.";
        }
        ready_ = false;
    });
    return true;
}

void AudioPreviewPlayer::stop() {
    stopping_ = true;
    if (worker_.joinable()) worker_.join();
    ready_ = false;
}
void AudioPreviewPlayer::set_volume(int percent) noexcept { volume_ = std::clamp(percent, 0, 100); }
std::optional<std::int64_t> AudioPreviewPlayer::position_ticks() const noexcept {
    return ready_.load() ? std::optional<std::int64_t>(position_.load()) : std::nullopt;
}
std::wstring AudioPreviewPlayer::error() const {
    std::lock_guard lock(errorMutex_);
    return error_;
}

} // namespace gifler::win32
