#pragma once

#include "gifler_core/Audio.h"
#include "gifler_core/AudioLevels.h"
#include "gifler_core/Frame.h"

#include <algorithm>
#include <cstring>
#include <span>

namespace gifler::core {

class PlaybackTimeline {
public:
    PlaybackTimeline() = default;
    PlaybackTimeline(const std::vector<BgraFrame>& frames, int fps) {
        const auto fallback = 10'000'000LL / std::max(1, fps);
        std::int64_t elapsed = 0;
        for (const auto& frame : frames) {
            elapsed += frame.durationTicks > 0 ? frame.durationTicks : fallback;
            boundaries_.push_back(elapsed);
        }
    }
    [[nodiscard]] std::int64_t duration_ticks() const noexcept {
        return boundaries_.empty() ? 0 : boundaries_.back();
    }
    [[nodiscard]] std::size_t frame_at(std::int64_t ticks) const noexcept {
        if (boundaries_.empty()) return 0;
        ticks = std::max<std::int64_t>(0, ticks) % duration_ticks();
        return static_cast<std::size_t>(std::upper_bound(boundaries_.begin(), boundaries_.end(), ticks) - boundaries_.begin());
    }
    [[nodiscard]] std::int64_t frame_start(std::size_t index) const noexcept {
        return index == 0 || index > boundaries_.size() ? 0 : boundaries_[index - 1];
    }
private:
    std::vector<std::int64_t> boundaries_;
};

class AudioSampleTimeline {
public:
    AudioSampleTimeline(const std::vector<BgraFrame>& frames, std::uint32_t sampleRate) {
        std::int64_t ticks = 0;
        std::int64_t previousBoundary = 0;
        for (const auto& frame : frames) {
            ticks += std::max<std::int64_t>(0, frame.durationTicks);
            const auto boundary = ticks * sampleRate / 10'000'000;
            if (boundary > previousBoundary) {
                segments_.push_back({previousBoundary, boundary, frame.timestampTicks * sampleRate / 10'000'000});
            }
            previousBoundary = boundary;
        }
        sampleCount_ = previousBoundary;
    }
    [[nodiscard]] std::int64_t sample_count() const noexcept { return sampleCount_; }

    void read(const AudioRecording& audio, std::int64_t position, std::span<std::byte> destination, bool loop) const {
        std::fill(destination.begin(), destination.end(), audio_silence_byte(audio));
        if (!audio.blockAlign || !sampleCount_) return;
        std::size_t emitted = 0;
        const auto count = destination.size() / audio.blockAlign;
        position = std::max<std::int64_t>(0, position);
        while (emitted < count) {
            if (position >= sampleCount_) {
                if (!loop) break;
                position %= sampleCount_;
            }
            const auto segment = std::upper_bound(segments_.begin(), segments_.end(), position,
                [](std::int64_t sample, const Segment& item) { return sample < item.end; });
            if (segment == segments_.end()) break;
            const auto chunk = static_cast<std::size_t>(std::min<std::int64_t>(segment->end - position, count - emitted));
            const auto source = segment->source + position - segment->start;
            const auto skip = static_cast<std::size_t>(std::min<std::int64_t>(chunk, std::max<std::int64_t>(0, -source)));
            const auto sourceOffset = static_cast<std::uint64_t>(std::max<std::int64_t>(0, source)) * audio.blockAlign;
            const auto requested = (chunk - skip) * audio.blockAlign;
            if (sourceOffset < audio.samples.size()) {
                const auto available = std::min<std::size_t>(requested, audio.samples.size() - static_cast<std::size_t>(sourceOffset));
                std::memcpy(destination.data() + (emitted + skip) * audio.blockAlign,
                            audio.samples.data() + sourceOffset, available);
            }
            emitted += chunk;
            position += static_cast<std::int64_t>(chunk);
        }
        apply_audio_gain(destination, audio);
    }
private:
    struct Segment { std::int64_t start, end, source; };
    std::vector<Segment> segments_;
    std::int64_t sampleCount_ = 0;
};

} // namespace gifler::core
