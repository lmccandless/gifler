#include "gifler_record/DiskFrameSpool.h"

#include <Windows.h>
#include <compressapi.h>

#include <algorithm>
#include <limits>
#include <mutex>

namespace gifler::record {

struct DiskFrameSpool::State {
    HANDLE file = INVALID_HANDLE_VALUE;
    COMPRESSOR_HANDLE compressor = nullptr;
    DECOMPRESSOR_HANDLE decompressor = nullptr;
    std::filesystem::path filePath;
    std::uint64_t maxBytes = 0;
    std::uint64_t written = 0;
    std::uint64_t nextSpaceCheck = 0;
    mutable std::mutex mutex;

    ~State() {
        if (compressor) CloseCompressor(compressor);
        if (decompressor) CloseDecompressor(decompressor);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }

    void seek(std::uint64_t offset) const {
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(offset);
        if (!SetFilePointerEx(file, position, nullptr, FILE_BEGIN)) {
            throw std::runtime_error("Could not seek recording temporary storage");
        }
    }

    void transfer(std::byte* data, std::size_t bytes, bool write) const {
        while (bytes) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes, 16 * 1024 * 1024));
            DWORD transferred = 0;
            const BOOL ok = write ? WriteFile(file, data, chunk, &transferred, nullptr)
                                  : ReadFile(file, data, chunk, &transferred, nullptr);
            if (!ok || transferred == 0) {
                if (write && (GetLastError() == ERROR_DISK_FULL || GetLastError() == ERROR_HANDLE_DISK_FULL)) {
                    throw RecordingDiskLimit();
                }
                throw std::runtime_error(write ? "Could not write recording temporary storage"
                                               : "Could not read recording temporary storage");
            }
            bytes -= transferred;
            data += transferred;
        }
    }
};

namespace {
class DiskPixels final : public gifler::core::FramePixelSource {
public:
    DiskPixels(std::shared_ptr<DiskFrameSpool::State> state, std::uint64_t offset,
               std::size_t storedBytes, std::size_t rawBytes, bool compressed)
        : state_(std::move(state)), offset_(offset), storedBytes_(storedBytes), rawBytes_(rawBytes), compressed_(compressed) {}
    [[nodiscard]] std::size_t byte_size() const noexcept override { return rawBytes_; }
    [[nodiscard]] std::size_t resident_bytes() const noexcept override { return sizeof(DiskPixels) + 2 * sizeof(void*); }
    void read(std::vector<std::byte>& destination) const override {
        std::lock_guard lock(state_->mutex);
        state_->seek(offset_);
        destination.resize(rawBytes_);
        if (!compressed_) {
            state_->transfer(destination.data(), rawBytes_, false);
            return;
        }
        std::vector<std::byte> compressed(storedBytes_);
        state_->transfer(compressed.data(), compressed.size(), false);
        SIZE_T decoded = 0;
        if (!Decompress(state_->decompressor, compressed.data(), compressed.size(),
                        destination.data(), destination.size(), &decoded) || decoded != rawBytes_) {
            throw std::runtime_error("Could not decode recording temporary storage");
        }
    }
private:
    std::shared_ptr<DiskFrameSpool::State> state_;
    std::uint64_t offset_;
    std::size_t storedBytes_;
    std::size_t rawBytes_;
    bool compressed_;
};
}

DiskFrameSpool::DiskFrameSpool(std::uint64_t maxBytes, std::filesystem::path directory)
    : state_(std::make_shared<State>()) {
    if (directory.empty()) directory = std::filesystem::temp_directory_path();
    wchar_t filename[MAX_PATH]{};
    if (!GetTempFileNameW(directory.c_str(), L"gfr", 0, filename)) {
        throw std::runtime_error("Could not create recording temporary storage");
    }
    state_->filePath = filename;
    state_->maxBytes = maxBytes;
    state_->file = CreateFileW(filename, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (state_->file == INVALID_HANDLE_VALUE) {
        DeleteFileW(filename);
        throw std::runtime_error("Could not open recording temporary storage");
    }
    if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &state_->compressor) ||
        !CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &state_->decompressor)) {
        throw std::runtime_error("Could not initialize lossless recording storage");
    }
}

std::shared_ptr<const gifler::core::FramePixelSource> DiskFrameSpool::append(std::span<const std::byte> pixels) {
    std::lock_guard lock(state_->mutex);
    std::vector<std::byte> compressed(pixels.size() + 64 * 1024);
    SIZE_T compressedSize = 0;
    if (!Compress(state_->compressor, pixels.data(), pixels.size(), compressed.data(), compressed.size(), &compressedSize)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            throw std::runtime_error("Could not compress recording frame");
        }
        compressed.resize(compressedSize);
        if (!Compress(state_->compressor, pixels.data(), pixels.size(), compressed.data(), compressed.size(), &compressedSize)) {
            throw std::runtime_error("Could not compress recording frame");
        }
    }
    const bool useCompression = compressedSize < pixels.size();
    const auto size = useCompression ? compressedSize : pixels.size();
    if (state_->maxBytes && (state_->written > state_->maxBytes || size > state_->maxBytes - state_->written)) {
        throw RecordingDiskLimit();
    }
    if (state_->written >= state_->nextSpaceCheck) {
        ULARGE_INTEGER available{};
        if (!GetDiskFreeSpaceExW(state_->filePath.parent_path().c_str(), &available, nullptr, nullptr)) {
            throw std::runtime_error("Could not check recording disk space");
        }
        constexpr std::uint64_t reserve = 256ull * 1024 * 1024;
        if (available.QuadPart <= reserve || size > available.QuadPart - reserve) throw RecordingDiskLimit();
        state_->nextSpaceCheck = state_->written + 16 * 1024 * 1024;
    }
    auto result = std::make_shared<DiskPixels>(state_, state_->written, size, pixels.size(), useCompression);
    state_->seek(state_->written);
    state_->transfer(const_cast<std::byte*>(useCompression ? compressed.data() : pixels.data()), size, true);
    state_->written += size;
    return result;
}

std::uint64_t DiskFrameSpool::written_bytes() const noexcept { return state_->written; }
std::filesystem::path DiskFrameSpool::path() const { return state_->filePath; }

} // namespace gifler::record
