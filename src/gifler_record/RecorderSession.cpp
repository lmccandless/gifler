#include "gifler_record/RecorderSession.h"

#include "gifler_capture_dxgi/DxgiCaptureProvider.h"
#include "gifler_record/DuplicateFrameCoalescer.h"
#include "gifler_record/DiskFrameSpool.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace gifler::record {
namespace {

gifler::core::BgraFrame make_synthetic_frame(int width, int height, int frameIndex) {
    gifler::core::BgraFrame frame{};
    frame.width = width;
    frame.height = height;
    frame.stride = width * 4;
    frame.pixels.resize(static_cast<std::size_t>(frame.stride) * static_cast<std::size_t>(height));

    auto* p = reinterpret_cast<unsigned char*>(frame.pixels.data());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int offset = y * frame.stride + x * 4;
            const bool movingBox = x >= frameIndex % width && x < (frameIndex % width) + 20 && y >= 10 && y < 30;
            p[offset + 0] = movingBox ? 0 : 40;    // B
            p[offset + 1] = movingBox ? 180 : 40;  // G
            p[offset + 2] = movingBox ? 255 : 40;  // R
            p[offset + 3] = 255;                   // A
        }
    }
    return frame;
}

} // namespace

RecorderSession::~RecorderSession() {
    stop();
}

void RecorderSession::prepare_start(RecorderSettings settings) {
    stop();
    recordedFps_ = settings.fps;
    capturedFrames_ = 0;
    audio_.clear();
    store_.clear();
    set_last_error({});
    timeline_.reset();
    epoch_ = clock_100ns();
    stopRequested_ = false;
    state_ = RecorderState::Recording;
    queue_ = std::make_shared<BoundedFrameQueue<gifler::core::BgraFrame>>(settings.queueCapacity);
}

void RecorderSession::start_recording_worker(std::shared_ptr<BoundedFrameQueue<gifler::core::BgraFrame>> queue,
                                            RecorderSettings settings) {
    try {
    recordingThread_ = std::thread([this, queue = std::move(queue), settings] {
      DuplicateFrameCoalescer coalescer(settings.maxRecordingBytes);
      bool memoryLimitReached = false;
      bool diskLimitReached = false;
      bool storageFailed = false;
      try {
        std::optional<DiskFrameSpool> spool;
        if (settings.useDiskStorage) {
            spool.emplace(settings.maxRecordingDiskBytes);
            coalescer.set_pixel_retainer([storage = *spool](gifler::core::BgraFrame& frame) mutable {
                frame.storedPixels = storage.append(frame.pixels);
                std::vector<std::byte>().swap(frame.pixels);
            });
        }
        while (auto frame = queue->pop()) {
            if (!coalescer.push(std::move(*frame))) {
                memoryLimitReached = true;
                request_stop();
                queue->close();
                break;
            }
        }
      } catch (const RecordingDiskLimit&) {
        diskLimitReached = true;
        request_stop();
        queue->close();
      } catch (...) {
        storageFailed = true;
        request_stop();
        queue->close();
      }

      coalescer.finish_into(store_.frames());
      try {
          if (storageFailed) {
              set_last_error(store_.frame_count() == 0 ? L"Recording storage failed before any frames could be retained."
                                                       : L"Recording storage failed. Previously captured frames remain available to save.");
          } else if (diskLimitReached && state_.load() != RecorderState::Failed) {
              set_last_error(L"Recording temporary disk storage is full. Captured frames remain available to save.");
          } else if (memoryLimitReached && state_.load() != RecorderState::Failed) {
              set_last_error(store_.frame_count() == 0 ? L"Capture region exceeds the recording memory limit. Use a smaller region."
                                                       : L"Recording reached its memory limit. Captured frames remain available to save.");
          }
      } catch (...) {
          // A failed diagnostic allocation must not destroy the retained recording.
      }
      if (storageFailed) state_ = RecorderState::Failed;
      else {
          auto state = state_.load();
          const auto completed = diskLimitReached ? RecorderState::DiskLimitReached :
                                 memoryLimitReached ? RecorderState::MemoryLimitReached : RecorderState::Completed;
          while (state != RecorderState::Failed && !state_.compare_exchange_weak(state, completed)) {}
      }
    });
    } catch (...) {
        request_stop();
        queue_->close();
        if (captureThread_.joinable()) captureThread_.join();
        state_ = RecorderState::Failed;
        set_last_error(L"Could not start recording storage worker.");
    }
}

void RecorderSession::start_synthetic(RecorderSettings settings, int width, int height) {
    prepare_start(settings);

    captureThread_ = std::thread([this, settings, width, height, queue = queue_] {
      try {
        int index = 0;
        capture_frames(*queue, settings.fps, [&](auto& frame, auto&) {
            frame = make_synthetic_frame(width, height, index++);
            return true;
        });
      } catch (...) {
        try { set_last_error(L"Recording stopped because capture resources could not be allocated."); } catch (...) {}
        state_ = RecorderState::Failed;
      }
        queue->close();
    });

    start_recording_worker(queue_, settings);
}

void RecorderSession::start_dxgi(RecorderSettings settings, gifler::core::PixelRect captureRect) {
    start_dxgi(settings, [captureRect] { return captureRect; });
}

