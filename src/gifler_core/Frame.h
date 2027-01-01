#pragma once

#include "gifler_core/Geometry.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace gifler::core {

enum class PixelFormat {
    Bgra32
};

struct CursorShape {
    bool visible = false;
    PixelPoint position{};
    PixelPoint hotSpot{};
    PixelSize size{};
    std::vector<std::byte> bgraPixels{};
};

class FramePixelSource {
public:
    virtual ~FramePixelSource() = default;
    [[nodiscard]] virtual std::size_t byte_size() const noexcept = 0;
    [[nodiscard]] virtual std::size_t resident_bytes() const noexcept = 0;
    virtual void read(std::vector<std::byte>& destination) const = 0;
};

struct BgraFrame {
    int width = 0;
    int height = 0;
    int stride = 0;
    std::int64_t timestampTicks = 0;
    std::int64_t durationTicks = 0;
    std::vector<std::byte> pixels{};
    std::shared_ptr<const FramePixelSource> storedPixels{};
    std::optional<PixelRect> changedBounds{};
    std::optional<CursorShape> cursor{};

    [[nodiscard]] std::size_t pixel_byte_size() const noexcept {
        return storedPixels ? storedPixels->byte_size() : pixels.size();
    }
    [[nodiscard]] bool empty() const noexcept { return width <= 0 || height <= 0 || stride <= 0 || pixel_byte_size() == 0; }
    [[nodiscard]] std::size_t expectedByteSize() const noexcept {
        if (width <= 0 || height <= 0 || stride <= 0) {
            return 0;
        }
        return static_cast<std::size_t>(stride) * static_cast<std::size_t>(height);
    }
};

// Disk-backed frames are decoded one at a time; in-memory frames remain zero-copy.
class FramePixelView {
public:
    explicit FramePixelView(const BgraFrame& frame) {
        if (frame.storedPixels) {
            frame.storedPixels->read(decoded_);
            bytes_ = decoded_;
        } else {
            bytes_ = frame.pixels;
        }
        if (bytes_.size() < frame.expectedByteSize()) {
            throw std::runtime_error("Incomplete recording frame");
        }
    }
    FramePixelView(const FramePixelView&) = delete;
    FramePixelView& operator=(const FramePixelView&) = delete;
    [[nodiscard]] const std::byte* data() const noexcept { return bytes_.data(); }
    [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
private:
    std::vector<std::byte> decoded_;
    std::span<const std::byte> bytes_;
};

inline void force_opaque_alpha(BgraFrame& frame) noexcept {
    for (std::size_t offset = 3; offset < frame.pixels.size(); offset += 4) {
        frame.pixels[offset] = std::byte{255};
    }
}

} // namespace gifler::core
