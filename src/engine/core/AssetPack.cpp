#include "core/AssetPack.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

namespace gck {
namespace {

void SetError(std::string* outError, std::string_view message) noexcept {
    if (!outError) {
        return;
    }
    try {
        outError->assign(message);
    } catch (...) {
    }
}

bool RangeFits(std::uint64_t offset, std::uint64_t size, std::size_t totalSize) noexcept {
    const auto total = static_cast<std::uint64_t>(totalSize);
    return offset <= total && size <= total - offset;
}

} // namespace

AssetPack::~AssetPack() {
    Close();
}

AssetPack::AssetPack(AssetPack&& other) noexcept
    : fileHandle_(std::exchange(other.fileHandle_, nullptr)),
      mappingHandle_(std::exchange(other.mappingHandle_, nullptr)),
      mappedData_(std::exchange(other.mappedData_, nullptr)),
      mappedSize_(std::exchange(other.mappedSize_, 0)),
      entries_(std::exchange(other.entries_, nullptr)),
      entryCount_(std::exchange(other.entryCount_, 0)),
      stringTable_(std::exchange(other.stringTable_, nullptr)),
      stringTableSize_(std::exchange(other.stringTableSize_, 0)) {}

AssetPack& AssetPack::operator=(AssetPack&& other) noexcept {
    if (this != &other) {
        Close();
        fileHandle_ = std::exchange(other.fileHandle_, nullptr);
        mappingHandle_ = std::exchange(other.mappingHandle_, nullptr);
        mappedData_ = std::exchange(other.mappedData_, nullptr);
        mappedSize_ = std::exchange(other.mappedSize_, 0);
        entries_ = std::exchange(other.entries_, nullptr);
        entryCount_ = std::exchange(other.entryCount_, 0);
        stringTable_ = std::exchange(other.stringTable_, nullptr);
        stringTableSize_ = std::exchange(other.stringTableSize_, 0);
    }
    return *this;
}

bool AssetPack::Open(const std::filesystem::path& packPath, std::string* outError) noexcept {
    Close();
    if (outError) {
        outError->clear();
    }

    if (packPath.empty()) {
        SetError(outError, "AssetPack path is empty");
        return false;
    }

    const HANDLE fileHandle = CreateFileW(
        packPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS,
        nullptr);
    if (fileHandle == INVALID_HANDLE_VALUE) {
        SetError(outError, "Failed to open .gpack file");
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(fileHandle, &fileSize) || fileSize.QuadPart < static_cast<LONGLONG>(sizeof(GpackHeader))) {
        CloseHandle(fileHandle);
        SetError(outError, ".gpack file is smaller than GpackHeader");
        return false;
    }

    const auto totalBytes = static_cast<std::uint64_t>(fileSize.QuadPart);
    if (totalBytes > std::numeric_limits<std::size_t>::max()) {
        CloseHandle(fileHandle);
        SetError(outError, ".gpack file exceeds addressable memory size");
        return false;
    }

    const HANDLE mappingHandle = CreateFileMappingW(fileHandle, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mappingHandle) {
        CloseHandle(fileHandle);
        SetError(outError, "CreateFileMappingW failed for .gpack");
        return false;
    }

    const void* view = MapViewOfFile(mappingHandle, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        CloseHandle(mappingHandle);
        CloseHandle(fileHandle);
        SetError(outError, "MapViewOfFile failed for .gpack");
        return false;
    }

    fileHandle_ = static_cast<void*>(fileHandle);
    mappingHandle_ = static_cast<void*>(mappingHandle);
    mappedData_ = static_cast<const std::uint8_t*>(view);
    mappedSize_ = static_cast<std::size_t>(totalBytes);

    GpackHeader header{};
    std::memcpy(&header, mappedData_, sizeof(GpackHeader));
    if (!ValidateAssetHeader(header.common, kGpackMagic, kGpackFormatVersion, sizeof(GpackHeader)) ||
        header.common.headerSize > mappedSize_) {
        Close();
        SetError(outError, "Invalid .gpack header magic or version");
        return false;
    }

    const std::uint64_t tocBytes = static_cast<std::uint64_t>(header.entryCount) * sizeof(GpackEntry);
    if (!RangeFits(header.tocOffset, tocBytes, mappedSize_)) {
        Close();
        SetError(outError, ".gpack TOC exceeds file bounds");
        return false;
    }
    if ((header.tocOffset % alignof(GpackEntry)) != 0) {
        Close();
        SetError(outError, ".gpack TOC offset is unaligned");
        return false;
    }
    if (!RangeFits(header.stringTableOffset, header.stringTableSize, mappedSize_)) {
        Close();
        SetError(outError, ".gpack string table exceeds file bounds");
        return false;
    }

    const auto* entries = (header.entryCount > 0)
        ? reinterpret_cast<const GpackEntry*>(mappedData_ + header.tocOffset)
        : nullptr;
    const auto* stringTable = (header.stringTableSize > 0)
        ? reinterpret_cast<const char*>(mappedData_ + header.stringTableOffset)
        : nullptr;
    const auto stringTableSize = static_cast<std::size_t>(header.stringTableSize);

    std::uint64_t prevHash = 0;
    for (std::uint32_t i = 0; i < header.entryCount; ++i) {
        const GpackEntry& e = entries[i];
        if (i > 0 && e.pathHash < prevHash) {
            Close();
            SetError(outError, ".gpack TOC entries are not sorted by pathHash");
            return false;
        }
        prevHash = e.pathHash;

        if (!RangeFits(e.dataOffset, e.dataSize, mappedSize_)) {
            Close();
            SetError(outError, ".gpack entry payload exceeds file bounds");
            return false;
        }
        if (e.pathOffset >= stringTableSize ||
            e.pathLength >= stringTableSize - e.pathOffset ||
            stringTable[e.pathOffset + e.pathLength] != '\0') {
            Close();
            SetError(outError, ".gpack entry path exceeds string table bounds");
            return false;
        }
        const std::string_view storedPath(stringTable + e.pathOffset, e.pathLength);
        if (HashAssetPath(storedPath) != e.pathHash) {
            Close();
            SetError(outError, ".gpack entry pathHash mismatch");
            return false;
        }
    }

    entries_ = entries;
    entryCount_ = header.entryCount;
    stringTable_ = stringTable;
    stringTableSize_ = stringTableSize;
    return true;
}

void AssetPack::Close() noexcept {
    if (mappedData_) {
        UnmapViewOfFile(mappedData_);
        mappedData_ = nullptr;
    }
    if (mappingHandle_) {
        CloseHandle(static_cast<HANDLE>(mappingHandle_));
        mappingHandle_ = nullptr;
    }
    if (fileHandle_) {
        CloseHandle(static_cast<HANDLE>(fileHandle_));
        fileHandle_ = nullptr;
    }
    mappedSize_ = 0;
    entries_ = nullptr;
    entryCount_ = 0;
    stringTable_ = nullptr;
    stringTableSize_ = 0;
}

const GpackEntry* AssetPack::FindEntryDesc(std::string_view logicalPath) const noexcept {
    if (!mappedData_ || !entries_ || entryCount_ == 0 || logicalPath.empty()) {
        return nullptr;
    }

    const std::uint64_t targetHash = HashAssetPath(logicalPath);
    const GpackEntry* const begin = entries_;
    const GpackEntry* const end = entries_ + entryCount_;

    const GpackEntry* it = std::lower_bound(
        begin, end, targetHash,
        [](const GpackEntry& entry, std::uint64_t hash) noexcept {
            return entry.pathHash < hash;
        });

    for (; it != end && it->pathHash == targetHash; ++it) {
        const std::string_view storedPath(stringTable_ + it->pathOffset, it->pathLength);
        if (AssetPathsEqual(storedPath, logicalPath)) {
            return it;
        }
    }
    return nullptr;
}

bool AssetPack::Contains(std::string_view logicalPath) const noexcept {
    return FindEntryDesc(logicalPath) != nullptr;
}

bool AssetPack::FindEntry(
    std::string_view logicalPath, std::span<const std::uint8_t>& outView) const noexcept {
    const GpackEntry* entry = FindEntryDesc(logicalPath);
    if (!entry) {
        outView = {};
        return false;
    }
    outView = std::span<const std::uint8_t>(
        mappedData_ + entry->dataOffset, static_cast<std::size_t>(entry->dataSize));
    return true;
}

std::span<const std::uint8_t> AssetPack::ViewEntry(std::string_view logicalPath) const noexcept {
    std::span<const std::uint8_t> view;
    FindEntry(logicalPath, view);
    return view;
}

bool AssetPack::ReadEntry(
    std::string_view logicalPath, std::vector<std::uint8_t>& outBytes) const {
    std::span<const std::uint8_t> view;
    if (!FindEntry(logicalPath, view)) {
        outBytes.clear();
        return false;
    }
    outBytes.resize(view.size());
    if (!view.empty()) {
        std::memcpy(outBytes.data(), view.data(), view.size());
    }
    return true;
}

std::string_view AssetPack::EntryPath(std::uint32_t index) const noexcept {
    if (!entries_ || index >= entryCount_) {
        return {};
    }
    const GpackEntry& e = entries_[index];
    return std::string_view(stringTable_ + e.pathOffset, e.pathLength);
}

const GpackEntry* AssetPack::EntryDesc(std::uint32_t index) const noexcept {
    if (!entries_ || index >= entryCount_) {
        return nullptr;
    }
    return &entries_[index];
}

} // namespace gck
