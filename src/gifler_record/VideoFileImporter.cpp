#include "gifler_record/VideoFileImporter.h"

#include "gifler_record/DiskFrameSpool.h"
#include "gifler_win32/Process.h"

#include <mmreg.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <string_view>

namespace gifler::record {
namespace {

constexpr std::int64_t TicksPerSecond = 10'000'000;

struct Stream {
    int index = -1;
    std::string type;
    int width = 0;
    int height = 0;
    int rotation = 0;
    double sar = 1;
    double fps = 0;
    double nominalFps = 0;
    double duration = 0;
    bool attachedPicture = false;
};

struct MediaInfo {
    Stream video;
    int audioStream = -1;
    double duration = 0;
};

template<class T>
T parse_number(std::string_view value, T fallback = {}) {
    if (value.empty()) return fallback;
    T parsed{};
    const auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, parsed);
    return result.ec == std::errc{} && result.ptr == end ? parsed : fallback;
}

double parse_ratio(std::string_view value, char separator, double fallback = 0) {
    const auto split = value.find(separator);
    if (split == value.npos) return fallback;
    const double top = parse_number<double>(value.substr(0, split));
    const double bottom = parse_number<double>(value.substr(split + 1));
    return top > 0 && bottom > 0 && std::isfinite(top / bottom) ? top / bottom : fallback;
}

MediaInfo parse_probe(std::string_view output) {
    std::map<int, Stream> streams;
    MediaInfo media;
    while (!output.empty()) {
        const auto newline = output.find('\n');
        auto line = output.substr(0, newline);
        output.remove_prefix(newline == output.npos ? output.size() : newline + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        const auto equals = line.find('=');
        if (equals == line.npos) continue;
        auto key = line.substr(0, equals);
        auto value = line.substr(equals + 1);
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
        if (key == "format.duration") media.duration = parse_number<double>(value);
        constexpr std::string_view prefix = "streams.stream.";
        if (!key.starts_with(prefix)) continue;
        key.remove_prefix(prefix.size());
        const auto dot = key.find('.');
        if (dot == key.npos) continue;
        auto& stream = streams[parse_number(key.substr(0, dot), -1)];
        key.remove_prefix(dot + 1);
        if (key == "index") stream.index = parse_number(value, -1);
        else if (key == "codec_type") stream.type = value;
        else if (key == "width") stream.width = parse_number<int>(value);
        else if (key == "height") stream.height = parse_number<int>(value);
        else if (key == "sample_aspect_ratio") stream.sar = parse_ratio(value, ':', 1);
        else if (key == "avg_frame_rate") stream.fps = parse_ratio(value, '/');
        else if (key == "r_frame_rate") stream.nominalFps = parse_ratio(value, '/');
        else if (key == "duration") stream.duration = parse_number<double>(value);
        else if (key == "disposition.attached_pic") stream.attachedPicture = value == "1";
        else if (key.starts_with("side_data_list.") && key.ends_with(".rotation")) stream.rotation = parse_number<int>(value);
    }
    for (const auto& [position, stream] : streams) {
        if (stream.index < 0) continue;
        if (stream.type == "audio" && media.audioStream < 0) media.audioStream = stream.index;
        if (media.video.index < 0 && stream.type == "video" && !stream.attachedPicture &&
            stream.width > 0 && stream.width <= 65536 && stream.height > 0 && stream.height <= 65536) {
            media.video = stream;
        }
    }
    return media;
}

bool canceled(const VideoImportRequest& request) {
    return request.canceled && request.canceled();
}

bool succeeded(const win32::ProcessResult& result) {
    return result.launched && result.exitCode == 0;
}

std::int64_t duration_ticks(double seconds) {
    return seconds > 0 && seconds < 100'000'000 ? std::llround(seconds * TicksPerSecond) : 0;
}

std::vector<std::wstring> decode_input(const std::filesystem::path& input) {
    return {L"-v", L"error", L"-nostdin", L"-protocol_whitelist", L"file", L"-i", input.wstring()};
}

void log_process_failure(const win32::ProcessResult& result) {
    if (!result.errorMessage.empty()) OutputDebugStringW(result.errorMessage.c_str());
}

class TimestampFile {
public:
    TimestampFile() {
        wchar_t path[MAX_PATH]{};
        const auto temp = std::filesystem::temp_directory_path();
        if (!GetTempFileNameW(temp.c_str(), L"gft", 0, path)) {
            throw std::runtime_error("Could not create import timing file");
        }
        path_ = path;
    }
    ~TimestampFile() {
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }
private:
    std::filesystem::path path_;
};

bool read_timestamps(const TimestampFile& file, std::vector<gifler::core::BgraFrame>& frames,
                     int fps, std::int64_t videoDuration, const VideoImportRequest& request) {
    std::ifstream stream(file.path());
    std::int64_t previousDuration = TicksPerSecond / fps;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (canceled(request)) return false;
        std::int64_t pts = 0, numerator = 0, denominator = 0;
        char slash = 0;
        if (!(stream >> pts >> numerator >> slash >> denominator) || slash != '/' || numerator <= 0 || denominator <= 0) {
            return false;
        }
        const double seconds = static_cast<double>(pts) * numerator / denominator;
        if (std::abs(seconds) >= 100'000'000) return false;
        auto& frame = frames[i];
        frame.timestampTicks = std::llround(seconds * TicksPerSecond);
        if (i) {
            auto& previous = frames[i - 1];
            frame.timestampTicks = std::max(frame.timestampTicks, previous.timestampTicks + 1);
            previous.durationTicks = frame.timestampTicks - previous.timestampTicks;
            previousDuration = previous.durationTicks;
        }
    }
    auto& last = frames.back();
    const auto expectedEnd = frames.front().timestampTicks + videoDuration;
    last.durationTicks = videoDuration && expectedEnd > last.timestampTicks ? expectedEnd - last.timestampTicks : previousDuration;
    return true;
}

} // namespace

