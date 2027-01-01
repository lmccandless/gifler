#pragma once

#include <Windows.h>

namespace gifler::win32 {

class BackBuffer {
public:
    BackBuffer() = default;
    BackBuffer(const BackBuffer&) = delete;
    BackBuffer& operator=(const BackBuffer&) = delete;
    ~BackBuffer() { clear(); }

    bool resize(HDC target, int width, int height) {
        if (dc_ && width_ == width && height_ == height) return true;
        clear();
        if (width <= 0 || height <= 0) return false;
        dc_ = CreateCompatibleDC(target);
        bitmap_ = CreateCompatibleBitmap(target, width, height);
        if (!dc_ || !bitmap_) { clear(); return false; }
        original_ = SelectObject(dc_, bitmap_);
        width_ = width;
        height_ = height;
        return true;
    }
    [[nodiscard]] HDC dc() const noexcept { return dc_; }
    void present(HDC target, const RECT& dirty) const {
        BitBlt(target, dirty.left, dirty.top, dirty.right - dirty.left, dirty.bottom - dirty.top,
               dc_, dirty.left, dirty.top, SRCCOPY);
    }
    void clear() noexcept {
        if (dc_ && original_) SelectObject(dc_, original_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
        dc_ = nullptr;
        bitmap_ = nullptr;
        original_ = nullptr;
        width_ = height_ = 0;
    }
private:
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ original_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

} // namespace gifler::win32
