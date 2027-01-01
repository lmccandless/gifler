#pragma once

#include "gifler_core/Frame.h"
#include "gifler_core/Geometry.h"
#include "gifler_record/BoundedFrameQueue.h"
#include "gifler_record/InMemoryFrameStore.h"
#include "gifler_record/LoopbackAudio.h"
#include "gifler_record/RecordingTimeline.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace gifler::record {

enum class RecorderState {
    Idle,
    Recording,
    Paused,
    Stopping,
    Completed,
    MemoryLimitReached,
    DiskLimitReached,
    Failed
};

struct RecorderSettings {
    int fps = 10;
    std::size_t queueCapacity = 8;
    std::size_t maxRecordingBytes = 4ull * 1024 * 1024 * 1024;
    bool useDiskStorage = true;
    std::uint64_t maxRecordingDiskBytes = 0;
    bool captureCursor = true;
    bool captureAudio = false;
    std::wstring audioCalibrationDevice;
    double audioLevelGain = 1;
};

class RecorderSession {
public:
    RecorderSession() = default;
    RecorderSession(const RecorderSession&) = delete;
    RecorderSession& operator=(const RecorderSession&) = delete;
    ~RecorderSession();

    void start_synthetic(RecorderSettings settings, int width, int height);
    void start_dxgi(RecorderSettings settings, gifler::core::PixelRect captureRect);
    void start_dxgi(RecorderSettings settings, std::function<gifler::core::PixelRect()> captureRectProvider);
    bool pause();
    bool resume();
    void stop();
    void load_recording(InMemoryFrameStore frames, gifler::core::AudioRecording audio, int fps);
    void set_audio_calibration(const std::wstring& deviceId, double gain);

    [[nodiscard]] RecorderState state() const noexcept { return state_.load(); }
    [[nodiscard]] const InMemoryFrameStore& frame_store() const noexcept { return store_; }
    [[nodiscard]] std::wstring last_error() const;
    const gifler::core::AudioRecording& audio() const { return audio_.recording(); }
    const std::wstring& audio_error() const { return audio_.error(); }
    int recorded_fps() const { return recordedFps_; }
    std::size_t captured_frames() const { return capturedFrames_; }

private:
    void prepare_start(RecorderSettings settings);
    void start_recording_worker(std::shared_ptr<BoundedFrameQueue<gifler::core::BgraFrame>> queue, RecorderSettings settings);
    void capture_frames(BoundedFrameQueue<gifler::core::BgraFrame>& queue, int fps,
        const std::function<bool(gifler::core::BgraFrame&, std::wstring&)>& capture);
    void request_stop();
    void set_last_error(std::wstring error);

    std::atomic<RecorderState> state_ = RecorderState::Idle;
    std::atomic<bool> stopRequested_ = false;
    std::mutex captureMutex_;
    std::condition_variable captureChanged_;
    std::int64_t epoch_ = 0;
    RecordingTimeline timeline_;
    std::shared_ptr<BoundedFrameQueue<gifler::core::BgraFrame>> queue_{};
    std::thread captureThread_{};
    std::thread recordingThread_{};
    InMemoryFrameStore store_{};
    mutable std::mutex errorMutex_{};
    std::wstring lastError_{};
    LoopbackAudio audio_;
    int recordedFps_ = 10;
    std::atomic<std::size_t> capturedFrames_ = 0;
};

} // namespace gifler::record
