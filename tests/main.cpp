#include "gifler_core/FrameDiffer.h"
#include "gifler_capture_dxgi/DesktopFramePolicy.h"
#include "gifler_core/Geometry.h"
#include "gifler_core/AspectRatio.h"
#include "gifler_core/Settings.h"
#include "gifler_core/FrameTiming.h"
#include "gifler_export/AudioWave.h"
#include "gifler_export/GifExportPlanner.h"
#include "gifler_export/GifRecordingExporter.h"
#include "gifler_editor/EditorModel.h"
#include "gifler_record/BoundedFrameQueue.h"
#include "gifler_record/AudioPacketTimeline.h"
#include "gifler_win32/ResizeOverlay.h"
#include "gifler_win32/CursorRenderer.h"
#include "gifler_record/DuplicateFrameCoalescer.h"
#include "gifler_record/InMemoryFrameStore.h"
#include "gifler_record/RecorderSession.h"
#include "gifler_record/DiskFrameSpool.h"
#include "gifler_core/PlaybackTimeline.h"
#include "gifler_win32/AudioPreviewPlayer.h"
#include "gifler_core/AudioLevels.h"
#include "gifler_record/AudioLevelCalibration.h"
#include "gifler_win32/Win32Util.h"

#include <chrono>
#include <cmath>
#include <array>
#include <memory>
#include <new>
#include <cstdlib>
#include <iostream>
#include <fstream>
#include <numeric>
#include <cstring>
#include <Windows.h>
#include <psapi.h>
#include <mmreg.h>
#include <audiopolicy.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#undef small
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << "\n";
    }
}

template<class T>
struct FailingAllocator {
    using value_type = T;
    bool* fail = nullptr;

    FailingAllocator() = default;
    explicit FailingAllocator(bool* failAllocation) : fail(failAllocation) {}
    template<class U> FailingAllocator(const FailingAllocator<U>& other) noexcept : fail(other.fail) {}

    T* allocate(std::size_t count) {
        if (fail && *fail) throw std::bad_alloc();
        return std::allocator<T>{}.allocate(count);
    }
    void deallocate(T* pointer, std::size_t count) noexcept { std::allocator<T>{}.deallocate(pointer, count); }
    template<class U> bool operator==(const FailingAllocator<U>& other) const noexcept { return fail == other.fail; }
};

gifler::core::BgraFrame make_frame(int width, int height, unsigned char value) {
    gifler::core::BgraFrame frame{};
    frame.width = width;
    frame.height = height;
    frame.stride = width * 4;
    frame.pixels.resize(static_cast<std::size_t>(frame.stride) * static_cast<std::size_t>(height));
    for (std::size_t i = 0; i < frame.pixels.size(); ++i) {
        frame.pixels[i] = static_cast<std::byte>(value);
    }
    return frame;
}

gifler::core::BgraFrame make_timed_frame(int width, int height, unsigned char value, std::int64_t durationTicks) {
    auto frame = make_frame(width, height, value);
    frame.durationTicks = durationTicks;
    return frame;
}

void geometry_tests() {
    using namespace gifler::capture_dxgi;
    check(desktop_frame_action(0, false) == DesktopFrameAction::WaitForDesktop, "pointer-only startup must not become a black first frame");
    check(desktop_frame_action(0, true) == DesktopFrameAction::ReuseCached, "pointer-only update reuses complete desktop pixels");
    check(desktop_frame_action(1, false) == DesktopFrameAction::ReadTexture, "first presented desktop image is retained, including real black content");
    check(desktop_frame_action(1, true) == DesktopFrameAction::ReadTexture, "new desktop updates replace cached pixels");
    using namespace gifler::core;
    PixelRect a{10, 10, 100, 100};
    PixelRect other{50, 70, 100, 100};
    auto i = intersection(a, other);
    check(i == PixelRect{50, 70, 60, 40}, "intersection should be exact");
    check(contains(a, PixelPoint{10, 10}), "contains top-left");
    check(!contains(a, PixelPoint{110, 110}), "contains excludes bottom-right edge");
    check(scale_for_dpi(96, 144) == 144, "DPI scale 150%");
    const auto hit = gifler::win32::ResizeOverlay::hit;
    for (const auto scale : {1, 2}) {
        const int w = 600 * scale, h = 400 * scale, b = 12 * scale, c = 26 * scale;
        check(hit({2, 2}, w, h, b, c) == HTTOPLEFT, "inner top-left resize zone");
        check(hit({w - 2, 2}, w, h, b, c) == HTTOPRIGHT, "inner top-right resize zone");
        check(hit({2, h - 2}, w, h, b, c) == HTBOTTOMLEFT, "inner bottom-left resize zone");
        check(hit({w - 2, h - 2}, w, h, b, c) == HTBOTTOMRIGHT, "inner bottom-right resize zone");
        check(hit({w / 2, 2}, w, h, b, c) == HTTOP, "inner top resize zone");
        check(hit({w / 2, h - 2}, w, h, b, c) == HTBOTTOM, "inner bottom resize zone");
        check(hit({2, h / 2}, w, h, b, c) == HTLEFT, "inner left resize zone");
        check(hit({w - 2, h / 2}, w, h, b, c) == HTRIGHT, "inner right resize zone");
        check(hit({w / 2, h / 2}, w, h, b, c) == HTNOWHERE, "viewfinder center remains click-through");
        check(hit({b, c + 1}, w, h, b, c) == HTNOWHERE, "inner edge boundary is exclusive");
        check(hit({-1, 0}, w, h, b, c) == HTNOWHERE, "negative coordinates excluded");
    }
    check(hit({5, 5}, 12, 12, 12, 26) == HTNOWHERE, "small viewfinder keeps center open");
}

void frame_differ_tests() {
    auto a = make_frame(4, 4, 0);
    auto b = make_frame(4, 4, 0);
    auto same = gifler::core::diff_bgra_frames(a, b);
    check(same.identical, "identical frame should be identical");
    check(!same.changedBounds.has_value(), "identical frame has no changed bounds");

    auto* pixels = reinterpret_cast<unsigned char*>(b.pixels.data());
    pixels[(2 * b.stride) + 1 * 4 + 0] = 1;
    pixels[(3 * b.stride) + 3 * 4 + 0] = 1;
    auto diff = gifler::core::diff_bgra_frames(a, b);
    check(!diff.identical, "modified frame should differ");
    check(diff.changedBounds == gifler::core::PixelRect{1, 2, 3, 2}, "changed bounds should cover modified pixels");
}

void planner_tests() {
    gifler::exporting::GifExportRequest req{};
    req.sourceWidth = 640;
    req.sourceHeight = 360;
    req.requestedFps = 15;
    req.ffmpegPath = L"ffmpeg.exe";
    req.gifskiPath = L"gifski.exe";

    gifler::exporting::TargetSizeOptions target{};
    for (int percent : {25, 73, 150, 200}) {
        req.outputPercent = percent;
        const auto resized = gifler::exporting::plan_gif_attempts(req, target);
        check(!resized.attempts.empty() && resized.attempts.front().width == (640 * percent + 50) / 100,
              "GIF starts at selected output size");
    }
    req.outputPercent = 100;
    auto plan = gifler::exporting::plan_gif_attempts(req, target);
    check(!plan.attempts.empty(), "planner should create attempts with encoders configured");
    check(plan.target.displayTargetMb == 10.0, "default display target is 10 MB");
    check(plan.target.internalSafetyTargetMb == 9.5, "default internal target is 9.5 MB");
    check(plan.attempts.front().engine == gifler::exporting::GifEngine::Gifski, "Auto GIF should try gifski first when configured");

    req.gifskiPath.reset();
    plan = gifler::exporting::plan_gif_attempts(req, target);
    check(!plan.attempts.empty(), "planner should fall back to ffmpeg");
    check(plan.attempts.front().engine == gifler::exporting::GifEngine::FfmpegPalette, "ffmpeg fallback first when gifski missing");

    req.requestedFps = 1;
    plan = gifler::exporting::plan_gif_attempts(req, target);
    check(!plan.attempts.empty() && plan.attempts.front().fps == 1, "custom 1 FPS remains exportable below the default minimum");
    req.requestedFps = 60;
    plan = gifler::exporting::plan_gif_attempts(req, target);
    check(!plan.attempts.empty() && plan.attempts.front().fps == 60, "GIF planner starts at selected 60 FPS");

    check(plan.attempts.size() <= 12, "GIF target plan fits the exporter attempt budget");
    check(std::any_of(plan.attempts.begin(), plan.attempts.begin() + std::min<std::size_t>(12, plan.attempts.size()),
        [](const auto& candidate) { return candidate.width == 320 && candidate.fps == 5 && candidate.colors == 32; }),
        "GIF target search reaches minimum width FPS and colors before exhausting its budget");
    req.gifskiPath = L"gifski.exe";
    plan = gifler::exporting::plan_gif_attempts(req, target);
    check(plan.attempts.size() <= 12 && std::any_of(plan.attempts.begin(),
        plan.attempts.begin() + std::min<std::size_t>(12, plan.attempts.size()), [](const auto& candidate) {
            return candidate.engine == gifler::exporting::GifEngine::FfmpegPalette && candidate.width == 320 && candidate.fps == 5;
        }), "gifski retries cannot starve the smaller FFmpeg fallback candidates");
    target.enabled = false;
    plan = gifler::exporting::plan_gif_attempts(req, target);
    check(plan.attempts.size() == 2 && std::all_of(plan.attempts.begin(), plan.attempts.end(),
        [](const auto& candidate) { return candidate.width == 640 && candidate.fps == 60; }),
        "No limit only retries a different encoder without degrading resolution or FPS");
    req.gifskiPath.reset();

    target.enabled = true;
    target.allowAggressiveDownscale = true;
    target.minimumWidth = 640;
    req.sourceWidth = 1280;
    plan = gifler::exporting::plan_gif_attempts(req, target);
    check(!plan.attempts.empty() && plan.attempts.back().width == 320 &&
          std::all_of(plan.attempts.begin(), plan.attempts.end(), [](const auto& candidate) { return candidate.width >= 320; }),
          "aggressive downscale applies the configured width floor only once");
    req.maxColors = 2;
    plan = gifler::exporting::plan_gif_attempts(req, target);
    check(!plan.attempts.empty() && std::all_of(plan.attempts.begin(), plan.attempts.end(),
        [](const auto& candidate) { return candidate.colors == 2; }), "two-color GIF requests retain a valid bounded plan");

    req.ffmpegPath.reset();
    plan = gifler::exporting::plan_gif_attempts(req, target);
    check(plan.attempts.empty(), "planner should have no attempts without encoders");
    check(!plan.warning.empty(), "planner should warn without encoders");
}

