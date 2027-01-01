#pragma once

#include "gifler_core/Audio.h"
#include "gifler_core/Frame.h"

#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace gifler::win32 {

class AudioPreviewPlayer {
public:
    AudioPreviewPlayer() = default;
    AudioPreviewPlayer(const AudioPreviewPlayer&) = delete;
    AudioPreviewPlayer& operator=(const AudioPreviewPlayer&) = delete;
    ~AudioPreviewPlayer() { stop(); }
    bool start(const gifler::core::AudioRecording& audio, const std::vector<gifler::core::BgraFrame>& frames,
               std::int64_t startTicks, bool referenceSession = false);
    void stop();
    void set_volume(int percent) noexcept;
    [[nodiscard]] std::optional<std::int64_t> position_ticks() const noexcept;
    [[nodiscard]] std::wstring error() const;
private:
    std::thread worker_;
    std::atomic_bool stopping_ = false;
    std::atomic_bool ready_ = false;
    std::atomic<int> volume_ = 100;
    std::atomic<std::int64_t> position_ = 0;
    mutable std::mutex errorMutex_;
    std::wstring error_;
};

} // namespace gifler::win32
