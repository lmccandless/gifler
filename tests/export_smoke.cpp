#include "gifler_export/GifRecordingExporter.h"
#include "gifler_record/VideoFileImporter.h"
#include "gifler_win32/Process.h"
#include "gifler_win32/CursorRenderer.h"
#include "gifler_record/DiskFrameSpool.h"
#include <Windows.h>
#include <mmreg.h>
#include <cmath>
#include <cstring>
#include <iostream>
#include <fstream>
#include <atomic>
#include <thread>
#include <chrono>
#include <array>

namespace {
bool export_imported_clip(const std::filesystem::path& encoder, const std::filesystem::path& probe,
                          const std::filesystem::path& directory) {
    using namespace gifler::exporting;
    gifler::record::VideoImportRequest request{directory / L"ten-seconds.mp4", encoder, probe};
    std::wstring error;
    int progress = 0;
    bool monotonic = true;
    request.progress = [&](int percent) {
        monotonic = monotonic && percent >= progress;
        progress = percent;
    };
    auto clip = gifler::record::import_video_file(request, error);
    if (!clip) {
        std::wcerr << error << L"\n";
        return false;
    }
    const auto& frames = clip->frames.frames();
    if (!monotonic || progress < 92 || frames.size() != 300 || clip->fps != 30 ||
        !frames.front().storedPixels || !frames.front().pixels.empty() ||
        clip->frames.total_duration_ticks() != 100'000'000 || clip->audio.samples.empty() ||
        clip->audio.sampleRate != 48000 || clip->audio.blockAlign != 4) return false;

    bool cancel = false;
    request.progress = [&](int percent) { if (percent > 1) cancel = true; };
    request.canceled = [&] { return cancel; };
    if (gifler::record::import_video_file(request, error) || !cancel || !error.empty()) return false;

    const std::vector<gifler::core::BgraFrame> trimmed(frames.begin() + 30, frames.begin() + 68);
    for (const int i : {0, 1, 2, 3}) {
        VideoExportRequest video{};
        video.ffmpegPath = encoder;
        video.requestedFps = clip->fps;
        video.audio = &clip->audio;
        video.targetMb = i == 1 ? 0 : 10;
        video.socialCompatibility = i == 0;
        video.format = i == 2 ? VideoExportFormat::AnimatedWebP : i == 3 ? VideoExportFormat::WebMVP9 : VideoExportFormat::Mp4H264;
        const std::array names{L"import-social.mp4", L"import-regular.mp4", L"import.webp", L"import.webm"};
        video.outputPath = directory / names[i];
        const auto result = export_video_from_frames(trimmed, video);
        if (!result.success) {
            std::wcerr << result.message << L"\n";
            return false;
        }
        if (i == 0) {
            video.outputPath = directory / L"import-short.mp4";
            const std::vector<gifler::core::BgraFrame> shortClip(trimmed.begin(), trimmed.begin() + 6);
            if (!export_video_from_frames(shortClip, video).success) return false;
        }
    }
    GifExportRequest gif;
    gif.ffmpegPath = encoder;
    gif.outputPath = directory / L"import.gif";
    gif.requestedFps = clip->fps;
    return export_gif_from_frames(trimmed, gif, {}).success;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3 && argc != 4) return 2;
    const std::filesystem::path encoder = argv[1], directory = argv[2];
    std::filesystem::create_directories(directory);
    std::vector<gifler::core::BgraFrame> frames;
    for (int i = 0; i < 300; ++i) {
        gifler::core::BgraFrame frame;
        frame.width = 320; frame.height = 180; frame.stride = 1280;
        frame.timestampTicks = i * 100'000'000LL / 300;
        frame.durationTicks = (i + 1) * 100'000'000LL / 300 - frame.timestampTicks;
        frame.pixels.resize(frame.stride * frame.height);
        for (int y = 0; y < frame.height; ++y) for (int x = 0; x < frame.width; ++x) {
            auto* p = reinterpret_cast<unsigned char*>(frame.pixels.data()) + y * frame.stride + x * 4;
            p[0] = static_cast<unsigned char>(x + i);
            p[1] = static_cast<unsigned char>(y + i * 3);
            p[2] = (x / 10 == i % 32) ? 255 : 0; p[3] = 255;
        }
        frames.push_back(std::move(frame));
    }
    gifler::core::AudioRecording audio;
    WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 48000, 96000, 2, 16, 0};
    const auto* fmt = reinterpret_cast<const std::byte*>(&format);
    audio.waveFormat.assign(fmt, fmt + sizeof(format));
    audio.sampleRate = 48000; audio.blockAlign = 2; audio.samples.resize(960000);
    for (int i = 0; i < 480000; ++i) {
        const auto sample = static_cast<std::int16_t>(12000 * std::sin(i * 6.283185307179586 * 440 / 48000));
        std::memcpy(audio.samples.data() + i * 2, &sample, 2);
    }
    gifler::exporting::GifExportRequest gif;
    gif.ffmpegPath = encoder; gif.requestedFps = 30; gif.outputPath = directory / L"ten-seconds.gif";
    gifler::exporting::TargetSizeOptions target;
    target.displayTargetMb = 20; target.internalSafetyTargetMb = 19;
    int progress = 0;
    gif.progress = [&](int value) { progress = value; };
    auto gifResult = gifler::exporting::export_gif_from_frames(frames, gif, target);
    std::wcout << gifResult.message << L"\n";
    if (!gifResult.success || progress != 100) return 3;
    {
        const std::vector<gifler::core::BgraFrame> retryFrames(frames.begin(), frames.begin() + 90);
        auto request = gif;
        request.outputPath = directory / L"size-target-retries.gif";
        auto smallTarget = target;
        smallTarget.displayTargetMb = 0.20;
        smallTarget.internalSafetyTargetMb = 0.19;
        smallTarget.minimumWidth = 80;
        int previousProgress = 0;
        bool monotonic = true;
        std::size_t attempts = 0;
        request.progress = [&](int value) {
            monotonic = monotonic && value >= previousProgress;
            previousProgress = value;
        };
        request.attemptStarted = [&](std::size_t attempt, std::size_t count) {
            attempts = attempt;
            monotonic = monotonic && count <= 6 && attempt <= count;
        };
        const auto result = gifler::exporting::export_gif_from_frames(retryFrames, request, smallTarget);
        if (!result.success || attempts <= 1 || attempts > 6 || !monotonic || previousProgress != 100 ||
            result.candidate.width >= 320 || result.candidate.fps >= 30 ||
            result.fileSizeBytes > static_cast<std::uintmax_t>(smallTarget.internalSafetyTargetMb * 1024 * 1024)) {
            std::wcout << L"Size-target regression failed: " << result.message << L"\n";
            return 25;
        }
        std::wcout << L"GIF size-target retries: " << attempts << L" attempts, " << result.candidate.width
                   << L" px, " << result.candidate.fps << L" FPS, " << result.fileSizeBytes << L" bytes; progress monotonic.\n";

        bool cancelRetry = false;
        request.outputPath = directory / L"canceled-size-target.gif";
        request.canceled = [&] { return cancelRetry; };
        request.attemptStarted = [&](std::size_t attempt, std::size_t) { if (attempt == 2) cancelRetry = true; };
        request.progress = {};
        const auto canceledResult = gifler::exporting::export_gif_from_frames(retryFrames, request, smallTarget);
        if (canceledResult.success || !cancelRetry || canceledResult.message.find(L"canceled") == std::wstring::npos ||
            std::filesystem::exists(request.outputPath)) return 26;

        request = gif;
        request.outputPath = directory / L"encoder-fallback.gif";
        request.gifskiPath = directory / L"missing-gifski.exe";
        auto noLimit = target;
        noLimit.enabled = false;
        const auto fallbackResult = gifler::exporting::export_gif_from_frames({frames.front()}, request, noLimit);
        if (!fallbackResult.success || fallbackResult.candidate.engine != gifler::exporting::GifEngine::FfmpegPalette ||
            fallbackResult.candidate.width != 320 || fallbackResult.candidate.fps != 30) return 27;
        request = gif;
        request.outputPath = directory / L"unreachable-size-target.gif";
        auto tinyTarget = smallTarget;
        tinyTarget.internalSafetyTargetMb = 1.0 / (1024 * 1024);
        auto still = frames.front();
        still.durationTicks = 10'000'000;
        std::size_t failedAttempts = 0;
        int failedProgress = 0;
        request.attemptStarted = [&](std::size_t attempt, std::size_t) { failedAttempts = attempt; };
        request.progress = [&](int value) { failedProgress = value; };
        const auto impossibleResult = gifler::exporting::export_gif_from_frames({still}, request, tinyTarget);
        if (impossibleResult.success || failedAttempts != 6 || failedProgress >= 100 ||
            impossibleResult.message.find(L"No limit") == std::wstring::npos ||
            std::filesystem::exists(request.outputPath)) return 28;
        std::cout << "Cancel during a GIF retry and missing-gifski FFmpeg fallback passed.\n";
        std::cout << "Unreachable GIF budget stops after six attempts without producing a truncated output.\n";
    }
    {
        gifler::core::BgraFrame cursorFrame;
        cursorFrame.width = 64; cursorFrame.height = 64; cursorFrame.stride = 256;
        cursorFrame.durationTicks = 1'000'000;
        cursorFrame.pixels.assign(64 * 64 * 4, std::byte{96});
        if (!gifler::win32::draw_cursor_opaque(cursorFrame, LoadCursorW(nullptr, IDC_IBEAM), {8, 8}, {32, 32})) return 18;
        auto request = gif;
        request.requestedFps = 10;
        request.outputPath = directory / L"cursor-opaque.gif";
        const auto result = gifler::exporting::export_gif_from_frames({cursorFrame}, request, target);
        if (!result.success || result.candidate.width != 64) return 19;
        const auto decoded = directory / L"cursor-opaque.bgra";
        const auto decode = gifler::win32::run_process_wait(encoder,
            {L"-v", L"error", L"-y", L"-i", request.outputPath.wstring(), L"-frames:v", L"1",
             L"-f", L"rawvideo", L"-pix_fmt", L"bgra", decoded.wstring()});
        if (!decode.launched || decode.exitCode) return 20;
        std::ifstream input(decoded, std::ios::binary);
        std::vector<std::byte> pixels(cursorFrame.pixels.size());
        input.read(reinterpret_cast<char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
        if (!input) return 21;
        for (std::size_t i = 3; i < pixels.size(); i += 4) if (pixels[i] != std::byte{255}) return 22;
        std::cout << "Decoded GIF with a real GDI text cursor remains fully opaque.\n";
    }
    {
        std::vector<gifler::core::BgraFrame> edited;
        for (const std::uint32_t color : {0xff000000u, 0xffe02020u, 0xff20c040u, 0xff2050e0u}) {
            auto frame = frames.front();
            frame.durationTicks = 1'000'000;
            frame.timestampTicks = static_cast<std::int64_t>(edited.size()) * frame.durationTicks;
            for (std::size_t i = 0; i < frame.pixels.size(); i += 4) std::memcpy(frame.pixels.data() + i, &color, 4);
            edited.push_back(std::move(frame));
        }
        for (int removed = 0; removed < 3; ++removed) {
            auto request = gif;
            request.outputPath = directory / (L"first-frame-" + std::to_wstring(removed) + L".gif");
            const auto result = gifler::exporting::export_gif_from_frames(edited, request, target);
            if (!result.success) return 15;
            const auto decoded = directory / L"first-frame.bgra";
            const auto decode = gifler::win32::run_process_wait(encoder,
                {L"-v", L"error", L"-y", L"-i", request.outputPath.wstring(), L"-frames:v", L"1",
                 L"-f", L"rawvideo", L"-pix_fmt", L"bgra", decoded.wstring()});
            if (!decode.launched || decode.exitCode) return 16;
            std::ifstream input(decoded, std::ios::binary);
            std::vector<std::byte> pixels(edited.front().pixels.size());
            input.read(reinterpret_cast<char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
            if (!input || pixels != edited.front().pixels) return 17;
            edited.erase(edited.begin());
        }
        std::cout << "Decoded GIF first-frame pixels match after zero, one, and two deletions.\n";
    }
    {
        gifler::record::DiskFrameSpool spool;
        auto backed = frames;
        for (auto& frame : backed) {
            frame.storedPixels = spool.append(frame.pixels);
            std::vector<std::byte>().swap(frame.pixels);
        }
        gifler::exporting::VideoExportRequest video;
        video.ffmpegPath = encoder; video.requestedFps = 30; video.audio = &audio;
        video.targetMb = 20;
        video.outputPath = directory / L"disk-backed-20mb.mp4";
        const auto result = gifler::exporting::export_video_from_frames(backed, video);
        if (!result.success || result.fileSizeBytes > 20 * 1024 * 1024) return 23;
        auto request = gif;
        request.outputPath = directory / L"disk-backed.gif";
        const auto backedGifResult = gifler::exporting::export_gif_from_frames(backed, request, target);
        if (!backedGifResult.success) return 24;
        std::cout << "Disk-backed recording exports MP4 with audio under a 20 MB limit, and GIF.\n";
    }
    for (int index = 0; index < 3; ++index) {
        gifler::exporting::VideoExportRequest video;
        video.ffmpegPath = encoder; video.requestedFps = 30; video.audio = &audio;
        video.targetMb = 1;
        video.format = static_cast<gifler::exporting::VideoExportFormat>(index);
        video.outputPath = directory / (index == 0 ? L"ten-seconds.mp4" : index == 1 ? L"ten-seconds.webp" : L"ten-seconds.webm");
        auto result = gifler::exporting::export_video_from_frames(frames, video);
        std::wcout << result.message << L"\n";
        if (!result.success || result.fileSizeBytes > 1024 * 1024) return 4 + index;
    }
    {
        gifler::core::AudioRecording calibrated;
        const WAVEFORMATEX levelFormat{WAVE_FORMAT_IEEE_FLOAT, 2, 44100, 352800, 8, 32, 0};
        const auto* data = reinterpret_cast<const std::byte*>(&levelFormat);
        calibrated.waveFormat.assign(data, data + sizeof(levelFormat));
        calibrated.sampleRate = 44100; calibrated.blockAlign = 8; calibrated.levelGain = 17.7827941;
        calibrated.samples.resize(2 * 44100 * 8);
        for (std::size_t i = 0; i < 2 * 44100; ++i) {
            const auto sample = static_cast<float>(0.25 / calibrated.levelGain * std::sin(i * 6.283185307179586 * 997 / 44100));
            std::memcpy(calibrated.samples.data() + i * 8, &sample, 4);
            std::memcpy(calibrated.samples.data() + i * 8 + 4, &sample, 4);
        }
        auto still = frames.front();
        still.durationTicks = 20'000'000;
        for (int profile = 0; profile < 3; ++profile) {
            gifler::exporting::VideoExportRequest request;
            request.ffmpegPath = encoder; request.requestedFps = 30; request.targetMb = 0;
            request.format = profile == 2 ? gifler::exporting::VideoExportFormat::WebMVP9 : gifler::exporting::VideoExportFormat::Mp4H264;
            request.audioSampleRate = profile == 0 ? 44100 : 48000;
            request.audio = &calibrated;
            request.outputPath = directory / (L"audio-parity-" + std::to_wstring(profile) + (profile == 2 ? L".webm" : L".mp4"));
            const auto result = gifler::exporting::export_video_from_frames({still}, request);
            const auto decoded = directory / (L"audio-parity-" + std::to_wstring(profile) + L".f32");
            const auto decode = gifler::win32::run_process_wait(encoder,
                {L"-v", L"error", L"-y", L"-i", request.outputPath.wstring(), L"-vn", L"-ac", L"2", L"-ar", L"48000",
                 L"-f", L"f32le", decoded.wstring()});
            if (!result.success || !decode.launched || decode.exitCode) return 29;
            std::ifstream input(decoded, std::ios::binary);
            std::array<float, 4096> samples{};
            std::size_t count = 0;
            double squares = 0;
            while (input.read(reinterpret_cast<char*>(samples.data()), sizeof(samples)) || input.gcount()) {
                const auto available = static_cast<std::size_t>(input.gcount()) / sizeof(float);
                for (std::size_t i = 0; i < available; ++i) squares += samples[i] * samples[i];
                count += available;
            }
            const auto rms = std::sqrt(squares / std::max<std::size_t>(1, count));
            const auto difference = 20 * std::log10(rms / (0.25 / std::sqrt(2.0)));
            std::cout << "Calibrated audio profile " << profile << ": RMS difference " << difference << " dB.\n";
            if (count < 180000 || !std::isfinite(difference) || std::abs(difference) > 0.3) return 30;
        }
    }
    for (const int fps : {60, 77, 120, 240}) {
        std::vector<gifler::core::BgraFrame> fast(frames.begin(), frames.begin() + fps);
        for (int i = 0; i < fps; ++i) {
            fast[i].timestampTicks = i * 10'000'000LL / fps;
            fast[i].durationTicks = (i + 1) * 10'000'000LL / fps - fast[i].timestampTicks;
        }
        gifler::exporting::VideoExportRequest video;
        video.ffmpegPath = encoder;
        video.requestedFps = fps;
        video.format = gifler::exporting::VideoExportFormat::Mp4H264;
        video.outputPath = directory / (L"fps-" + std::to_wstring(fps) + L".mp4");
        const auto result = gifler::exporting::export_video_from_frames(fast, video);
        std::wcout << result.message << L"\n";
        if (!result.success) return 11;
    }
    for (const int rate : {48000, 44100}) {
        gifler::exporting::VideoExportRequest video;
        video.ffmpegPath = encoder;
        video.requestedFps = 120;
        video.socialCompatibility = true;
        video.audioSampleRate = rate;
        video.audio = &audio;
        video.targetMb = 0;
        video.outputPath = directory / (L"social-" + std::to_wstring(rate) + L".mp4");
        std::vector<gifler::core::BgraFrame> shortClip(frames.begin(), frames.begin() + 30);
        const auto result = gifler::exporting::export_video_from_frames(shortClip, video);
        if (!result.success) { std::wcout << result.message << L"\n"; return 12; }
    }
    {
        auto wide = frames.front();
        wide.width = 1000; wide.height = 100; wide.stride = 4000;
        wide.durationTicks = 1'000'000;
        wide.pixels.assign(static_cast<std::size_t>(wide.stride) * wide.height, std::byte{127});
        gifler::exporting::VideoExportRequest video;
        video.ffmpegPath = encoder;
        video.socialCompatibility = true;
        video.audio = &audio;
        video.outputPath = directory / L"social-wide-short.mp4";
        const auto result = gifler::exporting::export_video_from_frames({wide}, video);
        if (!result.success) { std::wcout << result.message << L"\n"; return 13; }
        wide.durationTicks = 141ll * 10'000'000;
        video.outputPath = directory / L"social-too-long.mp4";
        const auto rejected = gifler::exporting::export_video_from_frames({wide}, video);
        if (rejected.success || rejected.message.find(L"140 seconds") == std::wstring::npos || std::filesystem::exists(video.outputPath)) return 14;
    }
    auto failure = gifler::win32::run_process_with_input(encoder,
        {L"-hide_banner", L"-loglevel", L"error", L"-this-option-does-not-exist"}, [](HANDLE) { return true; });
    if (!failure.launched || !failure.exitCode || failure.errorMessage.empty()) return 7;
    std::atomic_bool canceled = false;
    std::jthread canceler([&] { std::this_thread::sleep_for(std::chrono::milliseconds(200)); canceled = true; });
    const auto started = std::chrono::steady_clock::now();
    auto cancellation = gifler::win32::run_process_with_input(encoder,
        {L"-v", L"error", L"-re", L"-f", L"lavfi", L"-i", L"color=size=16x16:rate=1", L"-f", L"null", L"-"},
        [](HANDLE) { return true; }, {}, [&] { return canceled.load(); });
    if (cancellation.exitCode != ERROR_CANCELLED || std::chrono::steady_clock::now() - started > std::chrono::seconds(3)) return 10;
    // Encoder failure must not prevent a subsequent export in the same process.
    gif.outputPath = directory / L"retry.gif";
    if (!gifler::exporting::export_gif_from_frames(frames, gif, target).success) return 8;
    std::vector<gifler::core::BgraFrame> held{frames.front()};
    held.front().durationTicks = 900'000'000;
    gif.outputPath = directory / L"ninety-seconds.gif";
    if (!gifler::exporting::export_gif_from_frames(held, gif, target).success) return 9;
    if (argc == 4 && !export_imported_clip(encoder, argv[3], directory)) return 15;
    std::cout << "Export smoke passed.\n";
    return 0;
}