void aspect_ratio_tests() {
    using namespace gifler::core;
    for (unsigned dpi : {96u, 120u, 144u, 192u}) {
        const PixelSize chrome{scale_for_dpi(3, dpi) + scale_for_dpi(10, dpi), scale_for_dpi(34, dpi) + scale_for_dpi(10, dpi)};
        const PixelSize minimum{scale_for_dpi(120, dpi), scale_for_dpi(65, dpi)};
        for (const auto ratio : CaptureAspectRatios) {
            const PixelRect proposed{-1500, -500, 573, 379};
            for (int edge = 1; edge <= 8; ++edge) {
                const auto side = static_cast<ResizeSide>(edge);
                const auto rect = constrain_capture_aspect(proposed, ratio, chrome, minimum, side);
                if (ratio.empty()) { check(rect == proposed, "free aspect does not constrain resizing"); continue; }
                check((rect.width - chrome.width) * ratio.height == (rect.height - chrome.height) * ratio.width,
                      "all sizing directions preserve the exact capture aspect, excluding chrome");
                check(rect.width >= minimum.width && rect.height >= minimum.height, "ratio respects minimum window size");
                if (side == ResizeSide::Left || side == ResizeSide::TopLeft || side == ResizeSide::BottomLeft)
                    check(rect.right() == proposed.right(), "left resize anchors right edge");
                if (side == ResizeSide::Right || side == ResizeSide::TopRight || side == ResizeSide::BottomRight)
                    check(rect.left() == proposed.left(), "right resize anchors left edge");
                if (side == ResizeSide::Top || side == ResizeSide::TopLeft || side == ResizeSide::TopRight)
                    check(rect.bottom() == proposed.bottom(), "top resize anchors bottom edge");
                if (side == ResizeSide::Bottom || side == ResizeSide::BottomLeft || side == ResizeSide::BottomRight)
                    check(rect.top() == proposed.top(), "bottom resize anchors top edge");
                const auto small = constrain_capture_aspect({0, 0, 2, 2}, ratio, chrome, minimum, side);
                check(small.width >= minimum.width && small.height >= minimum.height, "shrinking never collapses a ratio-locked window");
            }
            if (!ratio.empty()) {
                const auto fit = aspect_window_size({1600, 900}, ratio, chrome, minimum, ResizeSide::BottomRight, true);
                check(fit.width <= 1600 && fit.height <= 900, "ratio fits within monitor/workspace bounds");
            }
        }
    }
}

void settings_tests() {
    const auto path = std::filesystem::temp_directory_path() / L"gifler_settings_roundtrip_test.ini";
    std::error_code ec;
    std::filesystem::remove(path, ec);

    gifler::core::AppSettings saved{};
    saved.defaultFps = 30;
    saved.lastExportFormat = 3;
    saved.captureAudio = true;
    saved.playbackVolume = 37;
    saved.audioCalibrationDevice = "fixture-device";
    saved.audioLevelGain = 17.7828;
    saved.outputPercent = 73;
    saved.captureAspectRatio = 2;
    saved.socialMp4 = true;
    saved.mp4AudioSampleRate = 44100;
    saved.target.displayTargetMb = 20;
    gifler::core::save_settings_best_effort(path, saved);

    const auto loaded = gifler::core::load_settings_or_defaults(path);
    check(loaded.defaultFps == 30, "settings preserve selected FPS");
    check(loaded.lastExportFormat == 3, "settings preserve selected export format");
    check(loaded.captureAudio, "settings preserve system audio selection");
    check(loaded.playbackVolume == 37, "settings preserve playback volume independently of capture audio");
    check(loaded.audioCalibrationDevice == saved.audioCalibrationDevice && std::abs(loaded.audioLevelGain - saved.audioLevelGain) < 0.0001,
          "settings preserve measured per-device audio correction");
    check(loaded.outputPercent == 73, "custom output percent persists");
    check(loaded.captureAspectRatio == 2 && loaded.socialMp4 && loaded.mp4AudioSampleRate == 44100,
          "settings preserve aspect lock, social profile, and MP4 audio rate");
    check(loaded.target.displayTargetMb == 20 && loaded.target.internalSafetyTargetMb == 19,
          "20 MB target restores its matching safety margin");

    for (const int fps : {1, 24, 27, 48, 60, 77, 120, 240}) {
        saved.defaultFps = fps;
        gifler::core::save_settings_best_effort(path, saved);
        check(gifler::core::load_settings_or_defaults(path).defaultFps == fps, "preset and custom FPS persist");
    }
    for (const int fps : {-1, 0, 241, 1000}) {
        saved.defaultFps = fps;
        gifler::core::save_settings_best_effort(path, saved);
        check(gifler::core::load_settings_or_defaults(path).defaultFps == 10, "out-of-range FPS rejected");
    }
    saved.defaultFps = 241;
    saved.lastExportFormat = 99;
    saved.captureAspectRatio = 99;
    saved.mp4AudioSampleRate = 96000;
    saved.playbackVolume = 101;
    saved.audioLevelGain = std::numeric_limits<double>::quiet_NaN();
    gifler::core::save_settings_best_effort(path, saved);
    const auto invalid = gifler::core::load_settings_or_defaults(path);
    check(invalid.defaultFps == 10, "settings reject unsupported FPS values");
    check(invalid.lastExportFormat == 0, "settings reject unsupported export formats");
    check(invalid.captureAspectRatio == 0 && invalid.mp4AudioSampleRate == 48000, "invalid ratio/rate settings restore safe defaults");
    check(invalid.playbackVolume == 100, "invalid playback volume restores its default");
    check(invalid.audioLevelGain == 1, "invalid audio calibration restores unity gain");
    std::filesystem::remove(path, ec);
}

void command_builder_tests() {
    auto cmd = gifler::exporting::build_ffmpeg_palettegen_command(L"C:\\Program Files\\ffmpeg\\ffmpeg.exe",
                                                                  L"frames\\frame_%06d.png", L"palette.png", 10, 640, 256);
    check(cmd.find(L"palettegen") != std::wstring::npos, "palettegen command contains palettegen");
    check(cmd.find(L"\"C:\\Program Files\\ffmpeg\\ffmpeg.exe\"") != std::wstring::npos,
          "command quotes spaced executable path");
}

void gif_exporter_tests() {
    std::vector<gifler::core::BgraFrame> frames;
    frames.push_back(make_timed_frame(2, 2, 1, 10));

    gifler::exporting::GifExportRequest request{};
    request.outputPath = L"missing-encoder-test.gif";
    request.ffmpegPath.reset();
    request.gifskiPath.reset();

    auto summary = gifler::exporting::export_gif_from_frames(frames, request, gifler::exporting::TargetSizeOptions{});
    check(!summary.success, "GIF exporter fails cleanly without encoders");
    check(summary.message.find(L"encoder") != std::wstring::npos, "GIF exporter reports missing encoder");
}

