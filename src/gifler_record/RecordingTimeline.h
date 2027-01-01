#pragma once

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace gifler::record {

// Wall times are relative to the recording epoch, in 100 ns ticks.
class RecordingTimeline {
public:
    struct Position {
        std::int64_t ticks;
        std::size_t segment;
        bool active;
    };

    void reset() {
        std::lock_guard lock(mutex_);
        pauses_.clear();
        pausedTicks_ = 0;
        stoppedAt_.reset();
    }

    void pause(std::int64_t wall) {
        std::lock_guard lock(mutex_);
        pauses_.push_back({wall, {}});
    }

    void resume(std::int64_t wall) {
        std::lock_guard lock(mutex_);
        auto& pause = pauses_.back();
        pause.end = wall;
        pausedTicks_ += wall - pause.start;
    }

    void stop(std::int64_t wall) {
        std::lock_guard lock(mutex_);
        if (!stoppedAt_) stoppedAt_ = wall;
    }

    Position position(std::int64_t wall) const {
        std::lock_guard lock(mutex_);
        if (stoppedAt_) wall = *stoppedAt_;
        const bool paused = !pauses_.empty() && !pauses_.back().end;
        if (paused) wall = pauses_.back().start;
        return {std::max<std::int64_t>(0, wall - pausedTicks_), pauses_.size(), !paused && !stoppedAt_};
    }

    // Trim any samples timestamped ahead of a newly observed boundary, then
    // copy only the parts of this packet that intersect active recording.
    template<class Trim, class Copy>
    void visit_audio(std::int64_t first, std::int64_t count, std::uint32_t rate,
                     std::size_t& knownPauses, Trim trim, Copy copy) const {
        std::lock_guard lock(mutex_);
        const auto sample = [rate](std::int64_t ticks) { return ticks * rate / 10'000'000; };
        auto end = first + count;
        if (stoppedAt_) end = std::min(end, sample(*stoppedAt_));
        std::int64_t cursor = std::max<std::int64_t>(first, 0);
        std::int64_t removed = 0;
        for (std::size_t i = 0; i < pauses_.size(); ++i) {
            const auto& pause = pauses_[i];
            const auto pauseStart = sample(pause.start);
            if (i == knownPauses) trim(pauseStart - removed);
            if (cursor < std::min(end, pauseStart))
                copy(cursor - first, cursor - removed, std::min(end, pauseStart) - cursor);
            if (!pause.end) {
                knownPauses = pauses_.size();
                return;
            }
            const auto pauseEnd = sample(*pause.end);
            removed += pauseEnd - pauseStart;
            cursor = std::max(cursor, pauseEnd);
        }
        knownPauses = pauses_.size();
        if (cursor < end) copy(cursor - first, cursor - removed, end - cursor);
        if (stoppedAt_) trim(sample(*stoppedAt_) - removed);
    }

private:
    struct Pause {
        std::int64_t start;
        std::optional<std::int64_t> end;
    };
    mutable std::mutex mutex_;
    std::vector<Pause> pauses_;
    std::int64_t pausedTicks_ = 0;
    std::optional<std::int64_t> stoppedAt_;
};

} // namespace gifler::record
