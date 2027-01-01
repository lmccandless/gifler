#include "gifler_win32/CursorRenderer.h"

#include <cstring>
#include <limits>

namespace gifler::win32 {
namespace {

struct CursorSurface {
    HBITMAP bitmap = nullptr;
    HDC dc = nullptr;
    HGDIOBJ previous = nullptr;

    ~CursorSurface() {
        if (dc && previous) SelectObject(dc, previous);
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
    }
};

bool fail(std::wstring* error, const wchar_t* operation) {
    if (error) *error = std::wstring(operation) + L": " + last_error_message();
    return false;
}

} // namespace

bool draw_cursor_opaque(gifler::core::BgraFrame& frame, HCURSOR cursor,
                        gifler::core::PixelPoint position, gifler::core::PixelSize size,
                        std::wstring* error) {
    if (frame.empty() || frame.width > std::numeric_limits<int>::max() / 4 || frame.stride != frame.width * 4 ||
        frame.pixels.size() != frame.expectedByteSize() || !cursor || size.empty()) {
        if (error) *error = L"Invalid frame or cursor for cursor composition.";
        return false;
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = frame.width;
    info.bmiHeader.biHeight = -frame.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    CursorSurface surface;
    void* bits = nullptr;
    surface.bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!surface.bitmap || !bits) return fail(error, L"CreateDIBSection for cursor overlay failed");
    surface.dc = CreateCompatibleDC(nullptr);
    if (!surface.dc) return fail(error, L"CreateCompatibleDC for cursor overlay failed");
    const auto previous = SelectObject(surface.dc, surface.bitmap);
    if (!previous || previous == HGDI_ERROR) return fail(error, L"SelectObject for cursor overlay failed");
    surface.previous = previous;

    gifler::core::force_opaque_alpha(frame);
    std::memcpy(bits, frame.pixels.data(), frame.pixels.size());
    if (!DrawIconEx(surface.dc, position.x, position.y, cursor, size.width, size.height, 0, nullptr, DI_NORMAL)) {
        return fail(error, L"DrawIconEx for cursor overlay failed");
    }
    GdiFlush();
    std::memcpy(frame.pixels.data(), bits, frame.pixels.size());
    // Monochrome GDI cursors overwrite the alpha channel even on an opaque desktop.
    gifler::core::force_opaque_alpha(frame);
    return true;
}

} // namespace gifler::win32