void load_recording_tests() {
    using namespace gifler::record;
    RecorderSession session;
    InMemoryFrameStore frames;
    auto frame = make_timed_frame(2, 2, 1, 333'333);
    frame.timestampTicks = 50'000;
    frames.add(std::move(frame));
    gifler::core::AudioRecording audio;
    audio.sampleRate = 48000;
    audio.samples.resize(128);
    session.load_recording(std::move(frames), std::move(audio), 30);
    check(session.state() == RecorderState::Completed && session.captured_frames() == 1 &&
          session.recorded_fps() == 30 && session.frame_store().frames().front().timestampTicks == 50'000,
          "loaded video enters the same completed recording state with its source timing");
    check(session.audio().sampleRate == 48000 && session.audio().samples.size() == 128,
          "loaded video shares the normal recording audio path");
    session.load_recording({}, {}, 60);
    check(session.frame_store().frames().empty() && session.audio().samples.empty() && session.recorded_fps() == 60,
          "loading another recording replaces both tracks");
}

void video_exporter_tests() {
    using namespace gifler::exporting;
    const auto option = [](const std::vector<std::wstring>& args, const std::wstring& name) {
        const auto found = std::find(args.begin(), args.end(), name);
        return found != args.end() && std::next(found) != args.end() ? *std::next(found) : std::wstring{};
    };
    for (const int rate : {44100, 48000}) {
        const auto args = video_audio_arguments(VideoExportFormat::Mp4H264, rate);
        check(option(args, L"-ar") == std::to_wstring(rate), "MP4 resamples only at export to the selected rate");
        check(option(args, L"-profile:a") == L"aac_low" && option(args, L"-ac") == L"2", "MP4 uses AAC-LC stereo");
    }
    check(option(video_audio_arguments(VideoExportFormat::WebMVP9, 44100), L"-ar") == L"48000", "WebM retains Opus-compatible 48 kHz");
    check(build_social_video_filter({1920, 1080}).find(L"scale=1280:720:") != std::wstring::npos, "social landscape fits 720p");
    check(build_social_video_filter({1080, 1920}).find(L"scale=720:1280:") != std::wstring::npos, "social portrait fits 720p");
    check(build_social_video_filter({1000, 1000}).find(L"scale=720:720:") != std::wstring::npos, "social square fits 720 pixels");
    check(build_social_video_filter({1000, 100}).find(L"pad=1000:420:") != std::wstring::npos, "social extreme aspect is padded without cropping");
    check(build_social_video_filter({10, 10}).find(L"pad=32:32:") != std::wstring::npos, "social tiny clips meet minimum dimensions");
    check(build_social_video_filter({320, 180}).find(L"scale=320:180:") != std::wstring::npos, "social profile does not upscale normal clips");
    check(build_social_video_filter({320, 180}).find(L"setsar=1") != std::wstring::npos, "social profile guarantees square pixels");
    check(build_social_video_filter({528, 297}).find(L"scale=512:288:") != std::wstring::npos, "social export preserves exact locked ratio when making dimensions even");
    std::vector<gifler::core::BgraFrame> jitter;
    for (int i = 0; i < 200; ++i) jitter.push_back(make_timed_frame(2, 2, 0, 500'000));
    auto repeats = gifler::core::frame_repeats(jitter, 30);
    check(std::accumulate(repeats.begin(), repeats.end(), std::size_t{}) == 300,
          "200 samples spanning 10 seconds produce exactly 300 frames at 30 FPS");
    jitter.assign(1000, make_timed_frame(2, 2, 0, 10'000));
    repeats = gifler::core::frame_repeats(jitter, 30);
    check(std::accumulate(repeats.begin(), repeats.end(), std::size_t{}) == 30,
          "sub-frame durations do not stretch the recording");
    const int bitrate = gifler::exporting::calculate_h264_bitrate_kbps(10'000'000, 10.0);
    check(bitrate > 1000, "H.264 bitrate calculation uses target size and duration");

    std::vector<gifler::core::BgraFrame> timedFrames;
    timedFrames.push_back(make_timed_frame(2, 2, 1, 1'000'000));
    timedFrames.push_back(make_timed_frame(2, 2, 2, 3'000'000));
    auto expanded = gifler::exporting::expand_frames_for_constant_fps(timedFrames, 10);
    check(expanded.size() == 4, "timed frames expand to preserve playback length at constant FPS");
    check(expanded[0].durationTicks == 1'000'000, "expanded frames use constant frame duration");
    check(reinterpret_cast<const unsigned char*>(expanded[3].pixels.data())[0] == 2,
          "expanded sequence preserves later frame content");

    std::vector<gifler::core::BgraFrame> tenSecondCapture;
    tenSecondCapture.push_back(make_timed_frame(2, 2, 3, 100'000'000));
    auto tenSecondExpanded = gifler::exporting::expand_frames_for_constant_fps(tenSecondCapture, 15);
    check(tenSecondExpanded.size() == 150, "10 seconds at 15 FPS exports 150 constant-FPS frames");

    auto pass1 = gifler::exporting::build_ffmpeg_h264_pass1_command(L"C:\\Program Files\\ffmpeg\\ffmpeg.exe",
                                                                    L"frames\\frame_%06d.png", L"passlog", 10, 640, 1200);
    check(pass1.find(L"libx264") != std::wstring::npos, "H.264 pass1 command selects libx264");
    check(pass1.find(L"-pass 1") != std::wstring::npos, "H.264 pass1 command includes pass marker");
    check(pass1.find(L"\"C:\\Program Files\\ffmpeg\\ffmpeg.exe\"") != std::wstring::npos,
          "H.264 command quotes spaced executable path");

    auto pass2 = gifler::exporting::build_ffmpeg_h264_pass2_command(L"ffmpeg.exe", L"frames\\frame_%06d.png", L"passlog",
                                                                    L"out.mp4", 10, 640, 1200);
    check(pass2.find(L"+faststart") != std::wstring::npos, "H.264 pass2 command enables faststart");

    auto webp = gifler::exporting::build_ffmpeg_webp_command(L"ffmpeg.exe", L"frames\\frame_%06d.png", L"out.webp", 12,
                                                             480, 75);
    check(webp.find(L"libwebp_anim") != std::wstring::npos, "WebP command selects animated WebP encoder");
    check(webp.find(L"-loop 0") != std::wstring::npos, "WebP command loops animation");

    auto webm = gifler::exporting::build_ffmpeg_webm_command(L"ffmpeg.exe", L"frames\\frame_%06d.png", L"out.webm", 30,
                                                             481, 75);
    check(webm.find(L"libvpx-vp9") != std::wstring::npos, "WebM command selects VP9 encoder");
    check(webm.find(L"scale=480:-2") != std::wstring::npos, "video command forces an even output width");

    std::vector<gifler::core::BgraFrame> frames;
    frames.push_back(make_timed_frame(2, 2, 1, 10));
    gifler::exporting::VideoExportRequest request{};
    request.outputPath = L"missing-ffmpeg-test.mp4";
    request.ffmpegPath.reset();
    auto summary = gifler::exporting::export_video_from_frames(frames, request);
    check(!summary.success, "video exporter fails cleanly without ffmpeg");
    check(summary.message.find(L"ffmpeg") != std::wstring::npos || summary.message.find(L"encoder") != std::wstring::npos,
          "video exporter reports missing ffmpeg");
}

void editor_model_tests() {
    gifler::editor::EditorModel model(10);
    check(model.included_indices().size() == 10, "editor starts with all frames included");
    model.set_trim_start(2);
    model.set_trim_end(7);
    auto trimmed = model.included_indices();
    check(trimmed.size() == 6 && trimmed.front() == 2 && trimmed.back() == 7, "editor trim range is inclusive");
    model.delete_frame(4);
    check(!model.included(4), "editor delete frame excludes frame non-destructively");
    model.delete_even_frames();
    check(model.included_indices() == std::vector<std::size_t>{2, 5, 7}, "delete even follows visible positions after trim and deletion");
    model.delete_even_frames();
    check(model.included_indices() == std::vector<std::size_t>{2, 7}, "delete even can halve the remaining visible frames again");
    model.delete_even_frames();
    check(model.included_indices() == std::vector<std::size_t>{2}, "repeated delete even preserves the first included frame");
    model.delete_even_frames();
    check(model.included_indices() == std::vector<std::size_t>{2}, "delete even leaves a single frame intact");
    model.reset(3);
    check(model.included_indices().size() == 3, "editor reset restores frame count");
    model.reset(6);
    model.delete_even_frames();
    check(model.included_indices() == std::vector<std::size_t>{0, 2, 4}, "delete even removes displayed frames two four and six");
    model.reset(0);
    model.delete_even_frames();
    check(model.included_indices().empty(), "delete even handles an empty recording");
}

void bounded_queue_tests() {
    gifler::record::BoundedFrameQueue<int> queue(2);
    check(queue.capacity() == 2, "queue preserves non-zero capacity");
    check(queue.try_push(1), "try_push accepts first item");
    check(queue.try_push(2), "try_push accepts up to capacity");
    check(!queue.try_push(3), "try_push rejects above capacity");
    check(queue.size() == 2, "queue size never exceeds capacity");

    auto first = queue.pop();
    check(first.has_value() && *first == 1, "queue pops FIFO item");
    check(queue.try_push(3), "try_push accepts after pop frees capacity");

    queue.close();
    check(queue.closed(), "queue reports closed");
    check(!queue.push(4), "push fails after close");
    check(queue.pop().has_value(), "pop drains first queued item after close");
    check(queue.pop().has_value(), "pop drains second queued item after close");
    check(!queue.pop().has_value(), "closed empty queue returns nullopt");
}

void duplicate_coalescer_tests() {
    gifler::record::DuplicateFrameCoalescer coalescer(64 * 1024);
    check(coalescer.push(make_timed_frame(3, 2, 7, 10)), "coalescer accepts first frame");
    check(coalescer.push(make_timed_frame(3, 2, 7, 20)), "coalescer accepts duplicate frame");
    check(coalescer.push(make_timed_frame(3, 2, 9, 30)), "coalescer accepts changed frame");

    std::vector<gifler::core::BgraFrame> frames;
    coalescer.finish_into(frames);
    check(frames.size() == 2, "duplicate frames coalesce");
    check(frames[0].durationTicks == 30, "duplicate duration is aggregated");
    check(frames[0].changedBounds == gifler::core::PixelRect{0, 0, 3, 2}, "first frame changed bounds is full frame");
    check(frames[1].durationTicks == 30, "non-duplicate frame keeps own duration");
    check(frames[1].changedBounds == gifler::core::PixelRect{0, 0, 3, 2}, "changed frame bounds cover changed pixels");

    gifler::record::DuplicateFrameCoalescer resized(64 * 1024);
    check(resized.push(make_timed_frame(3, 2, 7, 10)), "coalescer accepts original dimensions");
    check(resized.push(make_timed_frame(4, 2, 7, 20)), "coalescer accepts resized frame");
    std::vector<gifler::core::BgraFrame> resizedFrames;
    resized.finish_into(resizedFrames);
    check(resizedFrames.size() == 2, "resized frames do not enter same-size diffing");
    check(resizedFrames[1].changedBounds == gifler::core::PixelRect{0, 0, 4, 2}, "resized frame changed bounds is full frame");

    const auto budget = sizeof(gifler::core::BgraFrame) + 24;
    gifler::record::DuplicateFrameCoalescer bounded(budget);
    check(bounded.push(make_timed_frame(3, 2, 7, 10)), "exact frame memory budget accepts one frame");
    check(bounded.retained_bytes() == budget, "budget counts pixel allocation and reserved frame metadata");
    check(bounded.push(make_timed_frame(3, 2, 7, 20)), "duplicates still extend duration at the memory limit");
    check(!bounded.push(make_timed_frame(3, 2, 9, 30)), "changed frame cannot exceed recording memory budget");
    std::vector<gifler::core::BgraFrame> retained;
    bounded.finish_into(retained);
    check(retained.size() == 1 && retained[0].durationTicks == 30, "memory limit preserves all accepted frame durations");
    check(bounded.retained_bytes() == 0, "finalization releases coalescer ownership");
    check(bounded.push(make_timed_frame(3, 2, 9, 30)), "coalescer can be reused after finalization");

    gifler::record::DuplicateFrameCoalescer tooSmall(budget - 1);
    check(!tooSmall.push(make_timed_frame(3, 2, 7, 10)), "first frame is rejected when metadata cannot fit");
    std::vector<gifler::core::BgraFrame> emptyRecording;
    tooSmall.finish_into(emptyRecording);
    check(emptyRecording.empty(), "oversized first frame leaves no partial recording");
    gifler::record::DuplicateFrameCoalescer zeroBudget(0);
    check(!zeroBudget.push(make_timed_frame(3, 2, 7, 10)), "zero byte budget rejects all frames");

    auto reservedPixels = make_timed_frame(3, 2, 7, 10);
    reservedPixels.pixels.reserve(4096);
    gifler::record::DuplicateFrameCoalescer allocatedBudget(budget);
    check(!allocatedBudget.push(std::move(reservedPixels)), "memory budget counts allocated pixel capacity rather than just used pixels");
    auto cursorPixels = make_timed_frame(3, 2, 7, 10);
    cursorPixels.cursor.emplace().bgraPixels.resize(32);
    check(!allocatedBudget.push(std::move(cursorPixels)), "memory budget includes retained cursor pixel buffers");

    // Exercise the 64-bit boundary without allocating gigabytes of test data.
    class AccountingPixels final : public gifler::core::FramePixelSource {
    public:
        AccountingPixels(std::size_t residentBytes, std::vector<std::byte> pixels)
            : residentBytes_(residentBytes), pixels_(std::move(pixels)) {}
        std::size_t byte_size() const noexcept override { return pixels_.size(); }
        std::size_t resident_bytes() const noexcept override { return residentBytes_; }
        void read(std::vector<std::byte>& destination) const override { destination = pixels_; }
    private:
        std::size_t residentBytes_;
        std::vector<std::byte> pixels_;
    };
    auto accountingFrame = [](std::size_t residentBytes, unsigned char value) {
        auto frame = make_timed_frame(3, 2, value, 10);
        frame.storedPixels = std::make_shared<AccountingPixels>(residentBytes, std::move(frame.pixels));
        std::vector<std::byte>().swap(frame.pixels);
        return frame;
    };
    const auto defaultBudget = gifler::record::RecorderSettings{}.maxRecordingBytes;
    check(defaultBudget == 4ull * 1024 * 1024 * 1024, "default recording RAM budget is exactly 4 GiB without 32-bit overflow");
    gifler::record::DuplicateFrameCoalescer fourGiB(defaultBudget);
    check(fourGiB.push(accountingFrame(defaultBudget - sizeof(gifler::core::BgraFrame), 7)),
          "4 GiB budget accepts resident storage beyond the former 512 MiB cap");
    check(fourGiB.retained_bytes() == defaultBudget, "resident accounting reaches the exact 4 GiB boundary");
    check(!fourGiB.push(make_timed_frame(3, 2, 9, 10)), "4 GiB guard still rejects additional changed frames at the limit");
    std::vector<gifler::core::BgraFrame> fourGiBRetained;
    fourGiB.finish_into(fourGiBRetained);
    check(fourGiBRetained.size() == 1 && gifler::core::FramePixelView(fourGiBRetained.front()).data()[0] == std::byte{7},
          "4 GiB memory stop preserves accepted frame data");
    gifler::record::DuplicateFrameCoalescer fourGiBMetadata(defaultBudget);
    check(!fourGiBMetadata.push(accountingFrame(defaultBudget, 7)), "4 GiB guard includes frame metadata in its budget");

    gifler::record::DuplicateFrameCoalescer manyFrames(1024);
    for (unsigned char value = 0; value < 20; ++value) {
        if (!manyFrames.push(make_timed_frame(2, 2, value, 10))) break;
        check(manyFrames.retained_bytes() <= 1024, "vector capacity growth stays within the recording budget");
    }

    bool failAllocation = false;
    gifler::record::BasicDuplicateFrameCoalescer<FailingAllocator<gifler::core::BgraFrame>> failing(
        64 * 1024, FailingAllocator<gifler::core::BgraFrame>{&failAllocation});
    check(failing.push(make_timed_frame(3, 2, 7, 10)), "fault-injection coalescer retains the first frame");
    check(failing.push(make_timed_frame(3, 2, 9, 30)), "fault-injection coalescer retains a changed frame");
    decltype(failing)::FrameVector recovered{FailingAllocator<gifler::core::BgraFrame>{&failAllocation}};
    bool allocationFailed = false;
    failAllocation = true;
    try {
        (void)failing.push(make_timed_frame(3, 2, 11, 50));
    } catch (const std::bad_alloc&) {
        allocationFailed = true;
    }
    check(allocationFailed, "regression test injects a real frame-vector allocation failure");
    failing.finish_into(recovered);
    check(recovered.size() == 2 && recovered[0].durationTicks == 10 && recovered[0].pixels[0] == std::byte{7} &&
          recovered[1].durationTicks == 30 && recovered[1].pixels[0] == std::byte{9},
          "allocation failure preserves accepted pixels and finalization requires no allocation");
}

void frame_store_tests() {
    gifler::record::InMemoryFrameStore store;
    store.add(make_timed_frame(2, 2, 1, 10));
    store.add(make_timed_frame(2, 2, 2, 15));
    check(store.frame_count() == 2, "frame store counts frames");
    check(store.total_duration_ticks() == 25, "frame store sums duration");
    check(store.total_pixel_bytes() == 32, "frame store sums pixel bytes");
    auto replacement = make_timed_frame(3, 2, 9, 30);
    const auto* pixels = replacement.pixels.data();
    gifler::record::DuplicateFrameCoalescer replacementCoalescer(64 * 1024);
    check(replacementCoalescer.push(std::move(replacement)), "replacement recording retains frame storage");
    replacementCoalescer.finish_into(store.frames());
    check(store.frame_count() == 1 && store.frames().front().pixels.data() == pixels,
          "frame store adopts committed recording without copying or allocating pixels");
    check(store.total_duration_ticks() == 30 && store.total_pixel_bytes() == 24, "replacement updates frame store totals");
    store.clear();
    check(store.frame_count() == 0, "frame store clears frames");
}

void recorder_session_tests() {
    gifler::record::RecorderSession session;
    gifler::record::RecorderSettings settings{};
    settings.fps = 30;
    settings.queueCapacity = 2;

    session.start_synthetic(settings, 24, 16);
    std::this_thread::sleep_for(std::chrono::milliseconds(140));
    session.stop();

    check(session.state() == gifler::record::RecorderState::Completed, "synthetic recorder reaches completed state after stop");
    check(session.frame_store().frame_count() > 0, "synthetic recorder stores frames");
    check(session.frame_store().total_duration_ticks() > 0, "synthetic recorder preserves frame durations");
    check(session.frame_store().total_pixel_bytes() > 0, "synthetic recorder stores pixel data");

    settings.maxRecordingBytes = sizeof(gifler::core::BgraFrame) + 24 * 16 * 4;
    settings.useDiskStorage = false;
    session.start_synthetic(settings, 24, 16);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (session.state() == gifler::record::RecorderState::Recording && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    session.stop();
    check(session.state() == gifler::record::RecorderState::MemoryLimitReached, "recording automatically stops at its memory limit");
    check(session.frame_store().frame_count() == 1 && session.frame_store().total_pixel_bytes() == 24 * 16 * 4,
          "automatic memory stop retains the accepted recording instead of losing it");
    check(session.last_error().find(L"memory limit") != std::wstring::npos, "automatic memory stop explains its reason");

    settings.maxRecordingBytes = 64 * 1024;
    session.start_synthetic(settings, 24, 16);
    std::this_thread::sleep_for(std::chrono::milliseconds(70));
    session.stop();
    check(session.state() == gifler::record::RecorderState::Completed && session.last_error().empty(),
          "recording can restart cleanly after a memory-limit stop");
}

void disk_recording_tests() {
    std::shared_ptr<const gifler::core::FramePixelSource> savedPixels;
    std::filesystem::path temporaryPath;
    const std::vector<std::byte> raw(4096, std::byte{37});
    {
        gifler::record::DiskFrameSpool spool;
        temporaryPath = spool.path();
        savedPixels = spool.append(raw);
        check(spool.written_bytes() > 0 && spool.written_bytes() < raw.size(), "recording spool compresses frames losslessly");
        std::vector<std::byte> decoded;
        savedPixels->read(decoded);
        check(decoded == raw, "compressed frame reads back byte-for-byte");
    }
    check(std::filesystem::exists(temporaryPath), "editor/export references keep temporary recording storage alive");
    std::vector<std::byte> decoded;
    savedPixels->read(decoded);
    check(decoded == raw, "frame remains readable after its recording spool owner is released");
    savedPixels.reset();
    check(!std::filesystem::exists(temporaryPath), "last frame reference cleans up temporary recording storage");

    gifler::record::DuplicateFrameCoalescer limited(4096);
    limited.set_pixel_retainer([spool = gifler::record::DiskFrameSpool(768)](auto& frame) mutable {
        frame.storedPixels = spool.append(frame.pixels);
        std::vector<std::byte>().swap(frame.pixels);
    });
    bool diskLimit = false;
    std::uint32_t random = 0x12345678;
    for (int i = 0; i < 4; ++i) {
        auto frame = make_frame(64, 1, 0);
        for (auto& pixel : frame.pixels) {
            random ^= random << 13; random ^= random >> 17; random ^= random << 5;
            pixel = static_cast<std::byte>(random & 255);
        }
        frame.durationTicks = 100 + i;
        try { check(limited.push(std::move(frame)), "disk-backed frames fit their resident metadata budget"); }
        catch (const gifler::record::RecordingDiskLimit&) { diskLimit = true; }
    }
    std::vector<gifler::core::BgraFrame> recovered;
    limited.finish_into(recovered);
    check(diskLimit && recovered.size() == 3, "disk storage limit preserves every previously accepted frame");
    for (const auto& frame : recovered) {
        const gifler::core::FramePixelView pixels(frame);
        check(frame.pixels.capacity() == 0 && pixels.size() == 256, "incompressible frames spill to disk without retaining raw pixel buffers");
    }

    gifler::record::DuplicateFrameCoalescer longRecording(32 * 1024);
    longRecording.set_pixel_retainer([spool = gifler::record::DiskFrameSpool()](auto& frame) mutable {
        frame.storedPixels = spool.append(frame.pixels);
        std::vector<std::byte>().swap(frame.pixels);
    });
    PROCESS_MEMORY_COUNTERS_EX before{}, current{};
    before.cb = sizeof(before);
    current.cb = sizeof(current);
    bool memoryCountersOk = GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&before), sizeof(before)) != FALSE;
    SIZE_T peakPrivate = before.PrivateUsage;
    for (int i = 0; i < 80; ++i) {
        auto frame = make_frame(1920, 1080, 64);
        memoryCountersOk = GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&current), sizeof(current)) && memoryCountersOk;
        peakPrivate = std::max(peakPrivate, current.PrivateUsage);
        frame.pixels.front() = static_cast<std::byte>(i);
        frame.durationTicks = 10'000'000 / 30;
        check(longRecording.push(std::move(frame)), "1080p recording continues beyond the former 512 MiB raw-frame limit");
        check(longRecording.retained_bytes() <= 32 * 1024, "long recording retains bounded frame metadata in memory");
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&current), sizeof(current)))
            peakPrivate = std::max(peakPrivate, current.PrivateUsage);
        else memoryCountersOk = false;
    }
    gifler::record::InMemoryFrameStore store;
    longRecording.finish_into(store.frames());
    check(store.frame_count() == 80 && store.total_pixel_bytes() > 512ull * 1024 * 1024,
          "more than 512 MiB of lossless recording data remains available to export");
    check(memoryCountersOk && peakPrivate < before.PrivateUsage + 128ull * 1024 * 1024, "disk-backed 1080p recording does not grow RAM with the full clip");
    std::cout << "1080p storage regression: " << store.total_pixel_bytes() / (1024 * 1024)
              << " MiB raw retained on disk; process private-memory growth "
              << (peakPrivate - before.PrivateUsage) / (1024 * 1024) << " MiB.\n";
    const gifler::core::FramePixelView finalPixels(store.frames().back());
    check(finalPixels.data()[0] == std::byte{79} && finalPixels.data()[1] == std::byte{64},
          "final frame beyond the previous recording limit is preserved exactly");

    gifler::record::RecorderSession session;
    gifler::record::RecorderSettings settings;
    settings.fps = 120;
    settings.maxRecordingBytes = 64 * 1024;
    session.start_synthetic(settings, 128, 72);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    check(session.state() == gifler::record::RecorderState::Recording, "disk-backed session keeps recording instead of stopping at its raw-frame memory budget");
    session.stop();
    check(session.state() == gifler::record::RecorderState::Completed && session.frame_store().total_pixel_bytes() > settings.maxRecordingBytes,
          "normal Stop finalizes a recording larger than the resident memory budget");
    settings.maxRecordingDiskBytes = 1024;
    session.start_synthetic(settings, 128, 72);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (session.state() == gifler::record::RecorderState::Recording && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    session.stop();
    check(session.state() == gifler::record::RecorderState::DiskLimitReached && session.frame_store().frame_count() > 0,
          "actual disk limits stop gracefully and keep the captured clip");
}