void RecorderSession::start_dxgi(RecorderSettings settings, std::function<gifler::core::PixelRect()> captureRectProvider) {
    prepare_start(settings);

    captureThread_ = std::thread([this, settings, captureRectProvider = std::move(captureRectProvider), queue = queue_] {
      try {
        gifler::capture_dxgi::DxgiCaptureProvider capture;
        if (settings.captureAudio) audio_.start(epoch_, settings.audioCalibrationDevice, settings.audioLevelGain, &timeline_);
        capture_frames(*queue, settings.fps, [&](auto& frame, auto& error) {
            const auto captureRect = captureRectProvider();
            if (captureRect.empty()) {
                error = L"Capture rectangle is empty.";
                return true; // Retry when the viewfinder has a valid rectangle.
            }
            return capture.capture_composed_frame(captureRect, frame, &error, settings.captureCursor);
        });
      } catch (...) {
        try { set_last_error(L"Recording stopped because capture resources could not be allocated."); } catch (...) {}
        state_ = RecorderState::Failed;
      }
        request_stop();
        audio_.stop();
        queue->close();
    });

    start_recording_worker(queue_, settings);
}

void RecorderSession::capture_frames(BoundedFrameQueue<gifler::core::BgraFrame>& queue, int fps,
    const std::function<bool(gifler::core::BgraFrame&, std::wstring&)>& capture) {
    using Clock = std::chrono::steady_clock;
    const auto frameDelay = std::chrono::nanoseconds(1'000'000'000LL / (fps > 0 ? fps : 10));
    auto deadline = Clock::now();
    int consecutiveFailures = 0;
    gifler::core::BgraFrame pending;
    std::unique_lock lock(captureMutex_);
    while (!stopRequested_) {
        captureChanged_.wait(lock, [&] { return stopRequested_ || state_ != RecorderState::Paused; });
        if (stopRequested_) break;
        const auto before = timeline_.position(clock_100ns() - epoch_);
        lock.unlock();
        gifler::core::BgraFrame frame;
        std::wstring error;
        const bool captured = capture(frame, error);
        lock.lock();
        const auto after = timeline_.position(clock_100ns() - epoch_);
        if (!after.active || before.segment != after.segment) {
            deadline = Clock::now();
            continue;
        }
        if (captured && !frame.empty()) {
            ++capturedFrames_;
            frame.timestampTicks = pending.empty() ? 0 : after.ticks;
            if (!pending.empty()) {
                pending.durationTicks = std::max<std::int64_t>(1, after.ticks - pending.timestampTicks);
                lock.unlock();
                const bool accepted = queue.push(std::move(pending));
                lock.lock();
                if (!accepted) return;
            }
            pending = std::move(frame);
            consecutiveFailures = 0;
        } else {
            set_last_error(std::move(error));
            if (!captured && ++consecutiveFailures >= 3) {
                timeline_.stop(clock_100ns() - epoch_);
                state_ = RecorderState::Failed;
                break;
            }
        }
        deadline = std::max(deadline + frameDelay, Clock::now());
        captureChanged_.wait_until(lock, deadline, [&] {
            return stopRequested_ || state_ == RecorderState::Paused ||
                   timeline_.position(clock_100ns() - epoch_).segment != before.segment;
        });
    }
    const auto end = timeline_.position(clock_100ns() - epoch_).ticks;
    lock.unlock();
    if (!pending.empty()) {
        pending.durationTicks = std::max<std::int64_t>(1, end - pending.timestampTicks);
        queue.push(std::move(pending));
    }
}

bool RecorderSession::pause() {
    std::lock_guard lock(captureMutex_);
    if (stopRequested_ || state_ != RecorderState::Recording) return false;
    timeline_.pause(clock_100ns() - epoch_);
    state_ = RecorderState::Paused;
    captureChanged_.notify_one();
    return true;
}

bool RecorderSession::resume() {
    std::lock_guard lock(captureMutex_);
    if (stopRequested_ || state_ != RecorderState::Paused) return false;
    timeline_.resume(clock_100ns() - epoch_);
    state_ = RecorderState::Recording;
    captureChanged_.notify_one();
    return true;
}

void RecorderSession::request_stop() {
    std::lock_guard lock(captureMutex_);
    if (stopRequested_) return;
    timeline_.stop(clock_100ns() - epoch_);
    stopRequested_ = true;
    captureChanged_.notify_one();
}

void RecorderSession::stop() {
    request_stop();
    auto state = state_.load();
    if (state == RecorderState::Recording || state == RecorderState::Paused) {
        state_.compare_exchange_strong(state, RecorderState::Stopping);
    }
    if (captureThread_.joinable()) {
        captureThread_.join();
    }
    audio_.stop();
    if (queue_) queue_->close();
    if (recordingThread_.joinable()) {
        recordingThread_.join();
    }
    if (state_.load() == RecorderState::Stopping) {
        state_ = RecorderState::Completed;
    }
    queue_.reset();
}

std::wstring RecorderSession::last_error() const {
    std::lock_guard lock(errorMutex_);
    return lastError_;
}

void RecorderSession::load_recording(InMemoryFrameStore frames, gifler::core::AudioRecording audio, int fps) {
    stop();
    store_ = std::move(frames);
    audio_.load_recording(std::move(audio));
    recordedFps_ = fps;
    capturedFrames_ = store_.frame_count();
    set_last_error({});
    state_ = RecorderState::Completed;
}

void RecorderSession::set_audio_calibration(const std::wstring& deviceId, double gain) {
    const auto state = state_.load();
    if (state == RecorderState::Recording || state == RecorderState::Paused || state == RecorderState::Stopping) return;
    stop();
    audio_.set_level_calibration(deviceId, gain);
}

void RecorderSession::set_last_error(std::wstring error) {
    std::lock_guard lock(errorMutex_);
    lastError_ = std::move(error);
}

} // namespace gifler::record
