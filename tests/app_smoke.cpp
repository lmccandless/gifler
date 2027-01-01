#include "gifler_app/MainWindow.h"
#include "gifler_core/AspectRatio.h"
#include "gifler_editor/EditorWindow.h"
#include "gifler_win32/WindowRegion.h"
#include "gifler_win32/WicImageWriter.h"
#include "gifler_record/DiskFrameSpool.h"
#include <CommCtrl.h>
#include <ShlObj.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <chrono>
#include <iostream>
#include <cstring>
#include <atomic>
#include <cstdlib>

namespace gifler::app {
struct MainWindowTestAccess {
    static bool screenshot_test(MainWindow& app, const std::filesystem::path& directory,
                                gifler::core::PixelRect expected, COLORREF color) {
        const auto capture = [&] {
            app.start_screenshot(directory / L"screenshots");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (app.screenshotThread_.joinable() && std::chrono::steady_clock::now() < deadline) {
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return !app.screenshotThread_.joinable() && app.screenshotNoticeVisible_ &&
                   IsWindowEnabled(GetDlgItem(app.hwnd_, MainWindow::ScreenshotNotice)) &&
                   app.latestScreenshot_.extension() == L".png";
        };
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::OutputCustom + 100, 0);
        app.preparedMediaPath_ = L"previous.gif";
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::OutputCustom + 50, 0);
        if (!app.preparedMediaPath_.empty() || app.make_gif_request({}).outputPercent != 50 ||
            app.make_video_request({}).width != (app.active_frames().front().width + 1) / 2 ||
            !(GetMenuState(app.outputMenu_, MainWindow::OutputCustom + 50, MF_BYCOMMAND) & MF_CHECKED)) return false;
        expected.width = (expected.width + 1) / 2;
        expected.height = (expected.height + 1) / 2;
        if (!capture()) return false;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::OutputCustom + 100, 0);
        if (app.make_video_request({}).width != app.active_frames().front().width) return false;
        const auto first = app.latestScreenshot_;
        if (!capture() || first == app.latestScreenshot_ || !std::filesystem::exists(first)) return false;