void playback_timeline_tests() {
    auto first = make_timed_frame(2, 2, 0, 2'000'000);
    auto second = make_timed_frame(2, 2, 0, 1'000'000);
    auto third = make_timed_frame(2, 2, 0, 7'000'000);
    const gifler::core::PlaybackTimeline timeline({first, second, third}, 30);
    check(timeline.frame_at(0) == 0 && timeline.frame_at(1'999'999) == 0 && timeline.frame_at(2'000'000) == 1,
          "preview respects each frame's actual duration");
    check(timeline.frame_at(4'000'000) == 2 && timeline.frame_at(10'000'000) == 0 && timeline.frame_at(33'000'000) == 2,
          "preview catches up after delayed timers and loops without timing drift");
    check(timeline.frame_start(2) == 3'000'000 && timeline.duration_ticks() == 10'000'000,
          "preview seeking uses accumulated clip timing");

    first.durationTicks = second.durationTicks = 10'000'000;
    first.timestampTicks = 0; second.timestampTicks = 30'000'000;
    gifler::core::AudioRecording audio;
    audio.sampleRate = 10; audio.blockAlign = 1;
    for (int i = 0; i < 50; ++i) audio.samples.push_back(static_cast<std::byte>(i));
    gifler::core::AudioSampleTimeline samples({first, second}, audio.sampleRate);
    std::vector<std::byte> output(10);
    samples.read(audio, 8, output, true);
    check(output == std::vector<std::byte>({std::byte{8}, std::byte{9}, std::byte{30}, std::byte{31}, std::byte{32},
        std::byte{33}, std::byte{34}, std::byte{35}, std::byte{36}, std::byte{37}}),
        "audio preview skips deleted video ranges rather than playing the unedited recording");
    output.resize(6);
    samples.read(audio, 18, output, true);
    check(output == std::vector<std::byte>({std::byte{38}, std::byte{39}, std::byte{0}, std::byte{1}, std::byte{2}, std::byte{3}}),
        "audio loops at the same boundary as video");
    audio.samples.resize(31);
    output.resize(4);
    samples.read(audio, 10, output, false);
    check(output == std::vector<std::byte>({std::byte{30}, std::byte{0}, std::byte{0}, std::byte{0}}),
        "missing captured audio is padded with silence without reading past its buffer");
}

