#pragma once

#include <Windows.h>
#include <functional>

namespace gifler::win32 {

class PlaybackVolumePopup {
public:
    PlaybackVolumePopup() = default;
    PlaybackVolumePopup(const PlaybackVolumePopup&) = delete;
    PlaybackVolumePopup& operator=(const PlaybackVolumePopup&) = delete;
    ~PlaybackVolumePopup() { close(); }
    void show(HWND owner, const RECT& anchor, int volume, std::function<void(int, bool)> changed);
    void close();
    [[nodiscard]] HWND window() const noexcept { return hwnd_; }
private:
    static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp);
    void update_label();
    HWND hwnd_ = nullptr;
    HWND slider_ = nullptr;
    HWND label_ = nullptr;
    std::function<void(int, bool)> changed_;
};

} // namespace gifler::win32
