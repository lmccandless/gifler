#pragma once

#include "gifler_core/Frame.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>

namespace gifler::record {

class RecordingDiskLimit final : public std::runtime_error {
public:
    RecordingDiskLimit() : std::runtime_error("Recording temporary storage limit reached") {}
};

class DiskFrameSpool {
public:
    struct State;
    explicit DiskFrameSpool(std::uint64_t maxBytes = 0, std::filesystem::path directory = {});
    [[nodiscard]] std::shared_ptr<const gifler::core::FramePixelSource> append(std::span<const std::byte> pixels);
    [[nodiscard]] std::uint64_t written_bytes() const noexcept;
    [[nodiscard]] std::filesystem::path path() const;
private:
    std::shared_ptr<State> state_;
};

} // namespace gifler::record