void cursor_alpha_tests() {
    auto frame = make_frame(3, 2, 96);
    const auto before = frame.pixels;
    gifler::core::force_opaque_alpha(frame);
    for (std::size_t i = 0; i < frame.pixels.size(); ++i) {
        check(frame.pixels[i] == (i % 4 == 3 ? std::byte{255} : before[i]), "alpha normalization preserves every BGR channel");
    }

    std::array<unsigned char, 128> andMask, xorMask{};
    andMask.fill(255);
    for (int y = 4; y < 28; ++y) for (int x = 12; x < 20; ++x) {
        andMask[y * 4 + x / 8] &= static_cast<unsigned char>(~(0x80u >> (x % 8)));
    }
    const auto monochrome = CreateCursor(GetModuleHandleW(nullptr), 0, 0, 32, 32, andMask.data(), xorMask.data());
    check(monochrome != nullptr, "monochrome cursor fixture is created");
    if (!monochrome) return;
    for (const auto cursor : {monochrome, LoadCursorW(nullptr, IDC_IBEAM), LoadCursorW(nullptr, IDC_CROSS), LoadCursorW(nullptr, IDC_ARROW)}) {
        auto rendered = make_frame(64, 64, 96);
        gifler::core::force_opaque_alpha(rendered);
        check(gifler::win32::draw_cursor_opaque(rendered, cursor, {8, 8}, {32, 32}), "real GDI cursor composition succeeds");
        bool changed = false;
        for (std::size_t i = 0; i < rendered.pixels.size(); i += 4) {
            check(rendered.pixels[i + 3] == std::byte{255}, "cursor composition never creates transparent desktop pixels");
            changed = changed || rendered.pixels[i] != std::byte{96};
        }
        check(changed, "opaque normalization keeps the cursor's visible BGR pixels");
        check(rendered.pixels.front() == std::byte{96}, "cursor composition preserves pixels outside its bounds");
    }
    for (const auto position : {gifler::core::PixelPoint{-10, -10}, gifler::core::PixelPoint{55, 55}}) {
        auto clipped = make_frame(64, 64, 96);
        check(gifler::win32::draw_cursor_opaque(clipped, monochrome, position, {32, 32}), "cursor composition clips at frame edges");
        for (std::size_t i = 3; i < clipped.pixels.size(); i += 4) {
            check(clipped.pixels[i] == std::byte{255}, "clipped cursor preserves opaque alpha");
        }
    }
    DestroyCursor(monochrome);
    auto malformed = make_frame(64, 64, 96);
    malformed.pixels.pop_back();
    check(!gifler::win32::draw_cursor_opaque(malformed, LoadCursorW(nullptr, IDC_ARROW), {8, 8}, {32, 32}),
          "cursor composition rejects truncated pixel buffers");
}

