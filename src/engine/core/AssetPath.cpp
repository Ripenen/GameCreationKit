#include "core/AssetPath.hpp"

#include "core/AssetPack.hpp"

#include <windows.h>

#include <algorithm>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace gck {
namespace {

std::filesystem::path ComputeExecutableDirectory() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(
            nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

bool Utf8ToWide(std::string_view utf8, std::wstring& outWide) noexcept {
    outWide.clear();
    if (utf8.empty()) {
        return true;
    }
    if (utf8.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return false;
    }
    try {
        outWide.resize(static_cast<std::size_t>(needed));
    } catch (...) {
        return false;
    }
    return MultiByteToWideChar(
               CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
               outWide.data(), needed) == needed;
}

bool BuildValidatedRelativePath(std::string_view resourceName, std::filesystem::path& outRelative) {
    if (resourceName.empty() || resourceName.find('\0') != std::string_view::npos) {
        return false;
    }
    std::wstring wide;
    if (!Utf8ToWide(resourceName, wide)) {
        return false;
    }
    std::filesystem::path relative(std::move(wide));
    if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory()) {
        return false;
    }
    for (const auto& part : relative) {
        if (part == L"..") {
            return false;
        }
    }
    outRelative = std::move(relative);
    return true;
}

std::filesystem::path RequireValidatedRelativePath(std::string_view resourceName) {
    if (resourceName.empty()) {
        throw std::invalid_argument("Asset resource name must not be empty");
    }
    std::filesystem::path relative;
    if (!BuildValidatedRelativePath(resourceName, relative)) {
        throw std::invalid_argument(
            "Asset resource name must be a valid relative path inside assets/: " +
            std::string(resourceName));
    }
    return relative;
}

bool HasLooseAssetsDir(const std::filesystem::path& dir) noexcept {
    try {
        std::error_code ec;
        return !dir.empty() && std::filesystem::is_directory(dir, ec);
    } catch (...) {
        return false;
    }
}

std::optional<std::filesystem::path> FindLooseFile(const std::filesystem::path& relative) noexcept {
    try {
        const std::filesystem::path& exeDir = ExecutableDirectory();
        static const bool kHasExeAssets = !exeDir.empty() && HasLooseAssetsDir(exeDir / L"assets");
        if (kHasExeAssets) {
            const std::filesystem::path nextToExe = exeDir / L"assets" / relative;
            std::error_code error;
            if (std::filesystem::is_regular_file(nextToExe, error)) {
                return nextToExe;
            }
        }

        static const bool kHasCwdAssets = HasLooseAssetsDir(std::filesystem::path(L"assets"));
        if (kHasCwdAssets) {
            const std::filesystem::path fromWorkingDir = std::filesystem::path(L"assets") / relative;
            std::error_code error;
            if (std::filesystem::is_regular_file(fromWorkingDir, error)) {
                return fromWorkingDir;
            }
        }
    } catch (...) {
    }
    return std::nullopt;
}

bool ReadLooseFileBytes(const std::filesystem::path& filePath, std::vector<std::uint8_t>& outBytes) {
    const HANDLE handle = CreateFileW(
        filePath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }

    struct HandleGuard {
        HANDLE h;
        ~HandleGuard() { CloseHandle(h); }
    } guard{handle};

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(handle, &fileSize) || fileSize.QuadPart < 0) {
        throw std::runtime_error("Failed to query size of asset file: " + filePath.string());
    }

    const auto totalBytes = static_cast<std::uint64_t>(fileSize.QuadPart);
    if (totalBytes > std::numeric_limits<std::size_t>::max()) {
        throw std::runtime_error("Asset file exceeds addressable memory: " + filePath.string());
    }

    outBytes.resize(static_cast<std::size_t>(totalBytes));
    std::size_t offset = 0;
    while (offset < outBytes.size()) {
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(outBytes.size() - offset, 64u * 1024u * 1024u));
        DWORD bytesRead = 0;
        if (!ReadFile(handle, outBytes.data() + offset, chunk, &bytesRead, nullptr)) {
            outBytes.clear();
            throw std::runtime_error("Failed to read asset file: " + filePath.string());
        }
        if (bytesRead == 0) {
            outBytes.resize(offset);
            break;
        }
        offset += bytesRead;
    }
    return true;
}

