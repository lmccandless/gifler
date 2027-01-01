#pragma once
#include "gifler_core/Audio.h"
#include <atomic>
#include <thread>
#include <string>
#include <utility>

namespace gifler::record {
class RecordingTimeline;
class LoopbackAudio {
public:
    ~LoopbackAudio() { stop(); }
    void start(std::int64_t epoch100ns, std::wstring calibratedDevice = {}, double levelGain = 1,
               const RecordingTimeline* recordingTimeline = nullptr);
    void stop();
    void set_level_calibration(const std::wstring& deviceId, double gain);
    void load_recording(gifler::core::AudioRecording recording) {
        stop();
        recording_ = std::move(recording);
        error_.clear();
    }
    void clear() { load_recording({}); }
    const gifler::core::AudioRecording& recording() const { return recording_; }
    const std::wstring& error() const { return error_; } // Read only after stop.
private:
    std::thread worker_;
    std::atomic_bool stopping_ = false;
    gifler::core::AudioRecording recording_;
    std::wstring error_;
};
std::int64_t clock_100ns();
}