void recording_pause_tests() {
    using namespace gifler::record;
    RecordingTimeline timeline;
    const auto ms = [](int value) { return value * 10'000LL; };
    std::vector<int> audio;
    std::size_t pauses = 0;
    const auto packet = [&](int first, int count) {
        timeline.visit_audio(first, count, 1000, pauses,
            [&](auto end) { if (end < static_cast<std::int64_t>(audio.size())) audio.resize(static_cast<std::size_t>(end)); },
            [&](auto source, auto destination, auto length) {
                const auto offset = static_cast<std::size_t>(destination);
                audio.resize(std::max(audio.size(), offset + static_cast<std::size_t>(length)));
                for (std::int64_t i = 0; i < length; ++i) audio[offset + i] = first + static_cast<int>(source + i);
            });
    };
    packet(-2, 7);
    timeline.pause(ms(3));
    packet(5, 4);
    check(audio == std::vector<int>{0, 1, 2}, "pause removes queued samples past its boundary");
    check(!timeline.position(ms(8)).active && timeline.position(ms(8)).ticks == ms(3), "paused video clock is frozen");
    timeline.resume(ms(9));
    packet(8, 5);
    check(audio == std::vector<int>{0, 1, 2, 9, 10, 11, 12}, "resume copies only the active portion of a boundary packet");
    timeline.pause(ms(13));
    timeline.resume(ms(17));
    packet(13, 7);
    timeline.stop(ms(19));
    packet(0, 0);
    check(audio == std::vector<int>{0, 1, 2, 9, 10, 11, 12, 17, 18}, "multiple pauses and stop preserve contiguous audio");
    check(timeline.position(ms(99)).ticks == ms(9), "video and audio remove the same paused time");

    RecorderSession session;
    RecorderSettings settings;
    settings.fps = 60;
    const auto wait_for_frames = [&](std::size_t minimum) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (session.captured_frames() < minimum && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return session.captured_frames() >= minimum;
    };
    check(!session.pause() && !session.resume(), "idle recorder ignores pause and resume");
    session.start_synthetic(settings, 64, 48);
    check(wait_for_frames(3) && session.pause() && !session.pause(), "recording can pause once");
    const auto before = session.captured_frames();
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    check(session.state() == RecorderState::Paused && session.captured_frames() == before, "capture produces no frames while paused");
    check(session.resume() && !session.resume() && wait_for_frames(before + 3), "resume appends new frames in the same session");
    check(session.pause(), "recording can pause again");
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    session.stop();
    const auto& frames = session.frame_store().frames();
    check(session.state() == RecorderState::Completed && frames.size() >= 6 && !session.resume(),
          "Stop while paused finalizes both segments");
    std::int64_t elapsed = 0;
    for (const auto& frame : frames) {
        check(frame.timestampTicks == elapsed, "resumed video has no timestamp gap");
        elapsed += frame.durationTicks;
    }
    check(elapsed > 0 && elapsed < ms(450), "saved clip excludes both paused intervals");
}

void audio_packet_timeline_tests() {
    for (const auto rate : {44100, 48000}) {
        gifler::record::AudioPacketTimeline timeline;
        const auto frames = static_cast<std::uint32_t>(rate / 100);
        const auto initial = rate / 4;
        for (std::uint32_t i = 0; i < 300; ++i) {
            const auto expected = initial + static_cast<std::int64_t>(i) * frames;
            const auto jitter = i == 0 ? 0 : (i % 2 ? 928 : -25);
            check(timeline.place(7000 + static_cast<std::uint64_t>(i) * frames, frames,
                                 expected + jitter, true) == expected,
                  "audio remains sample-continuous despite QPC jitter");
        }
        const auto expected = initial + static_cast<std::int64_t>(302) * frames;
        check(timeline.place(7000 + 302ull * frames, frames, expected, true) == expected,
              "real missing device frames preserve their silence interval");
        check(timeline.place(0, frames, 0, false) == expected + frames,
              "invalid timestamps append instead of using arrival jitter");
        check(timeline.place(900000, frames, 0, true) == expected + 2 * frames,
              "valid timestamps resume continuously after an invalid packet");
        check(timeline.place(0, frames, 0, true) == expected + 3 * frames,
              "device position reset never overwrites earlier samples");
    }
    gifler::record::AudioPacketTimeline preroll;
    check(preroll.place(0, 480, -240, true) == -240, "pre-epoch samples retain their position for trimming");
    check(preroll.place(480, 480, 999, true) == 240, "pre-roll trimming does not shift later packets");
}

void audio_wave_tests() {
    gifler::core::AudioRecording audio;
    WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 1000, 2000, 2, 16, 0};
    const auto* data = reinterpret_cast<const std::byte*>(&format);
    audio.waveFormat.assign(data, data + sizeof(format));
    audio.sampleRate = 1000;
    audio.blockAlign = 2;
    audio.samples.resize(4000);
    for (int i = 0; i < 2000; ++i) {
        const auto value = static_cast<std::int16_t>(i);
        std::memcpy(audio.samples.data() + i * 2, &value, 2);
    }
    auto first = make_timed_frame(2, 2, 0, 5'000'000);
    first.timestampTicks = 10'000'000;
    auto second = first;
    second.timestampTicks = 0;
    const auto path = std::filesystem::temp_directory_path() / L"gifler_audio_timeline_test.wav";
    gifler::exporting::write_audio_wave(path, audio, {first, second});
    std::ifstream input(path, std::ios::binary);
    const auto header = 28 + sizeof(format);
    input.seekg(header);
    std::int16_t sample = 0;
    input.read(reinterpret_cast<char*>(&sample), 2);
    check(sample == 1000, "audio follows edited frame timestamp");
    input.seekg(header + 1000);
    input.read(reinterpret_cast<char*>(&sample), 2);
    check(sample == 0, "audio splices selected frame intervals in timeline order");
    input.close();
    check(std::filesystem::file_size(path) == header + 2000, "audio duration matches selected video duration");
    std::filesystem::remove(path);
}

