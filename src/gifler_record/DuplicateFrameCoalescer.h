#pragma once

#include "gifler_core/FrameDiffer.h"
#include "gifler_core/Frame.h"

#include <memory>
#include <functional>
#include <type_traits>
#include <vector>

namespace gifler::record {

template<class Allocator = std::allocator<gifler::core::BgraFrame>>
class BasicDuplicateFrameCoalescer {
public:
    using FrameVector = std::vector<gifler::core::BgraFrame, Allocator>;

    explicit BasicDuplicateFrameCoalescer(std::size_t maxBytes, Allocator allocator = {})
        : frames_(allocator), maxBytes_(maxBytes) {}

    void set_pixel_retainer(std::function<void(gifler::core::BgraFrame&)> retainer) {
        retainPixels_ = std::move(retainer);
    }

    [[nodiscard]] bool push(gifler::core::BgraFrame frame) {
        frame.changedBounds = gifler::core::PixelRect{0, 0, frame.width, frame.height};
        if (!frames_.empty()) {
            auto& previous = frames_.back();
            if (previous.width == frame.width && previous.height == frame.height && previous.stride == frame.stride) {
                const auto diff = gifler::core::diff_bgra_frames(previous, frame);
                if (diff.identical) {
                    previous.durationTicks += frame.durationTicks;
                    return true;
                }
                frame.changedBounds = diff.changedBounds;
            }
        }

        if (retainPixels_) retainPixels_(frame);
        const auto retained = retained_bytes();
        if (retained > maxBytes_) return false;
        const auto available = maxBytes_ - retained;
        const auto pixelBytes = frame.pixels.capacity() + (frame.storedPixels ? frame.storedPixels->resident_bytes() : 0);
        const auto cursorBytes = frame.cursor ? frame.cursor->bgraPixels.capacity() : 0;
        if (pixelBytes > available || cursorBytes > available - pixelBytes) {
            return false;
        }
        const auto frameBytes = pixelBytes + cursorBytes;
        if (frames_.size() == frames_.capacity()) {
            const auto maxCapacity = (maxBytes_ - bufferBytes_ - frameBytes) / sizeof(gifler::core::BgraFrame);
            if (maxCapacity <= frames_.size()) {
                return false;
            }
            const auto capacity = frames_.capacity();
            const auto nextCapacity = capacity == 0 ? 1 : (capacity <= maxCapacity / 2 ? capacity * 2 : maxCapacity);
            frames_.reserve(nextCapacity);
        }

        // Commit only after allocation succeeds; accepted frames remain recoverable on failure.
        frames_.push_back(std::move(frame));
        bufferBytes_ += frameBytes;
        return true;
    }

    [[nodiscard]] std::size_t retained_bytes() const noexcept {
        return bufferBytes_ + frames_.capacity() * sizeof(gifler::core::BgraFrame);
    }

    void finish_into(FrameVector& destination) noexcept {
        // Even MSVC's Debug vector move constructor allocates; swapping existing vectors does not.
        frames_.swap(destination);
        frames_.clear();
        bufferBytes_ = 0;
    }

private:
    static_assert(std::is_nothrow_move_constructible_v<gifler::core::BgraFrame>);
    FrameVector frames_;
    std::size_t maxBytes_;
    std::size_t bufferBytes_ = 0;
    std::function<void(gifler::core::BgraFrame&)> retainPixels_;
};

using DuplicateFrameCoalescer = BasicDuplicateFrameCoalescer<>;

} // namespace gifler::record
