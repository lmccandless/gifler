#pragma once

#include "gifler_core/Audio.h"
#include "gifler_record/InMemoryFrameStore.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace gifler::record {

struct ImportedRecording {
    InMemoryFrameStore frames;
    gifler::core::AudioRecording audio;
    int fps = 30;
};

struct VideoImportRequest {
    std::filesystem::path input;
    std::filesystem::path ffmpeg;
    std::filesystem::path ffprobe;
    std::function<void(int)> progress;
    std::function<bool()> canceled;
};

[[nodiscard]] std::optional<ImportedRecording> import_video_file(const VideoImportRequest& request, std::wstring& error);

} // namespace gifler::record