struct MountedPackState {
    std::shared_mutex mutex;
    AssetPack pack;
};

MountedPackState& PackState() {
    static MountedPackState state;
    return state;
}

} // namespace

const std::filesystem::path& ExecutableDirectory() {
    static const std::filesystem::path kExeDir = ComputeExecutableDirectory();
    return kExeDir;
}

std::filesystem::path ResolveAssetPath(std::string_view resourceName) {
    const std::filesystem::path relative = RequireValidatedRelativePath(resourceName);
    if (auto found = FindLooseFile(relative)) {
        return std::move(*found);
    }
    throw std::runtime_error("Could not find asset: " + std::string(resourceName));
}

std::optional<std::filesystem::path> TryResolveLooseAssetPath(
    std::string_view resourceName) noexcept {
    try {
        std::filesystem::path relative;
        if (!BuildValidatedRelativePath(resourceName, relative)) {
            return std::nullopt;
        }
        return FindLooseFile(relative);
    } catch (...) {
        return std::nullopt;
    }
}

bool MountAssetPack(const std::filesystem::path& packPath) {
    AssetPack candidate;
    if (!candidate.Open(packPath)) {
        return false;
    }
    MountedPackState& state = PackState();
    std::unique_lock<std::shared_mutex> lock(state.mutex);
    state.pack = std::move(candidate);
    return true;
}

bool TryMountDefaultAssetPack() {
    const std::filesystem::path& exeDir = ExecutableDirectory();
    if (!exeDir.empty()) {
        const std::filesystem::path nextToExe = exeDir / L"assets.gpack";
        std::error_code ec;
        if (std::filesystem::is_regular_file(nextToExe, ec) && MountAssetPack(nextToExe)) {
            return true;
        }
    }

    const std::filesystem::path fromWorkingDir(L"assets.gpack");
    std::error_code ec;
    if (std::filesystem::is_regular_file(fromWorkingDir, ec) && MountAssetPack(fromWorkingDir)) {
        return true;
    }
    return false;
}

void UnmountAssetPack() noexcept {
    try {
        MountedPackState& state = PackState();
        std::unique_lock<std::shared_mutex> lock(state.mutex);
        state.pack.Close();
    } catch (...) {
    }
}

bool IsAssetPackMounted() noexcept {
    try {
        MountedPackState& state = PackState();
        std::shared_lock<std::shared_mutex> lock(state.mutex);
        return state.pack.IsOpen();
    } catch (...) {
        return false;
    }
}

bool ReadAssetBytes(std::string_view logicalPath, std::vector<std::uint8_t>& outBytes) {
    const std::filesystem::path relative = RequireValidatedRelativePath(logicalPath);

    // 1. Loose file override in assets/ takes precedence for fast dev iteration.
    if (const auto loosePath = FindLooseFile(relative)) {
        if (ReadLooseFileBytes(*loosePath, outBytes)) {
            return true;
        }
    }

    // 2. Fallback to mounted .gpack archive.
    MountedPackState& state = PackState();
    std::shared_lock<std::shared_mutex> lock(state.mutex);
    if (state.pack.IsOpen() && state.pack.ReadEntry(logicalPath, outBytes)) {
        return true;
    }

    outBytes.clear();
    return false;
}

std::vector<std::uint8_t> ReadAssetBytesOrThrow(std::string_view logicalPath) {
    std::vector<std::uint8_t> bytes;
    if (!ReadAssetBytes(logicalPath, bytes)) {
        throw std::runtime_error("Could not find asset: " + std::string(logicalPath));
    }
    return bytes;
}

bool AssetExists(std::string_view logicalPath) noexcept {
    try {
        std::filesystem::path relative;
        if (!BuildValidatedRelativePath(logicalPath, relative)) {
            return false;
        }
        if (FindLooseFile(relative).has_value()) {
            return true;
        }
        MountedPackState& state = PackState();
        std::shared_lock<std::shared_mutex> lock(state.mutex);
        return state.pack.IsOpen() && state.pack.Contains(logicalPath);
    } catch (...) {
        return false;
    }
}

} // namespace gck
