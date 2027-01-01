#include "gifler_win32/Screenshot.h"
#include "gifler_win32/WicImageWriter.h"

#include <ShlObj.h>
#include <cstring>
#include <format>
#include <memory>

namespace gifler::win32 {
namespace {

struct ShellApartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~ShellApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    bool ready() const { return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE; }
};

} // namespace

gifler::core::BgraFrame screenshot_pixels(gifler::core::PixelRect rect, const std::function<bool(HDC)>& render) {
    if (!render) {
        rect = gifler::core::intersection(rect, {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
            GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN)});
    }
    if (rect.empty()) return {};

    struct ScreenDc {
        HDC dc = GetDC(nullptr);
        ~ScreenDc() { if (dc) ReleaseDC(nullptr, dc); }
    } screen;
    if (!screen.dc) return {};
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(&DeleteDC)> dc(CreateCompatibleDC(screen.dc), DeleteDC);
    if (!dc) return {};
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), rect.width, -rect.height, 1, 32, BI_RGB};
    void* pixels = nullptr;
    const std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&DeleteObject)> bitmap(
        CreateDIBSection(screen.dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0), DeleteObject);
    if (!bitmap) return {};

    const auto previous = SelectObject(dc.get(), bitmap.get());
    if (!previous) return {};
    struct BitmapSelection {
        HDC dc;
        HGDIOBJ previous;
        ~BitmapSelection() { SelectObject(dc, previous); }
    } selection{dc.get(), previous};
    if (render) {
        SetViewportOrgEx(dc.get(), -rect.x, -rect.y, nullptr);
        if (!render(dc.get())) return {};
    } else if (!BitBlt(dc.get(), 0, 0, rect.width, rect.height, screen.dc, rect.x, rect.y, SRCCOPY | CAPTUREBLT)) {
        return {};
    }
    GdiFlush();
    gifler::core::BgraFrame frame;
    frame.width = rect.width;
    frame.height = rect.height;
    frame.stride = rect.width * 4;
    frame.pixels.resize(frame.expectedByteSize());
    std::memcpy(frame.pixels.data(), pixels, frame.pixels.size());
    gifler::core::force_opaque_alpha(frame);
    return frame;
}

std::filesystem::path save_screenshot_png(const gifler::core::BgraFrame& frame, std::filesystem::path directory, int percent) {
    if (directory.empty()) {
        const ShellApartment apartment;
        if (!apartment.ready()) return {};
        PWSTR path = nullptr;
        const auto result = SHGetKnownFolderPath(FOLDERID_Pictures, KF_FLAG_CREATE, nullptr, &path);
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> pictures(path, CoTaskMemFree);
        if (FAILED(result) || !pictures) return {};
        directory = std::filesystem::path(pictures.get()) / L"Gifler" / L"Screenshots";
    }
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) return {};

    SYSTEMTIME time{};
    GetLocalTime(&time);
    GUID id{};
    wchar_t unique[39]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, unique, 39)) return {};
    const auto filename = std::format(L"Gifler_{:04}-{:02}-{:02}_{:02}-{:02}-{:02}_{:03}_{}.png",
        time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds,
        std::wstring_view(unique + 1, 36));
    const auto output = directory / filename;
    auto temp = output;
    temp.replace_extension(L".tmp");
    struct TempFile {
        const std::filesystem::path& path;
        ~TempFile() { DeleteFileW(path.c_str()); }
    } cleanup{temp};
    if (!save_bgra_frame_as_png(frame, temp, nullptr, percent) || !MoveFileExW(temp.c_str(), output.c_str(), 0)) return {};
    return output;
}

bool reveal_screenshot(const std::filesystem::path& path) {
    const ShellApartment apartment;
    if (!apartment.ready()) return false;
    PIDLIST_ABSOLUTE item = nullptr;
    const auto result = SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr);
    const std::unique_ptr<void, decltype(&CoTaskMemFree)> selection(item, CoTaskMemFree);
    return SUCCEEDED(result) && item && SUCCEEDED(SHOpenFolderAndSelectItems(item, 0, nullptr, 0));
}

} // namespace gifler::win32