std::optional<ImportedRecording> import_video_file(const VideoImportRequest& request, std::wstring& error) {
    error.clear();
    std::error_code fileError;
    if (!std::filesystem::is_regular_file(request.input, fileError)) {
        error = L"Choose a local video file.";
        return {};
    }
    if (request.ffmpeg.empty() || request.ffprobe.empty()) {
        error = L"Install FFmpeg and ffprobe to import videos.";
        return {};
    }
    std::string probeOutput;
    const auto probe = win32::run_process_with_output(request.ffprobe,
        {L"-v", L"error", L"-protocol_whitelist", L"file", L"-show_entries",
         L"stream=index,codec_type,width,height,sample_aspect_ratio,r_frame_rate,avg_frame_rate,duration:stream_disposition=attached_pic:stream_side_data=rotation:format=duration",
         L"-of", L"flat", L"-i", request.input.wstring()},
        [&](std::string_view chunk) { probeOutput.append(chunk.substr(0, 256 * 1024 - probeOutput.size())); },
        request.canceled);
    if (canceled(request)) return {};
    const auto info = parse_probe(probeOutput);
    if (!succeeded(probe) || info.video.index < 0) {
        log_process_failure(probe);
        error = L"Could not find a readable video track.";
        return {};
    }

    const auto& video = info.video;
    int width = static_cast<int>(std::clamp(std::round(video.width * video.sar), 1.0, 65536.0));
    int height = video.height;
    if (video.rotation % 180 != 0) std::swap(width, height);
    const double fps = video.nominalFps > 0 && (video.fps <= 0 || std::abs(video.nominalFps - video.fps) <= video.fps * 0.05)
        ? video.nominalFps : video.fps;
    ImportedRecording clip;
    clip.fps = static_cast<int>(std::round(std::clamp(fps > 0 ? fps : 30.0, 1.0, 240.0)));
    const auto videoDuration = duration_ticks(video.duration);
    const auto duration = videoDuration ? videoDuration : duration_ticks(info.duration);
    const double expectedFrames = std::max(1.0, static_cast<double>(duration) / TicksPerSecond * (video.fps > 0 ? video.fps : clip.fps));
    const int videoProgress = info.audioStream >= 0 ? 92 : 99;
    int progress = -1;
    const auto report = [&](int value) {
        if (value <= progress) return;
        progress = value;
        if (request.progress) request.progress(value);
    };

    DiskFrameSpool spool;
    const int stride = width * 4;
    std::vector<std::byte> pixels(static_cast<std::size_t>(stride) * height);
    std::size_t offset = 0;
    const auto receive_frames = [&](std::string_view chunk) {
        while (!chunk.empty() && !canceled(request)) {
            const auto count = std::min(chunk.size(), pixels.size() - offset);
            std::memcpy(pixels.data() + offset, chunk.data(), count);
            offset += count;
            chunk.remove_prefix(count);
            if (offset != pixels.size()) continue;
            gifler::core::BgraFrame frame;
            frame.width = width;
            frame.height = height;
            frame.stride = stride;
            frame.storedPixels = spool.append(pixels);
            clip.frames.add(std::move(frame));
            offset = 0;
            if (duration) report(1 + static_cast<int>(std::min(1.0, clip.frames.frame_count() / expectedFrames) * (videoProgress - 1)));
        }
    };

    TimestampFile timestamps;
    const auto decode_video = [&](bool exactTiming) {
        auto args = decode_input(request.input);
        auto filter = std::format(L"scale={}:{}:flags=bicubic,setsar=1,format=bgra", width, height);
        if (!exactTiming) filter = std::format(L"fps={},{}", clip.fps, filter);
        args.insert(args.end(), {L"-map", L"0:" + std::to_wstring(video.index), L"-vf", filter,
            L"-an", L"-c:v", L"rawvideo", L"-threads:v", L"1"});
        if (exactTiming) args.insert(args.end(), {L"-fps_mode", L"passthrough", L"-enc_time_base:v", L"filter",
            L"-stats_mux_pre", timestamps.path().wstring(), L"-stats_mux_pre_fmt", L"{pts} {tb}"});
        args.insert(args.end(), {L"-f", L"rawvideo", L"pipe:1"});
        return win32::run_process_with_output(request.ffmpeg, args, receive_frames, request.canceled);
    };

    report(1);
    bool exactTiming = true;
    auto decode = decode_video(exactTiming);
    if (!succeeded(decode) && clip.frames.frames().empty() && offset == 0 && !canceled(request) &&
        (decode.errorMessage.find(L"Unrecognized option") != std::wstring::npos ||
         decode.errorMessage.find(L"Invalid time base") != std::wstring::npos)) {
        exactTiming = false;
        decode = decode_video(exactTiming);
    }
    if (canceled(request)) return {};
    auto& frames = clip.frames.frames();
    if (!succeeded(decode) || frames.empty() || offset != 0) {
        log_process_failure(decode);
        error = L"Could not decode the video frames.";
        return {};
    }
    if (exactTiming) {
        if (!read_timestamps(timestamps, frames, clip.fps, videoDuration, request)) {
            if (!canceled(request)) error = L"Could not read the video frame timing.";
            return {};
        }
    } else {
        for (std::size_t i = 0; i < frames.size(); ++i) {
            frames[i].timestampTicks = static_cast<std::int64_t>(i) * TicksPerSecond / clip.fps;
            frames[i].durationTicks = static_cast<std::int64_t>(i + 1) * TicksPerSecond / clip.fps - frames[i].timestampTicks;
        }
    }

    if (info.audioStream >= 0) {
        report(videoProgress);
        constexpr std::uint32_t sampleRate = 48000;
        constexpr std::uint16_t blockAlign = 4;
        const auto endTicks = frames.back().timestampTicks + frames.back().durationTicks;
        const auto end = std::format(L"{:.7f}", static_cast<double>(endTicks) / TicksPerSecond);
        auto args = decode_input(request.input);
        args.insert(args.end(), {L"-map", L"0:" + std::to_wstring(info.audioStream), L"-vn",
            L"-af", L"aresample=48000:async=1:first_pts=0", L"-ac", L"2", L"-ar", L"48000",
            L"-c:a", L"pcm_s16le", L"-t", end, L"-f", L"s16le", L"pipe:1"});
        const auto expectedBytes = std::max(1.0, static_cast<double>(endTicks) / TicksPerSecond * sampleRate * blockAlign);
        const auto result = win32::run_process_with_output(request.ffmpeg, args, [&](std::string_view samples) {
            if (canceled(request)) return;
            const auto data = reinterpret_cast<const std::byte*>(samples.data());
            clip.audio.samples.insert(clip.audio.samples.end(), data, data + samples.size());
            report(videoProgress + static_cast<int>(std::min(1.0, clip.audio.samples.size() / expectedBytes) * (99 - videoProgress)));
        }, request.canceled);
        if (canceled(request)) return {};
        if (!succeeded(result) || clip.audio.samples.size() % blockAlign) {
            log_process_failure(result);
            error = L"Could not decode the video’s audio track.";
            return {};
        }
        const WAVEFORMATEX format{WAVE_FORMAT_PCM, 2, sampleRate, sampleRate * blockAlign, blockAlign, 16, 0};
        const auto bytes = reinterpret_cast<const std::byte*>(&format);
        clip.audio.waveFormat.assign(bytes, bytes + sizeof(format));
        clip.audio.sampleRate = sampleRate;
        clip.audio.blockAlign = blockAlign;
    }
    return clip;
}

} // namespace gifler::record