void audio_level_tests() {
    using namespace gifler::core;
    check(device_audio_gain(L"A", L"A", 18) == 18 && device_audio_gain(L"B", L"A", 18) == 1 &&
          device_audio_gain(L"", L"", 18) == 1 && device_audio_gain(L"A", L"A", 100) == 1,
          "audio calibration applies only to its device and rejects unsafe gain");
    AudioRecording audio;
    const WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 1, 1000, 4000, 4, 32, 0};
    const auto* fmt = reinterpret_cast<const std::byte*>(&format);
    audio.waveFormat.assign(fmt, fmt + sizeof(format));
    audio.sampleRate = 1000;
    audio.blockAlign = 4;
    audio.levelGain = 18;
    audio.samples.resize(4000);
    for (std::size_t i = 0; i < 1000; ++i) {
        const auto value = static_cast<float>(0.2 / audio.levelGain * std::sin(i * 6.283185307179586 * 50 / 1000));
        std::memcpy(audio.samples.data() + i * 4, &value, 4);
    }
    const auto original = audio.samples;
    const std::vector<BgraFrame> frames{make_timed_frame(2, 2, 0, 10'000'000)};
    AudioSampleTimeline timeline(frames, audio.sampleRate);
    std::vector<std::byte> preview(audio.samples.size());
    timeline.read(audio, 0, preview, false);
    double squares = 0;
    for (std::size_t i = 0; i < 1000; ++i) {
        float value = 0;
        std::memcpy(&value, preview.data() + i * 4, 4);
        squares += value * value;
    }
    check(std::abs(std::sqrt(squares / 1000) - 0.2 / std::sqrt(2.0)) < 0.00001,
          "calibrated preview restores the reference RMS rather than normalizing arbitrary peaks");
    const auto path = std::filesystem::temp_directory_path() / L"gifler_audio_level_test.wav";
    gifler::exporting::write_audio_wave(path, audio, frames);
    std::ifstream input(path, std::ios::binary);
    input.seekg(28 + sizeof(format));
    std::vector<std::byte> exported(preview.size());
    input.read(reinterpret_cast<char*>(exported.data()), static_cast<std::streamsize>(exported.size()));
    check(input.good() && exported == preview && audio.samples == original,
          "WAV export and preview apply identical gain once without changing original samples");
    input.close();
    std::filesystem::remove(path);
    float clipping[]{0.5f, -0.5f};
    auto clippingBytes = std::as_writable_bytes(std::span(clipping));
    apply_audio_gain(clippingBytes, audio);
    check(clipping[0] == 1 && clipping[1] == -1, "calibration cannot overflow or wrap loud float samples");
    for (const auto bits : {16, 24, 32}) {
        AudioRecording pcm;
        const auto bytes = static_cast<std::uint16_t>(bits / 8);
        const WAVEFORMATEX pcmFormat{WAVE_FORMAT_PCM, 1, 1000, 1000u * bytes, bytes, static_cast<WORD>(bits), 0};
        const auto* raw = reinterpret_cast<const std::byte*>(&pcmFormat);
        pcm.waveFormat.assign(raw, raw + sizeof(pcmFormat));
        pcm.levelGain = 2;
        pcm.samples.resize(bytes * 2);
        const std::int32_t positive = 100, negative = -100;
        std::memcpy(pcm.samples.data(), &positive, bytes);
        std::memcpy(pcm.samples.data() + bytes, &negative, bytes);
        apply_audio_gain(pcm.samples, pcm);
        const auto sampleFormat = audio_sample_format(pcm);
        const auto expected = 200.0 / std::pow(2.0, bits - 1);
        check(sampleFormat && read_audio_sample(pcm.samples.data(), *sampleFormat) == expected &&
              read_audio_sample(pcm.samples.data() + bytes, *sampleFormat) == -expected,
              "integer PCM calibration preserves sample signs and bit depth");
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "--calibrate-audio") {
        const auto result = gifler::record::calibrate_loopback_level();
        if (!result.success) { std::wcout << result.error << L"\n"; return 1; }
        std::cout << "Measured audio correction=" << 20 * std::log10(result.gain) << " dB; gain=" << result.gain << "\n";
        if (argc == 3 && std::string(argv[2]) == "--save") {
            auto settings = gifler::core::load_settings_or_defaults(gifler::core::default_settings_path());
            settings.audioCalibrationDevice = gifler::win32::wide_to_utf8(result.deviceId);
            settings.audioLevelGain = result.gain;
            gifler::core::save_settings_best_effort(gifler::core::default_settings_path(), settings);
            std::cout << "Saved device-specific recording calibration; other settings preserved.\n";
        }
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "--audio-level-probe") {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
        struct ComGuard { ~ComGuard() { CoUninitialize(); } } comGuard;
        gifler::core::AudioRecording source;
        WAVEFORMATEX format{WAVE_FORMAT_IEEE_FLOAT, 2, 44100, 352800, 8, 32, 0};
        const auto* fmt = reinterpret_cast<const std::byte*>(&format);
        source.waveFormat.assign(fmt, fmt + sizeof(format));
        source.sampleRate = format.nSamplesPerSec;
        source.blockAlign = format.nBlockAlign;
        source.samples.resize(source.sampleRate * source.blockAlign);
        constexpr double amplitude = 0.02;
        constexpr double frequency = 997;
        constexpr double tau = 6.283185307179586;
        for (std::size_t sample = 0; sample < source.sampleRate; ++sample) {
            const auto value = static_cast<float>(amplitude * std::sin(tau * frequency * sample / source.sampleRate));
            std::memcpy(source.samples.data() + sample * 8, &value, 4);
            std::memcpy(source.samples.data() + sample * 8 + 4, &value, 4);
        }
        gifler::record::LoopbackAudio capture;
        bool calibrated = false, control = false;
        for (int i = 2; i < argc; ++i) {
            calibrated = calibrated || std::string(argv[i]) == "--calibrated";
            control = control || std::string(argv[i]) == "--control";
        }
        const auto settings = gifler::core::load_settings_or_defaults(gifler::core::default_settings_path());
        capture.start(gifler::record::clock_100ns(), calibrated ? gifler::win32::utf8_to_wide(settings.audioCalibrationDevice) : L"",
                      calibrated ? settings.audioLevelGain : 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const std::vector<gifler::core::BgraFrame> frames{make_timed_frame(2, 2, 0, 10'000'000)};
        gifler::win32::AudioPreviewPlayer player;
        player.set_volume(100);
        if (!control && !player.start(source, frames, 0)) return 1;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        using Microsoft::WRL::ComPtr;
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> endpoint;
        ComPtr<IAudioSessionManager2> sessions;
        ComPtr<ISimpleAudioVolume> volume;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) &&
            SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint)) &&
            SUCCEEDED(endpoint->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                reinterpret_cast<void**>(sessions.GetAddressOf()))) &&
            SUCCEEDED(sessions->GetSimpleAudioVolume(nullptr, 0, &volume))) {
            float scalar = 0;
            BOOL muted = FALSE;
            volume->GetMasterVolume(&scalar);
            volume->GetMute(&muted);
            std::cout << "Preview Windows session volume=" << scalar << " mute=" << muted << "\n";
        }
        if (control) {
            ComPtr<IAudioClient> client;
            ComPtr<IAudioRenderClient> render;
            const auto require = [](HRESULT result) { if (FAILED(result)) throw result; };
            try {
                require(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                    reinterpret_cast<void**>(client.GetAddressOf())));
                require(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                    AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                    400'000, 0, &format, nullptr));
                require(client->GetService(IID_PPV_ARGS(&render)));
                ComPtr<IAudioMeterInformation> meter;
                require(endpoint->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr,
                    reinterpret_cast<void**>(meter.GetAddressOf())));
                float meterPeak = 0;
                ComPtr<ISimpleAudioVolume> controlVolume;
                require(client->GetService(IID_PPV_ARGS(&controlVolume)));
                float scalar = 0;
                require(controlVolume->GetMasterVolume(&scalar));
                std::cout << "Actual control render session volume=" << scalar << "\n";
                ComPtr<IAudioStreamVolume> streamVolume;
                require(client->GetService(IID_PPV_ARGS(&streamVolume)));
                float gains[2]{};
                require(streamVolume->GetAllVolumes(2, gains));
                std::cout << "Control stream gains=" << gains[0] << "," << gains[1] << "\n";
                ComPtr<IChannelAudioVolume> channelVolume;
                require(client->GetService(IID_PPV_ARGS(&channelVolume)));
                require(channelVolume->GetAllVolumes(2, gains));
                std::cout << "Control session channel gains=" << gains[0] << "," << gains[1] << "\n";
                ComPtr<IAudioSessionControl2> session;
                ComPtr<IAudioSessionControl> sessionBase;
                require(client->GetService(IID_PPV_ARGS(&sessionBase)));
                require(sessionBase.As(&session));
                std::cout << "Disable automatic ducking=" << std::hex << session->SetDuckingPreference(TRUE) << std::dec << "\n";
                UINT32 capacity = 0;
                require(client->GetBufferSize(&capacity));
                std::size_t emitted = 0;
                bool started = false;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);
                while (std::chrono::steady_clock::now() < deadline) {
                    float value = 0;
                    require(meter->GetPeakValue(&value));
                    meterPeak = std::max(meterPeak, value);
                    UINT32 padding = 0;
                    require(client->GetCurrentPadding(&padding));
                    const auto count = capacity - std::min(capacity, padding);
                    if (count) {
                        BYTE* output = nullptr;
                        require(render->GetBuffer(count, &output));
                        for (std::size_t i = 0; i < count; ++i)
                            std::memcpy(output + i * 8, source.samples.data() + ((emitted + i) % source.sampleRate) * 8, 8);
                        require(render->ReleaseBuffer(count, 0));
                        emitted += count;
                    }
                    if (!started) { require(client->Start()); started = true; }
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                client->Stop();
                std::cout << "Endpoint engine peak=" << meterPeak << "\n";
            } catch (HRESULT result) {
                std::cout << "Control render failed: " << std::hex << result << "\n";
                return 1;
            }
        } else std::this_thread::sleep_for(std::chrono::milliseconds(800));
        player.stop();
        capture.stop();
        auto recorded = capture.recording();
        std::cout << "Recording correction=" << 20 * std::log10(recorded.levelGain) << " dB\n";
        gifler::core::apply_audio_gain(recorded.samples, recorded);
        recorded.levelGain = 1;
        if (!player.error().empty() || !capture.error().empty() || recorded.waveFormat.size() < sizeof(WAVEFORMATEX)) {
            std::wcout << L"Playback: " << player.error() << L" Capture: " << capture.error() << L"\n";
            return 1;
        }
        WAVEFORMATEX recordedFormat{};
        std::memcpy(&recordedFormat, recorded.waveFormat.data(), sizeof(recordedFormat));
        if (recordedFormat.wBitsPerSample != 32 || recorded.blockAlign != recordedFormat.nChannels * 4) return 1;
        const auto window = recorded.sampleRate / 5;
        const auto total = recorded.samples.size() / recorded.blockAlign;
        double peak = 0, squares = 0;
        for (std::size_t sample = 0; sample < total; ++sample) {
            float value = 0;
            std::memcpy(&value, recorded.samples.data() + sample * recorded.blockAlign, sizeof(value));
            peak = std::max(peak, std::abs(static_cast<double>(value)));
            squares += value * value;
        }
        std::cout << "Capture peak=" << peak << " RMS=" << std::sqrt(squares / std::max<std::size_t>(1, total))
                  << " format=" << recordedFormat.wFormatTag << "\n";
        double measured = 0;
        for (std::size_t start = 0; start + window <= total; start += window / 2) {
            double sine = 0, cosine = 0;
            for (std::size_t i = 0; i < window; ++i) {
                float value = 0;
                std::memcpy(&value, recorded.samples.data() + (start + i) * recorded.blockAlign, sizeof(value));
                const auto phase = tau * frequency * i / recorded.sampleRate;
                sine += value * std::sin(phase);
                cosine += value * std::cos(phase);
            }
            measured = std::max(measured, 2 * std::hypot(sine, cosine) / window);
        }
        const auto difference = 20 * std::log10(std::max(1e-12, measured) / amplitude);
        double best = 0;
        int bestHz = 0;
        if (total >= window * 2) for (int hz = 900; hz <= 1100; ++hz) {
            double sine = 0, cosine = 0;
            for (std::size_t i = 0; i < window; ++i) {
                float value = 0;
                std::memcpy(&value, recorded.samples.data() + (window + i) * recorded.blockAlign, sizeof(value));
                const auto phase = tau * hz * i / recorded.sampleRate;
                sine += value * std::sin(phase); cosine += value * std::cos(phase);
            }
            const auto level = 2 * std::hypot(sine, cosine) / window;
            if (level > best) { best = level; bestHz = hz; }
        }
        std::cout << "Nearby spectral maximum=" << best << " at " << bestHz << " Hz\n";
        std::cout << "997 Hz quiet-tone round trip: source=" << amplitude << " captured=" << measured
                  << " difference=" << difference << " dB; " << recorded.sampleRate << " Hz, "
                  << recordedFormat.nChannels << " channels.\n";
        return std::abs(difference) < 1 ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--audio-playback-probe") {
        gifler::record::LoopbackAudio capture;
        capture.start(gifler::record::clock_100ns());
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        capture.stop();
        auto audio = capture.recording();
        if (!audio.sampleRate || !capture.error().empty()) return 1;
        // Exercise the real recorded format and hardware clock without sounding a test tone.
        std::fill(audio.samples.begin(), audio.samples.end(), std::byte{});
        const std::vector<gifler::core::BgraFrame> frames{make_timed_frame(2, 2, 0, 10'000'000)};
        gifler::win32::AudioPreviewPlayer player;
        player.set_volume(0);
        if (!player.start(audio, frames, 0)) return 1;
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto first = player.position_ticks();
        player.set_volume(35);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        player.set_volume(100);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        player.set_volume(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto last = player.position_ticks();
        player.stop();
        bool ok = first && last && *first > 0 && *last > *first && !player.position_ticks() && player.error().empty();
        ok = player.start(audio, frames, 5'000'000) && ok;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const auto resumed = player.position_ticks();
        player.stop();
        ok = resumed && *resumed > 5'000'000 && player.error().empty() && ok;

        gifler::record::RecordingTimeline recordingTimeline;
        const auto epoch = gifler::record::clock_100ns();
        const auto wall = [&] { return gifler::record::clock_100ns() - epoch; };
        capture.start(epoch, {}, 1, &recordingTimeline);
        ok = player.start(audio, frames, 0) && ok;
        std::this_thread::sleep_for(std::chrono::milliseconds(220));
        recordingTimeline.pause(wall());
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        recordingTimeline.resume(wall());
        std::this_thread::sleep_for(std::chrono::milliseconds(220));
        recordingTimeline.pause(wall());
        const auto end = wall();
        recordingTimeline.stop(end);
        capture.stop();
        player.stop();
        const auto& captured = capture.recording();
        const auto expected = recordingTimeline.position(end).ticks * captured.sampleRate / 10'000'000;
        const auto samples = captured.blockAlign ? static_cast<std::int64_t>(captured.samples.size() / captured.blockAlign) : 0;
        const bool audioPauseOk = capture.error().empty() && expected > 0 &&
                                  samples <= expected + 1 && samples >= expected - captured.sampleRate / 10;
        std::cout << "WASAPI recording pause: " << samples << " samples retained, " << expected
                  << " expected from active time.\n";
        ok = ok && audioPauseOk;
        std::wcout << (ok ? L"WASAPI preview and recording pause checks passed.\n"
                         : L"WASAPI preview FAILED: " + player.error() + L"\n");
        return ok ? 0 : 1;
    }
    if (argc == 3 && std::string(argv[1]) == "--audio-wave-probe") {
        gifler::record::LoopbackAudio audio;
        audio.start(gifler::record::clock_100ns());
        std::this_thread::sleep_for(std::chrono::seconds(4));
        audio.stop();
        if (!audio.error().empty() || audio.recording().samples.empty()) return 1;
        gifler::exporting::write_audio_wave(argv[2], audio.recording(),
            {make_timed_frame(2, 2, 0, 40'000'000)});
        std::cout << "Captured " << audio.recording().samples.size() << " bytes\n";
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--audio-probe") {
        gifler::record::LoopbackAudio audio;
        audio.start(gifler::record::clock_100ns());
        std::this_thread::sleep_for(std::chrono::seconds(1));
        audio.stop();
        std::wcout << L"WASAPI loopback: " << audio.recording().sampleRate << L" Hz, "
                   << audio.recording().samples.size() << L" bytes, " << audio.error() << L"\n";
        return audio.recording().sampleRate && audio.error().empty() ? 0 : 1;
    }
    geometry_tests();
    aspect_ratio_tests();
    frame_differ_tests();
    planner_tests();
    settings_tests();
    command_builder_tests();
    gif_exporter_tests();
    video_exporter_tests();
    load_recording_tests();
    editor_model_tests();
    bounded_queue_tests();
    duplicate_coalescer_tests();
    frame_store_tests();
    recorder_session_tests();
    disk_recording_tests();
    playback_timeline_tests();
    cursor_alpha_tests();
    audio_wave_tests();
    audio_level_tests();
    audio_packet_timeline_tests();
    recording_pause_tests();

    if (failures != 0) {
        std::cerr << failures << " test failure(s).\n";
        return EXIT_FAILURE;
    }
    std::cout << "All gifler_tests passed.\n";
    return EXIT_SUCCESS;
}