        const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(com) && com != RPC_E_CHANGED_MODE) return false;
        struct ComGuard { bool initialized; ~ComGuard() { if (initialized) CoUninitialize(); } } guard{SUCCEEDED(com)};
        using Microsoft::WRL::ComPtr;
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateDecoderFromFilename(first.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame)) ||
            FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                         nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
        UINT width = 0, height = 0;
        WICRect center{expected.width / 2, expected.height / 2, 1, 1};
        BYTE pixel[4]{};
        const bool pixelsOk = SUCCEEDED(frame->GetSize(&width, &height)) &&
                              width == static_cast<UINT>(expected.width) && height == static_cast<UINT>(expected.height) &&
                              SUCCEEDED(converter->CopyPixels(&center, 4, 4, pixel)) &&
                              RGB(pixel[2], pixel[1], pixel[0]) == color && pixel[3] == 255;
        app.layout_chrome(app.scaled(120), app.scaled(65));
        const bool compactOk = app.screenshotNoticeCompact_ &&
            (GetWindowLongPtrW(GetDlgItem(app.hwnd_, MainWindow::ScreenshotNotice), GWL_STYLE) & WS_VISIBLE);
        SendMessageW(app.hwnd_, WM_TIMER, 3003, 0);
        const bool dismissed = !app.screenshotNoticeVisible_ &&
            !(GetMenuState(app.commandMenu_, MainWindow::RevealScreenshot, MF_BYCOMMAND) & MF_GRAYED);
        const bool ok = pixelsOk && compactOk && dismissed;
        std::cout << (ok ? "Screenshot PNG dimensions, pixels, unique names, and header controls passed.\n"
                         : "Screenshot PNG or header verification failed.\n");
        return ok;
    }

    static bool video_drop_test(MainWindow& app, const std::filesystem::path& source,
                                const std::filesystem::path& directory) {
        if (!(GetWindowLongPtrW(app.hwnd_, GWL_EXSTYLE) & WS_EX_ACCEPTFILES)) return false;
        const auto path = std::filesystem::absolute(source).wstring();
        const auto drop = GlobalAlloc(GHND, sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t));
        if (!drop) return false;
        const auto data = static_cast<DROPFILES*>(GlobalLock(drop));
        if (!data) {
            GlobalFree(drop);
            return false;
        }
        data->pFiles = sizeof(DROPFILES);
        data->fWide = TRUE;
        std::memcpy(data + 1, path.c_str(), (path.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(drop);
        const auto priorFormat = app.selectedExportFormat_;
        const auto priorTarget = app.settings_.target.displayTargetMb;
        const auto pump = [&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
            while (app.saving_ && std::chrono::steady_clock::now() < deadline) {
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return !app.saving_;
        };
        SendMessageW(app.hwnd_, WM_DROPFILES, reinterpret_cast<WPARAM>(drop), 0);
        if (!app.importing_ || !IsWindowEnabled(app.hwnd_) || !pump()) return false;
        const auto frameCount = app.active_frames().size();
        if (frameCount < 2 || app.importedSource_ != path || !app.previewMode_ ||
            app.recorder_.state() != gifler::record::RecorderState::Completed ||
            !app.active_frames().front().storedPixels || app.active_frames().front().durationTicks <= 0 ||
            !IsWindowEnabled(GetDlgItem(app.hwnd_, MainWindow::PlayButton)) ||
            !IsWindowEnabled(GetDlgItem(app.hwnd_, MainWindow::SaveButton)) ||
            !IsWindowEnabled(GetDlgItem(app.hwnd_, MainWindow::CopyGifButton)) ||
            app.selectedExportFormat_ != priorFormat || app.settings_.target.displayTargetMb != priorTarget) return false;
        const auto revision = app.recordingRevision_;
        app.start_import(directory / L"missing.mp4");
        if (!pump() || app.recordingRevision_ != revision || app.active_frames().size() != frameCount) return false;
        app.start_import(source);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::SaveButton, 0);
        if (!pump() || !app.cancelExport_ || app.recordingRevision_ != revision || app.active_frames().size() != frameCount) return false;

        HDC dc = CreateCompatibleDC(nullptr);
        SendMessageW(app.hwnd_, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
        if (dc) DeleteDC(dc);
        if (!app.decodedPreviewFrame_ || app.previewPixels_.empty()) return false;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::PlayButton, 0);
        if (!app.previewPlaying_) return false;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::PlayButton, 0);

        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::ExportSocialMp4, 0);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::Target10, 0);
        app.start_export(source, false);
        if (app.saving_ || app.statusText_.find(L"different output filename") == std::wstring::npos) return false;
        const auto output = directory / L"imported-toolbar-export.mp4";
        app.start_export(output, false);
        if (!pump() || !app.saveResultSuccess_ || app.preparedMediaPath_ != output) {
            std::wcerr << app.statusText_ << L"\n";
            return false;
        }
        const auto bytes = std::filesystem::file_size(output);
        std::cout << "Native video drop loaded " << frameCount << " frames at " << app.recorder_.recorded_fps()
                  << " FPS and exported " << bytes << " bytes via the original Save path.\n";
        return bytes > 0 && bytes < 10'000'000 && app.active_frames().size() == frameCount;
    }

    static bool playback_test(MainWindow& app, const std::filesystem::path& directory) {
        app.dpi_ = 96;
        app.refresh_fonts();
        app.settings_.captureAspectRatio = 0;
        SetWindowPos(app.hwnd_, nullptr, 100, 100, 660, 390, SWP_NOZORDER | SWP_NOACTIVATE);
        app.layout();
        gifler::record::DiskFrameSpool spool;
        std::vector<gifler::core::BgraFrame> frames;
        for (const std::uint32_t color : {0xffe02020u, 0xff20c040u}) {
            gifler::core::BgraFrame frame;
            frame.width = 160; frame.height = 90; frame.stride = 640;
            frame.timestampTicks = static_cast<std::int64_t>(frames.size()) * 1'000'000;
            frame.durationTicks = 1'000'000;
            frame.pixels.resize(frame.stride * frame.height);
            for (std::size_t i = 0; i < frame.pixels.size(); i += 4) std::memcpy(frame.pixels.data() + i, &color, 4);
            frame.storedPixels = spool.append(frame.pixels);
            std::vector<std::byte>().swap(frame.pixels);
            frames.push_back(std::move(frame));
        }
        auto previous = std::move(app.editedFrames_);
        app.apply_edited_frames(std::move(frames));
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::PlayButton, 0);
        bool ok = app.previewPlaying_ && app.previewMode_;
        const auto hole = app.viewfinder_client_rect();
        const POINT center{hole.x + hole.width / 2, hole.y + hole.height / 2};
        for (int i = 0; i < 40; ++i) {
            const int elapsed = i * 40 + 20;
            app.previewEpoch_ = std::chrono::steady_clock::now() - std::chrono::milliseconds(elapsed);
            SendMessageW(app.hwnd_, WM_TIMER, 3001, 0);
            InvalidateRect(app.hwnd_, nullptr, FALSE);
            // The smoke window is hidden; explicitly exercise its production WM_PAINT path.
            SendMessageW(app.hwnd_, WM_PAINT, 0, 0);
            const auto expected = (elapsed / 100) % 2 ? RGB(32, 192, 64) : RGB(224, 32, 32);
            const auto bufferPixel = app.backBuffer_.dc() ? GetPixel(app.backBuffer_.dc(), center.x, center.y) : CLR_INVALID;
            if (bufferPixel != expected)
                std::cout << "Playback sample " << i << ": expected=" << expected << ", buffer=" << bufferPixel
                          << ", index=" << app.previewFrameIndex_ << "\n";
            ok = bufferPixel == expected && ok;
        }
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::PlayButton, 0);
        ok = !app.previewPlaying_ && app.previewMode_ && ok;
        std::cout << "Playback pause state: playing=" << app.previewPlaying_ << ", preview=" << app.previewMode_ << "\n";
        const auto paused = app.previewFrameIndex_;
        SendMessageW(app.hwnd_, WM_TIMER, 3001, 0);
        ok = app.previewFrameIndex_ == paused && ok;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::PlayButton, 0);
        ok = app.previewPlaying_ && ok;
        app.stop_preview_playback();
        ok = screenshot_test(app, directory, hole, app.previewFrameIndex_ ? RGB(32, 192, 64) : RGB(224, 32, 32)) && ok;

        RECT client{};
        GetClientRect(app.hwnd_, &client);
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), client.right, -client.bottom, 1, 32, BI_RGB};
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bitmap) {
            const auto old = SelectObject(dc, bitmap);
            SendMessageW(app.hwnd_, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_CHILDREN);
            gifler::core::BgraFrame image;
            image.width = client.right; image.height = client.bottom; image.stride = client.right * 4;
            image.pixels.resize(static_cast<std::size_t>(image.stride) * image.height);
            std::memcpy(image.pixels.data(), bits, image.pixels.size());
            gifler::core::force_opaque_alpha(image);
            ok = win32::save_bgra_frame_as_png(image, directory / L"playback-disk-backed.png") && ok;
            SelectObject(dc, old);
            DeleteObject(bitmap);
        } else ok = false;
        DeleteDC(dc);

        app.show_playback_volume();
        const auto popup = app.volumePopup_.window();
        HWND slider = popup ? GetDlgItem(popup, 1) : nullptr;
        ok = popup && slider && IsWindowVisible(popup) && ok;
        std::cout << "Volume popup: created=" << (popup != nullptr) << ", slider=" << (slider != nullptr)
                  << ", visible=" << IsWindowVisible(popup) << "\n";
        SendMessageW(slider, TBM_SETPOS, TRUE, 35);
        SendMessageW(popup, WM_HSCROLL, TB_THUMBTRACK, reinterpret_cast<LPARAM>(slider));
        ok = app.settings_.playbackVolume == 35 && ok;
        SendMessageW(slider, TBM_SETPOS, TRUE, 0);
        SendMessageW(popup, WM_HSCROLL, TB_ENDTRACK, reinterpret_cast<LPARAM>(slider));
        ok = app.settings_.playbackVolume == 0 &&
             gifler::core::load_settings_or_defaults(app.settingsPath_).playbackVolume == 0 && ok;
        SendMessageW(slider, TBM_SETPOS, TRUE, 100);
        SendMessageW(popup, WM_HSCROLL, TB_ENDTRACK, reinterpret_cast<LPARAM>(slider));
        SendMessageW(popup, WM_ACTIVATE, WA_INACTIVE, 0);
        ok = !IsWindowVisible(popup) && ok;
        app.volumePopup_.close();
        app.editedFrames_ = std::move(previous);
        app.previewMode_ = false;
        app.previewPausedTicks_ = 0;
        app.decodedPreviewFrame_.reset();
        app.previewPixels_.clear();
        app.update_menu_state();
        app.apply_capture_or_preview_region();
        std::cout << (ok ? "Disk-backed playback pixels, catch-up timing, pause/resume, and volume/mute controls passed.\n"
                          : "Playback/volume checks FAILED.\n");
        return ok;
    }
    static bool window_fit_test(MainWindow& app) {
        MONITORINFO monitor{sizeof(monitor)};
        if (!GetMonitorInfoW(MonitorFromWindow(app.hwnd_, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
        const int x = monitor.rcWork.left + 80, y = monitor.rcWork.top + 100;
        HWND target = CreateWindowExW(WS_EX_TOPMOST, L"STATIC", L"Gifler window fit test", WS_POPUP | WS_VISIBLE,
            x, y, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!target) return false;
        const POINT point{x + 20, y + 20};
        bool ok = win32::window_under_point_excluding(point, app.hwnd_) == target;
        HWND owned = CreateWindowExW(WS_EX_TOPMOST, L"STATIC", L"Gifler owned test", WS_POPUP | WS_VISIBLE,
            x, y, 320, 180, app.hwnd_, nullptr, GetModuleHandleW(nullptr), nullptr);
        ok = owned && win32::window_under_point_excluding(point, app.hwnd_) == target && ok;
        if (owned) DestroyWindow(owned);
        app.dpi_ = 96;
        app.refresh_fonts();
        app.settings_.captureAspectRatio = 1;
        const auto before = app.current_capture_rect();
        app.windowMoved_ = true;
        app.finish_window_drag(point, false);
        ok = app.current_capture_rect() == before && ok;
        app.windowMoved_ = false;
        app.finish_window_drag(point, true);
        ok = app.current_capture_rect() == before && ok;
        app.windowMoved_ = true;
        SendMessageW(app.hwnd_, WM_CANCELMODE, 0, 0);
        app.finish_window_drag(point, true);
        ok = app.current_capture_rect() == before && ok;
        RECT moving{};
        SendMessageW(app.hwnd_, WM_ENTERSIZEMOVE, 0, 0);
        SendMessageW(app.hwnd_, WM_MOVING, 0, reinterpret_cast<LPARAM>(&moving));
        app.finish_window_drag(point, true);
        const auto expected = win32::visible_window_bounds(target);
        ok = expected && app.current_capture_rect() == *expected && app.settings_.captureAspectRatio == 0 && ok;
        ok = gifler::core::load_settings_or_defaults(app.settingsPath_).captureAspectRatio == 0 && ok;
        for (const unsigned dpi : {96u, 120u, 144u, 192u}) {
            app.dpi_ = dpi;
            app.refresh_fonts();
            ok = app.fit_to_window(target) && app.current_capture_rect() == *expected && ok;
        }
        app.recording_ = true;
        ok = !app.fit_to_window(target) && ok;
        app.recording_ = false;
        app.saving_ = true;
        ok = !app.fit_to_window(target) && ok;
        app.saving_ = false;
        ok = !app.fit_to_window(app.hwnd_) && ok;
        ShowWindow(target, SW_HIDE);
        ok = !app.fit_to_window(target) && win32::window_under_point_excluding(point, app.hwnd_) != target && ok;
        ShowWindow(target, SW_SHOWNOACTIVATE);
        SetWindowPos(target, HWND_TOPMOST, monitor.rcWork.left, monitor.rcWork.top,
            monitor.rcWork.right - monitor.rcWork.left, monitor.rcWork.bottom - monitor.rcWork.top, SWP_NOACTIVATE);
        ok = app.fit_to_window(target) && ok;
        RECT outer{};
        GetWindowRect(app.hwnd_, &outer);
        ok = outer.left >= monitor.rcWork.left && outer.top >= monitor.rcWork.top &&
             outer.right <= monitor.rcWork.right && outer.bottom <= monitor.rcWork.bottom && ok;
        DestroyWindow(target);
        ok = !app.fit_to_window(target) && ok;
        app.dpi_ = 96;
        app.refresh_fonts();
        std::cout << (ok ? "Ctrl-drag target selection, exact capture fit, DPI, busy guards, and screen-edge checks passed.\n" : "Ctrl-drag checks FAILED.\n");
        return ok;
    }
    static bool editor_test(MainWindow& app, const std::filesystem::path& directory) {
        std::vector<gifler::core::BgraFrame> frames;
        for (const std::uint32_t color : {0xff000000u, 0xffe02020u, 0xff20c040u, 0xff2050e0u}) {
            gifler::core::BgraFrame frame;
            frame.width = 160; frame.height = 90; frame.stride = 640;
            frame.timestampTicks = static_cast<std::int64_t>(frames.size()) * 1'000'000;
            frame.durationTicks = 1'000'000;
            frame.pixels.resize(frame.stride * frame.height);
            for (std::size_t i = 0; i < frame.pixels.size(); i += 4) std::memcpy(frame.pixels.data() + i, &color, 4);
            frames.push_back(std::move(frame));
        }
        std::vector<gifler::core::BgraFrame> edited;
        const auto open = [&](const auto& source) {
            gifler::editor::EditorWindow::show(app.hwnd_, source, [&](auto result) { edited = std::move(result); });
            HWND window = nullptr;
            EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM data) -> BOOL {
                wchar_t name[64]{};
                GetClassNameW(hwnd, name, 64);
                if (std::wstring(name) == L"GiflerNativeEditorWindow") *reinterpret_cast<HWND*>(data) = hwnd;
                return TRUE;
            }, reinterpret_cast<LPARAM>(&window));
            if (window) ShowWindow(window, SW_HIDE);
            return window;
        };
        HWND editor = open(frames);
        if (!editor) return false;
        const auto verify = [&](HWND window, COLORREF expected, const wchar_t* name) {
            RECT client{};
            GetClientRect(window, &client);
            BITMAPINFO info{};
            info.bmiHeader = {sizeof(BITMAPINFOHEADER), client.right, -client.bottom, 1, 32, BI_RGB};
            void* bits = nullptr;
            HDC dc = CreateCompatibleDC(nullptr);
            HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (!bitmap) { DeleteDC(dc); return false; }
            auto old = SelectObject(dc, bitmap);
            SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), 0);
            GdiFlush();
            bool ok = GetPixel(dc, client.right / 2, 150) == expected && GetPixel(dc, 70, 320) == expected;
            gifler::core::BgraFrame image;
            image.width = client.right; image.height = client.bottom; image.stride = client.right * 4;
            image.pixels.resize(static_cast<std::size_t>(image.stride) * image.height);
            std::memcpy(image.pixels.data(), bits, image.pixels.size());
            for (std::size_t i = 3; i < image.pixels.size(); i += 4) image.pixels[i] = std::byte{255};
            ok = gifler::win32::save_bgra_frame_as_png(image, directory / name) && ok;
            SelectObject(dc, old); DeleteObject(bitmap); DeleteDC(dc);
            return ok;
        };
        bool ok = verify(editor, RGB(0, 0, 0), L"editor-original.png");
        SendMessageW(editor, WM_COMMAND, 2103, 0);
        ok = verify(editor, RGB(224, 32, 32), L"editor-delete-first.png") && ok;
        SendMessageW(editor, WM_COMMAND, 2103, 0);
        ok = verify(editor, RGB(32, 192, 64), L"editor-delete-again.png") && ok;
        SendMessageW(editor, WM_COMMAND, 2106, 0);
        ok = edited.size() == 2 && edited.front().pixels == frames[2].pixels && ok;
        DestroyWindow(editor);
        editor = open(edited);
        if (!editor) return false;
        ok = verify(editor, RGB(32, 192, 64), L"editor-reopened.png") && ok;
        DestroyWindow(editor);
        editor = open(frames);
        if (!editor) return false;
        SendMessageW(editor, WM_COMMAND, 2104, 0);
        SendMessageW(editor, WM_COMMAND, 2106, 0);
        ok = edited.size() == 2 && edited[0].pixels == frames[0].pixels && edited[1].pixels == frames[2].pixels && ok;
        SendMessageW(editor, WM_COMMAND, 2104, 0);
        SendMessageW(editor, WM_COMMAND, 2106, 0);
        ok = edited.size() == 1 && edited[0].pixels == frames[0].pixels && ok;
        DestroyWindow(editor);
        std::cout << (ok ? "Editor first-frame pixels, repeated deletion, apply, and reopen passed.\n" : "Editor first-frame checks FAILED.\n");
        return ok;
    }
    static bool aspect_test(MainWindow& app) {
        bool ok = true;
        for (const unsigned dpi : {96u, 120u, 144u, 192u}) {
            app.dpi_ = dpi;
            app.refresh_fonts();
            for (int index = 1; index < static_cast<int>(gifler::core::CaptureAspectRatios.size()); ++index) {
                SetWindowPos(app.hwnd_, nullptr, 100, 100, 600, 400, SWP_NOZORDER | SWP_NOACTIVATE);
                SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::AspectFree + index, 0);
                const auto ratio = gifler::core::CaptureAspectRatios[index];
                const auto hole = app.viewfinder_client_rect();
                ok = hole.width * ratio.height == hole.height * ratio.width && ok;
                SetWindowPos(app.hwnd_, nullptr, 100, 100, 523, 387, SWP_NOZORDER | SWP_NOACTIVATE);
                const auto snapped = app.viewfinder_client_rect();
                ok = snapped.width * ratio.height == snapped.height * ratio.width && ok;
                ok = (GetMenuState(app.aspectMenu_, MainWindow::AspectFree + index, MF_BYCOMMAND) & MF_CHECKED) && ok;
                for (WPARAM side = WMSZ_LEFT; side <= WMSZ_BOTTOMRIGHT; ++side) {
                    RECT proposed{-600, -300, 101, 203};
                    const auto before = proposed;
                    ok = SendMessageW(app.hwnd_, WM_SIZING, side, reinterpret_cast<LPARAM>(&proposed)) == TRUE && ok;
                    const auto chrome = app.capture_chrome_size();
                    ok = (proposed.right - proposed.left - chrome.width) * ratio.height ==
                         (proposed.bottom - proposed.top - chrome.height) * ratio.width && ok;
                    if (side == WMSZ_TOPLEFT) ok = proposed.right == before.right && proposed.bottom == before.bottom && ok;
                    if (side == WMSZ_TOPRIGHT) ok = proposed.left == before.left && proposed.bottom == before.bottom && ok;
                    if (side == WMSZ_BOTTOMLEFT) ok = proposed.right == before.right && proposed.top == before.top && ok;
                    if (side == WMSZ_BOTTOMRIGHT) ok = proposed.left == before.left && proposed.top == before.top && ok;
                }
            }
        }
        app.recording_ = true;
        app.select_aspect_ratio(0);
        ok = app.settings_.captureAspectRatio == 6 && ok;
        app.recording_ = false;
        app.select_aspect_ratio(0);
        app.dpi_ = 96;
        app.refresh_fonts();
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::ExportSocialMp4, 0);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::Audio441k, 0);
        const auto request = app.make_video_request(L"unused-social-test.mp4");
        ok = app.selectedExportFormat_ == 1 && request.socialCompatibility && request.audioSampleRate == 44100 && ok;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::ExportMp4, 0);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::Audio48k, 0);
        ok = !app.settings_.socialMp4 && app.settings_.mp4AudioSampleRate == 48000 && ok;
        std::cout << (ok ? "Aspect menus, native sizing, anchoring, DPI, and social/audio selections passed.\n" : "Aspect/social checks FAILED.\n");
        return ok;
    }
    static bool resize_test(MainWindow& app, const std::filesystem::path& directory) {
        constexpr int width = 240, height = 140;
        auto& overlay = app.resizeOverlay_;
        overlay.update({-2000, -2000, width, height}, 12, 26, true);
        const HWND window = overlay.handle();
        DWORD affinity = 0;
        bool ok = window && GetWindowDisplayAffinity(window, &affinity) && affinity == WDA_EXCLUDEFROMCAPTURE;
        HRGN region = CreateRectRgn(0, 0, 0, 0);
        ok = GetWindowRgn(window, region) != ERROR && !PtInRegion(region, width / 2, height / 2) && ok;
        struct Route { WPARAM hit = 0; LPARAM position = 0; } route;
        const SUBCLASSPROC routeProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) -> LRESULT {
            if (msg == WM_NCLBUTTONDOWN) {
                auto& r = *reinterpret_cast<Route*>(data);
                r = {wp, lp};
                return 0;
            }
            return DefSubclassProc(hwnd, msg, wp, lp);
        };
        SetWindowSubclass(app.hwnd_, routeProc, 89, reinterpret_cast<DWORD_PTR>(&route));
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap) {
            RemoveWindowSubclass(app.hwnd_, routeProc, 89);
            DeleteObject(region);
            DeleteDC(dc);
            return false;
        }
        const auto old = SelectObject(dc, bitmap);
        gifler::core::BgraFrame sheet;
        sheet.width = width * 4;
        sheet.height = height * 2;
        sheet.stride = sheet.width * 4;
        sheet.pixels.resize(static_cast<std::size_t>(sheet.stride) * sheet.height);
        struct Zone { int x, y, hit; };
        int index = 0;
        for (const auto& zone : {Zone{3, 3, HTTOPLEFT}, {width / 2, 3, HTTOP}, {width - 3, 3, HTTOPRIGHT},
                {width - 3, height / 2, HTRIGHT}, {width - 3, height - 3, HTBOTTOMRIGHT},
                {width / 2, height - 3, HTBOTTOM}, {3, height - 3, HTBOTTOMLEFT}, {3, height / 2, HTLEFT}}) {
            ok = PtInRegion(region, zone.x, zone.y) && ok;
            SendMessageW(window, WM_MOUSEMOVE, 0, MAKELPARAM(zone.x, zone.y));
            SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), 0);
            const auto* source = static_cast<const std::uint32_t*>(bits);
            int marks = 0;
            for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
                const auto pixel = source[y * width + x];
                const bool mark = (pixel >> 24) == 255;
                marks += pixel == 0xffe5e6e2u;
                const auto offset = static_cast<std::size_t>((index / 4 * height + y) * sheet.stride + (index % 4 * width + x) * 4);
                const auto background = (x == 0 || y == 0 || x == width - 1 || y == height - 1) ? 75u : 35u;
                const std::uint32_t color = mark ? pixel : 0xff000000u | background | (background << 8) | (background << 16);
                std::memcpy(sheet.pixels.data() + offset, &color, 4);
            }
            ok = marks >= 40 && marks <= 150 && ok;
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(zone.x, zone.y));
            ok = route.hit == static_cast<WPARAM>(zone.hit) && route.position == MAKELPARAM(-2000 + zone.x, -2000 + zone.y) && ok;
            ++index;
        }
        ok = gifler::win32::save_bgra_frame_as_png(sheet, directory / L"resize-hover-eight-directions.png") && ok;
        SendMessageW(window, WM_MOUSELEAVE, 0, 0);
        SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), 0);
        const auto* source = static_cast<const std::uint32_t*>(bits);
        for (int i = 0; i < width * height; ++i) ok = (source[i] >> 24) == 1 && ok;
        RemoveWindowSubclass(app.hwnd_, routeProc, 89);
        overlay.update({}, 12, 26, false);
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        DeleteObject(region);
        std::cout << (ok ? "Eight resize routes, center hole, capture exclusion, and hover rendering passed.\n" : "Resize checks FAILED.\n");
        return ok;
    }
    static bool dialog_test(MainWindow& app, bool cancel) {
        const auto threadId = GetCurrentThreadId();
        std::atomic_bool done = false;
        bool valid = false;
        std::jthread input([&] {
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            HWND dialog = nullptr;
            while (!done && !dialog && std::chrono::steady_clock::now() < until) {
                EnumThreadWindows(threadId, [](HWND window, LPARAM state) -> BOOL {
                    wchar_t title[64]{};
                    GetWindowTextW(window, title, 64);
                    if (std::wstring(title) == L"Custom frame rate") {
                        *reinterpret_cast<HWND*>(state) = window;
                        return FALSE;
                    }
                    return TRUE;
                }, reinterpret_cast<LPARAM>(&dialog));
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!dialog) {
                EnumThreadWindows(threadId, [](HWND window, LPARAM owner) -> BOOL {
                    if (GetWindow(window, GW_OWNER) == reinterpret_cast<HWND>(owner)) PostMessageW(window, WM_CLOSE, 0, 0);
                    return TRUE;
                }, reinterpret_cast<LPARAM>(app.hwnd_));
                return;
            }
            while (!GetDlgItem(dialog, 1701) && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (cancel) {
                SetDlgItemTextW(dialog, 1701, L"42");
                SendMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
                valid = true;
            } else {
                valid = true;
                for (const auto* invalid : {L"0", L"241", L"7a", L""}) {
                    SetDlgItemTextW(dialog, 1701, invalid);
                    SendMessageW(dialog, WM_COMMAND, IDOK, 0);
                    wchar_t error[128]{};
                    GetDlgItemTextW(dialog, 1702, error, 128);
                    valid = IsWindow(dialog) && error[0] != L'\0' && valid;
                }
                SetDlgItemTextW(dialog, 1701, L"77");
                SendMessageW(dialog, WM_COMMAND, IDOK, 0);
            }
        });
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::FpsCustom, 0);
        done = true;
        input.join();
        std::cout << "Dialog " << (cancel ? "cancel" : "apply") << ": validation=" << valid << ", selected=" << app.selectedFps_ << "\n";
        return valid && app.selectedFps_ == 77;
    }

    static bool render(MainWindow& app, const std::filesystem::path& path, int width, int height, unsigned dpi) {
        app.dpi_ = dpi;
        app.refresh_fonts();
        SetWindowPos(app.hwnd_, nullptr, 100, 100, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        app.layout();
        const auto hole = app.viewfinder_client_rect();
        HRGN region = CreateRectRgn(0, 0, 0, 0);
        bool success = GetWindowRgn(app.hwnd_, region) != ERROR &&
                       !PtInRegion(region, hole.x + hole.width / 2, hole.y + hole.height / 2) &&
                       PtInRegion(region, width / 2, app.scaled(20)) &&
                       hole.y == app.scaled(34) && height - hole.bottom() == app.scaled(10) &&
                       width - hole.right() == app.scaled(10) &&
                       !GetDlgItem(app.hwnd_, MainWindow::MinimizeButton) && !GetDlgItem(app.hwnd_, MainWindow::MaximizeButton);
        const auto hit = [&](int x, int y, LRESULT expected) {
            return PtInRegion(region, x, y) && app.hit_test(MAKELPARAM(100 + x, 100 + y)) == expected;
        };
        success = hit(width - app.scaled(9), height / 2, HTRIGHT) &&
                  hit(width / 2, height - app.scaled(9), HTBOTTOM) &&
                  hit(width - app.scaled(18), height - app.scaled(4), HTBOTTOMRIGHT) && success;
        DeleteObject(region);
        RECT previous{};
        for (int id : {MainWindow::RecButton, MainWindow::PauseRecordingButton, MainWindow::FpsButton, MainWindow::FormatButton,
                       MainWindow::PlayButton, MainWindow::CopyGifButton, MainWindow::SaveButton, MainWindow::VolumeButton,
                       MainWindow::CursorButton, MainWindow::AudioButton, MainWindow::MoreButton}) {
            if (!(GetWindowLongPtrW(GetDlgItem(app.hwnd_, id), GWL_STYLE) & WS_VISIBLE)) continue;
            RECT rect{};
            GetWindowRect(GetDlgItem(app.hwnd_, id), &rect);
            success = success && rect.left >= previous.right + (previous.right ? app.scaled(2) : 0) && rect.right <= 100 + width - app.scaled(25) &&
                      rect.top == 100 + app.scaled(5) && rect.bottom == 100 + app.scaled(27);
            previous = rect;
        }
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bitmap) { DeleteDC(dc); return false; }
        HGDIOBJ old = SelectObject(dc, bitmap);
        const HGDIOBJ oldFont = SelectObject(dc, app.uiFont_);
        for (int id : {MainWindow::FpsButton, MainWindow::FormatButton}) {
            HWND control = GetDlgItem(app.hwnd_, id);
            if (!(GetWindowLongPtrW(control, GWL_STYLE) & WS_VISIBLE)) continue;
            RECT rect{};
            GetClientRect(control, &rect);
            wchar_t label[64]{};
            GetWindowTextW(control, label, 64);
            if (id == MainWindow::FpsButton && app.compactFps_)
                wcscpy_s(label, std::to_wstring(app.selectedFps_).c_str());
            SIZE extent{};
            GetTextExtentPoint32W(dc, label, static_cast<int>(wcslen(label)), &extent);
            const int requiredWidth = extent.cx + app.scaled(4) + app.scaled(2) + app.scaled(11) + app.scaled(2);
            if (rect.right != requiredWidth) std::wcout << L"Dropdown does not fit label exactly: " << label << L"\n";
            success = success && rect.right == requiredWidth;
        }
        SelectObject(dc, oldFont);
        SetPixelV(dc, 1, 1, RGB(51, 52, 53));
        success = SendMessageW(GetDlgItem(app.hwnd_, MainWindow::RecButton), WM_ERASEBKGND,
                               reinterpret_cast<WPARAM>(dc), 0) == 1 && GetPixel(dc, 1, 1) == RGB(51, 52, 53) && success;
        SendMessageW(app.hwnd_, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_CHILDREN | PRF_ERASEBKGND);
        gifler::core::BgraFrame frame;
        frame.width = width;
        frame.height = height;
        frame.stride = width * 4;
        frame.pixels.resize(static_cast<std::size_t>(frame.stride) * height);
        std::memcpy(frame.pixels.data(), bits, frame.pixels.size());
        std::size_t light = 0;
        std::size_t red = 0;
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
            const auto offset = static_cast<std::size_t>(y * frame.stride + x * 4);
            frame.pixels[offset + 3] = std::byte{255};
            if (x >= hole.x && x < hole.right() && y >= hole.y && y < hole.bottom()) {
                frame.pixels[offset] = std::byte{242};
                frame.pixels[offset + 1] = std::byte{240};
                frame.pixels[offset + 2] = std::byte{237};
            } else {
                if (std::to_integer<int>(frame.pixels[offset]) > 160) ++light;
                if (std::to_integer<int>(frame.pixels[offset + 2]) > 180 &&
                    std::to_integer<int>(frame.pixels[offset]) < 100) ++red;
            }
        }
        success = light > 10 && red > 5 && gifler::win32::save_bgra_frame_as_png(frame, path) && success;
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
        if (!success) std::wcout << L"Render/geometry failed: " << path << L"\n";
        return success;
    }

    static bool chrome_test(MainWindow& app, const std::filesystem::path& directory) {
        bool ok = GetMenu(app.hwnd_) == nullptr;
        for (const int id : {MainWindow::RecButton, MainWindow::FpsButton, MainWindow::FormatButton,
                 MainWindow::PlayButton, MainWindow::CopyGifButton, MainWindow::SaveButton,
                 MainWindow::CursorButton, MainWindow::AudioButton, MainWindow::MoreButton, MainWindow::CloseButton}) {
            HWND control = GetDlgItem(app.hwnd_, id);
            SendMessageW(control, WM_MOUSEMOVE, 0, 0);
            ok = app.hoveredControl_ == id && ok;
            SendMessageW(control, WM_MOUSELEAVE, 0, 0);
            ok = app.hoveredControl_ == 0 && ok;
        }
        for (int fps : {5, 10, 15, 24, 30, 48, 60, 120}) {
            SendMessageW(app.hwnd_, WM_COMMAND, 1100 + fps, 0);
            ok = app.selectedFps_ == fps && (GetMenuState(app.fpsMenu_, 1100 + fps, MF_BYCOMMAND) & MF_CHECKED) && ok;
        }
        app.select_fps(77);
        ok = app.selectedFps_ == 77 && (GetMenuState(app.fpsMenu_, MainWindow::FpsCustom, MF_BYCOMMAND) & MF_CHECKED) && ok;
        app.select_fps(241);
        ok = app.selectedFps_ == 77 && ok;
        ok = dialog_test(app, false) && ok;
        ok = dialog_test(app, true) && ok;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::Target20, 0);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::AudioButton, 0);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::ExportWebM, 0);
        const auto loaded = gifler::core::load_settings_or_defaults(app.settingsPath_);
        ok = loaded.defaultFps == 77 && loaded.target.displayTargetMb == 20 && loaded.captureAudio && loaded.lastExportFormat == 3 && ok;
        app.recording_ = true;
        app.refresh_chrome();
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::Fps60, 0);
        const bool cursor = app.captureCursor_;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::CursorButton, 0);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::AudioButton, 0);
        ok = app.selectedFps_ == 77 && app.captureCursor_ == cursor && app.settings_.captureAudio &&
             !IsWindowEnabled(GetDlgItem(app.hwnd_, MainWindow::CursorButton)) &&
             !IsWindowEnabled(GetDlgItem(app.hwnd_, MainWindow::AudioButton)) &&
             !IsWindowEnabled(GetDlgItem(app.hwnd_, MainWindow::FpsButton)) && ok;
        app.recording_ = false;
        app.select_fps(60);
        ok = render(app, directory / L"chrome-660-100.png", 660, 390, 96) && ok;
        ok = (GetWindowLongPtrW(GetDlgItem(app.hwnd_, MainWindow::CursorButton), GWL_STYLE) & WS_VISIBLE) && ok;
        ok = (GetWindowLongPtrW(GetDlgItem(app.hwnd_, MainWindow::AudioButton), GWL_STYLE) & WS_VISIBLE) && ok;
        SendMessageW(GetDlgItem(app.hwnd_, MainWindow::CopyGifButton), WM_MOUSEMOVE, 0, 0);
        ok = render(app, directory / L"chrome-hover-copy.png", 660, 390, 96) && ok;
        SendMessageW(GetDlgItem(app.hwnd_, MainWindow::CopyGifButton), WM_MOUSELEAVE, 0, 0);
        SendMessageW(GetDlgItem(app.hwnd_, MainWindow::CursorButton), WM_MOUSEMOVE, 0, 0);
        ok = render(app, directory / L"chrome-hover-mouse.png", 660, 390, 96) && ok;
        SendMessageW(GetDlgItem(app.hwnd_, MainWindow::CursorButton), WM_MOUSELEAVE, 0, 0);
        ok = app.hoveredControl_ == 0 && ok;
        ok = render(app, directory / L"chrome-360-100.png", 360, 220, 96) && ok;
        app.select_fps(240);
        ok = render(app, directory / L"chrome-248-100.png", 248, 140, 96) && ok;
        ok = !(GetWindowLongPtrW(GetDlgItem(app.hwnd_, MainWindow::CursorButton), GWL_STYLE) & WS_VISIBLE) && ok;
        ok = !(GetWindowLongPtrW(GetDlgItem(app.hwnd_, MainWindow::AudioButton), GWL_STYLE) & WS_VISIBLE) && ok;
        ok = render(app, directory / L"chrome-248-150.png", 372, 210, 144) && ok;
        ok = render(app, directory / L"chrome-290-100.png", 290, 170, 96) && ok;
        ok = render(app, directory / L"chrome-290-125.png", 363, 212, 120) && ok;
        ok = render(app, directory / L"chrome-290-150.png", 435, 255, 144) && ok;
        ok = render(app, directory / L"chrome-120-100.png", 120, 100, 96) && ok;
        ok = render(app, directory / L"chrome-660-150.png", 990, 585, 144) && ok;
        ok = render(app, directory / L"chrome-360-200.png", 720, 440, 192) && ok;
        app.dpi_ = 96;
        app.refresh_fonts();
        app.select_fps(30);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::ExportMp4, 0);
        ok = render(app, directory / L"chrome-30-mp4.png", 500, 350, 96) && ok;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::ExportSocialMp4, 0);
        ok = render(app, directory / L"chrome-social-320-100.png", 320, 220, 96) && ok;
        ok = render(app, directory / L"chrome-social-248-150.png", 372, 330, 144) && ok;
        app.select_fps(5);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::ExportGif, 0);
        ok = render(app, directory / L"chrome-5-gif.png", 500, 200, 96) && ok;
        return ok;
    }

    static bool run(const std::filesystem::path& directory, const std::filesystem::path& videoDrop = {}) {
        MainWindow app;
        if (!app.create(GetModuleHandleW(nullptr), SW_HIDE)) {
            std::cout << "App create failed: " << GetLastError() << "\n";
            return false;
        }
        const auto pump = [&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (app.saving_ && std::chrono::steady_clock::now() < deadline) {
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return !app.saving_;
        };
        bool tooltipPresent = false;
        EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM value) -> BOOL {
            wchar_t name[64]{};
            GetClassNameW(window, name, 64);
            if (_wcsicmp(name, TOOLTIPS_CLASSW) == 0) *reinterpret_cast<bool*>(value) = true;
            return TRUE;
        }, reinterpret_cast<LPARAM>(&tooltipPresent));
        std::cout << (tooltipPresent ? "Unexpected tooltip window created.\n" : "No tooltip windows created.\n");
        const bool chromeOk = !tooltipPresent && aspect_test(app) && chrome_test(app, directory) && resize_test(app, directory) && editor_test(app, directory) && window_fit_test(app) && playback_test(app, directory);
        std::cout << (chromeOk ? "Chrome, geometry, DPI, FPS, and settings checks passed.\n" : "Chrome checks FAILED.\n");
        gifler::record::RecorderSettings limited;
        limited.fps = 30;
        limited.useDiskStorage = false;
        limited.maxRecordingBytes = sizeof(gifler::core::BgraFrame) + 24 * 16 * 4;
        app.recording_ = true;
        app.recorder_.start_synthetic(limited, 24, 16);
        SetTimer(app.hwnd_, 3002, 10, nullptr);
        const auto limitDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (app.recording_ && std::chrono::steady_clock::now() < limitDeadline) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const bool limitOk = !app.recording_ && app.recorder_.state() == gifler::record::RecorderState::MemoryLimitReached &&
                             app.active_frames().size() == 1 && app.statusText_.find(L"memory limit") != std::wstring::npos &&
                             IsWindowEnabled(GetDlgItem(app.hwnd_, MainWindow::SaveButton));
        app.recorder_.stop();
        app.recording_ = false;
        KillTimer(app.hwnd_, 3002);
        app.selectedExportFormat_ = 0;
        app.start_export(directory / L"memory-limit.gif", false);
        const bool limitExportOk = pump() && app.saveResultSuccess_ && app.active_frames().size() == 1 &&
                                   !app.preparedMediaPath_.empty() && std::filesystem::file_size(app.preparedMediaPath_) > 0;
        std::cout << (limitOk && limitExportOk ? "Memory-limit timer stops recording and the retained clip exports successfully.\n"
                                              : "Memory-limit UI/export check FAILED.\n");
        gifler::record::RecorderSettings settings;
        settings.fps = 30;
        app.recorder_.start_synthetic(settings, 320, 180);
        app.recording_ = true;
        app.refresh_chrome();
        std::this_thread::sleep_for(std::chrono::milliseconds(140));
        const auto pause = GetDlgItem(app.hwnd_, MainWindow::PauseRecordingButton);
        app.layout_chrome(app.scaled(120), app.scaled(150));
        bool pauseOk = IsWindowEnabled(pause) && (GetWindowLongPtrW(pause, GWL_STYLE) & WS_VISIBLE);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::PauseRecordingButton, 0);
        wchar_t label[64]{};
        GetWindowTextW(pause, label, 64);
        const auto pausedFrames = app.recorder_.captured_frames();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        pauseOk = pauseOk && std::wstring_view(label) == L"Resume recording" &&
                  app.recorder_.state() == gifler::record::RecorderState::Paused &&
                  app.recorder_.captured_frames() == pausedFrames;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::PauseRecordingButton, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(180));
        GetWindowTextW(pause, label, 64);
        pauseOk = pauseOk && std::wstring_view(label) == L"Pause recording" && app.recorder_.captured_frames() > pausedFrames;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::RecButton, 0);
        pauseOk = pauseOk && !app.recording_ && !IsWindowEnabled(pause);
        std::cout << (pauseOk ? "Recording Pause, Resume, and Stop controls passed.\n" : "Recording pause controls FAILED.\n");
        const auto frames = app.active_frames().size();
        app.selectedExportFormat_ = 0;
        app.start_export(directory / L"window-export.gif", false);
        bool success = pump() && app.saveResultSuccess_ && !app.preparedMediaPath_.empty() &&
                       std::filesystem::file_size(app.preparedMediaPath_) > 0;
        const auto cached = app.preparedMediaPath_;
        app.copy_media();
        const bool copyOk = !app.saving_ && app.preparedMediaPath_ == cached &&
                            app.statusText_.find(L"Copied GIF") == 0 && IsClipboardFormatAvailable(CF_HDROP);
        success = success && copyOk;
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::Target20, 0);
        app.copy_media();
        const bool copyStarted = app.saving_ && app.saveProgressLabel_ == L"Copying GIF";
        success = pump() && copyStarted && app.saveResultSuccess_ && app.saveResultCopyOperation_ &&
                  app.saveAttempt_ > 0 && app.saveAttemptCount_ <= 12 &&
                  app.statusText_.find(L"Copied GIF") == 0 && success;
        std::cout << (copyOk && success ? "Save then Copy reuses the GIF; uncached Copy completes without restarting.\n"
                                       : "GIF Save/Copy completion check FAILED.\n");
        app.settings_.audioCalibrationDevice = "fixture-device";
        app.settings_.audioLevelGain = 18;
        app.toggle_preview_playback();
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::ResetAudioLevel, 0);
        success = success && app.settings_.audioLevelGain == 1 && app.settings_.audioCalibrationDevice.empty() &&
                  app.preparedMediaPath_.empty() && app.active_frames().size() == frames &&
                  !app.previewPlaying_ && app.previewPausedTicks_ > 0;
        app.start_export(directory / L"canceled-window-export.gif", false);
        SendMessageW(app.hwnd_, WM_COMMAND, MainWindow::SaveButton, 0);
        success = pump() && app.cancelExport_ && app.active_frames().size() == frames && success;
        const bool dropOk = videoDrop.empty() || video_drop_test(app, videoDrop, directory);
        if (!videoDrop.empty()) std::cout << (dropOk ? "Video drop check passed.\n" : "Video drop check FAILED.\n");
        DestroyWindow(app.hwnd_);
        return success && chromeOk && limitOk && limitExportOk && pauseOk && dropOk;
    }
};
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 && argc != 3) return 2;
    const std::filesystem::path root = argv[1];
    std::filesystem::create_directories(root);
    if (_wputenv_s(L"APPDATA", root.c_str()) || _wputenv_s(L"LOCALAPPDATA", root.c_str())) return 2;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS | ICC_UPDOWN_CLASS};
    InitCommonControlsEx(&controls);
    const bool ok = gifler::app::MainWindowTestAccess::run(root, argc == 3 ? std::filesystem::path(argv[2]) : std::filesystem::path{});
    std::cout << (ok ? "App export and cancel smoke passed.\n" : "App smoke failed.\n");
    return ok ? 0 : 1;
}
