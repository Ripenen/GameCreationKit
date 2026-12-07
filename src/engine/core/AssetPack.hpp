#pragma once

#include "Export.hpp"
#include "core/AssetFormat.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gck {

// ============================================================================
// AssetPack: Memory-Mapped Read-Only .gpack Archive Reader (Engine.dll)
// ============================================================================
// Uses Win32 file mapping for near-zero-copy std::span<const std::uint8_t>
// access and O(log N) binary search over sorted FNV-1a path hashes with
// zero-allocation collision verification. Thread-safe for concurrent reads
// once opened.

class AssetPack final {
public:
    AssetPack() = default;
    GCK_ENGINE_API ~AssetPack();

    AssetPack(const AssetPack&) = delete;
    AssetPack& operator=(const AssetPack&) = delete;
    GCK_ENGINE_API AssetPack(AssetPack&& other) noexcept;
    GCK_ENGINE_API AssetPack& operator=(AssetPack&& other) noexcept;

    // Opens and validates a .gpack archive. Returns false on missing/invalid file.
    GCK_ENGINE_API bool Open(
        const std::filesystem::path& packPath, std::string* outError = nullptr) noexcept;

    GCK_ENGINE_API void Close() noexcept;

    bool IsOpen() const noexcept { return mappedData_ != nullptr; }
    std::uint32_t EntryCount() const noexcept { return entryCount_; }
    std::size_t FileSize() const noexcept { return mappedSize_; }

    GCK_ENGINE_API bool Contains(std::string_view logicalPath) const noexcept;

    // Zero-copy view into memory-mapped .gpack payload. Valid until Close()/destruction.
    GCK_ENGINE_API bool FindEntry(
        std::string_view logicalPath, std::span<const std::uint8_t>& outView) const noexcept;

    // Convenience wrapper returning empty span if not found.
    GCK_ENGINE_API std::span<const std::uint8_t> ViewEntry(
        std::string_view logicalPath) const noexcept;

    // Copies entry payload into outBytes. Returns false (and clears outBytes) if not found.
    GCK_ENGINE_API bool ReadEntry(
        std::string_view logicalPath, std::vector<std::uint8_t>& outBytes) const;

    // Inspection helpers for diagnostics/verification (0 <= index < EntryCount()).
    GCK_ENGINE_API std::string_view EntryPath(std::uint32_t index) const noexcept;
    GCK_ENGINE_API const GpackEntry* EntryDesc(std::uint32_t index) const noexcept;

private:
    const GpackEntry* FindEntryDesc(std::string_view logicalPath) const noexcept;

    void* fileHandle_ = nullptr;
    void* mappingHandle_ = nullptr;
    const std::uint8_t* mappedData_ = nullptr;
    std::size_t mappedSize_ = 0;
    const GpackEntry* entries_ = nullptr;
    std::uint32_t entryCount_ = 0;
    const char* stringTable_ = nullptr;
    std::size_t stringTableSize_ = 0;
};

// ============================================================================
// Standalone .gpack Archive Writers (Header-Only for GckCooker.exe & Tools)
// ============================================================================
// Do not require linking Engine.dll.

struct AssetPackSpanEntry {
    std::string_view logicalPath;
    std::span<const std::uint8_t> data;
    std::uint32_t flags = 0;
};

struct AssetPackMemoryEntry {
    std::string logicalPath;
    std::vector<std::uint8_t> data;
    std::uint32_t flags = 0;
};

struct AssetPackFileEntry {
    std::string logicalPath;
    std::filesystem::path filePath;
    std::uint32_t flags = 0;
};

namespace detail {

inline bool IsValidPackLogicalPath(std::string_view normalized) noexcept {
    if (normalized.empty()) {
        return false;
    }
    std::size_t start = 0;
    while (start <= normalized.size()) {
        const std::size_t slash = normalized.find('/', start);
        const std::size_t end = (slash == std::string_view::npos) ? normalized.size() : slash;
        const std::string_view segment = normalized.substr(start, end - start);
        if (segment == "..") {
            return false;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

inline void WriteZeroPadding(std::ofstream& out, std::uint64_t byteCount) {
    static constexpr std::array<char, 256> kZeros{};
    while (byteCount > 0) {
        const std::size_t chunk = static_cast<std::size_t>(
            std::min<std::uint64_t>(byteCount, kZeros.size()));
        out.write(kZeros.data(), static_cast<std::streamsize>(chunk));
        byteCount -= chunk;
    }
}

struct PreparedPackItem {
    std::string normalizedPath;
    std::uint64_t pathHash = 0;
    std::uint64_t dataSize = 0;
    std::uint32_t flags = 0;
    std::size_t sourceIndex = 0;
};

template <typename WritePayloadFn>
inline void WriteAssetPackInternal(
    const std::filesystem::path& outPath,
    std::vector<PreparedPackItem>& items,
    std::uint32_t dataAlignment,
    WritePayloadFn&& writePayload) {
    if (dataAlignment == 0 || (dataAlignment & (dataAlignment - 1u)) != 0) {
        throw std::invalid_argument("AssetPack dataAlignment must be a non-zero power of two");
    }
    if (items.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("AssetPack entry count exceeds uint32_t limit");
    }

    std::sort(items.begin(), items.end(), [](const PreparedPackItem& a, const PreparedPackItem& b) {
        if (a.pathHash != b.pathHash) {
            return a.pathHash < b.pathHash;
        }
        return a.normalizedPath < b.normalizedPath;
    });

    for (std::size_t i = 1; i < items.size(); ++i) {
        if (items[i - 1].normalizedPath == items[i].normalizedPath) {
            throw std::invalid_argument(
                "Duplicate logical path in AssetPack: " + items[i].normalizedPath);
        }
    }

    std::string stringTable;
    std::size_t totalStringBytes = 0;
    for (const PreparedPackItem& item : items) {
        totalStringBytes += item.normalizedPath.size() + 1;
    }
    stringTable.reserve(totalStringBytes);

    std::vector<GpackEntry> toc(items.size());
    const std::uint64_t tocOffset = sizeof(GpackHeader);
    const std::uint64_t tocBytes = static_cast<std::uint64_t>(toc.size()) * sizeof(GpackEntry);
    const std::uint64_t stringTableOffset = tocOffset + tocBytes;

    for (std::size_t i = 0; i < items.size(); ++i) {
        const PreparedPackItem& item = items[i];
        if (stringTable.size() > std::numeric_limits<std::uint32_t>::max() ||
            item.normalizedPath.size() > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("AssetPack string table exceeds uint32_t offset range");
        }
        toc[i].pathHash = item.pathHash;
        toc[i].dataSize = item.dataSize;
        toc[i].pathOffset = static_cast<std::uint32_t>(stringTable.size());
        toc[i].pathLength = static_cast<std::uint32_t>(item.normalizedPath.size());
        toc[i].flags = item.flags;
        toc[i].reserved = 0;

        stringTable.append(item.normalizedPath);
        stringTable.push_back('\0');
    }

    std::uint64_t cursor = AssetAlignUp(stringTableOffset + stringTable.size(), dataAlignment);
    for (std::size_t i = 0; i < items.size(); ++i) {
        toc[i].dataOffset = cursor;
        cursor = AssetAlignUp(cursor + toc[i].dataSize, dataAlignment);
    }

    GpackHeader header{};
    header.common = MakeAssetHeader(kGpackMagic, kGpackFormatVersion, 0u, sizeof(GpackHeader));
    header.entryCount = static_cast<std::uint32_t>(toc.size());
    header.dataAlignment = dataAlignment;
    header.tocOffset = tocOffset;
    header.stringTableOffset = stringTableOffset;
    header.stringTableSize = static_cast<std::uint64_t>(stringTable.size());

    if (outPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(outPath.parent_path(), ec);
        if (ec) {
            throw std::runtime_error("Failed to create parent directory for AssetPack: " + outPath.string());
        }
    }

    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("Failed to open AssetPack for writing: " + outPath.string());
    }

    out.write(reinterpret_cast<const char*>(&header), static_cast<std::streamsize>(sizeof(header)));
    if (!toc.empty()) {
        out.write(reinterpret_cast<const char*>(toc.data()), static_cast<std::streamsize>(tocBytes));
    }
    if (!stringTable.empty()) {
        out.write(stringTable.data(), static_cast<std::streamsize>(stringTable.size()));
    }

    std::uint64_t writtenPos = stringTableOffset + stringTable.size();
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (toc[i].dataOffset > writtenPos) {
            WriteZeroPadding(out, toc[i].dataOffset - writtenPos);
            writtenPos = toc[i].dataOffset;
        }
        writePayload(out, items[i].sourceIndex, toc[i].dataSize);
        writtenPos += toc[i].dataSize;
        if (!out) {
            throw std::runtime_error("Failed while writing AssetPack payload: " + items[i].normalizedPath);
        }
    }

    out.flush();
    if (!out) {
        throw std::runtime_error("Failed to flush AssetPack: " + outPath.string());
    }
}

} // namespace detail

inline void WriteAssetPack(
    const std::filesystem::path& outPath,
    std::span<const AssetPackSpanEntry> entries,
    std::uint32_t dataAlignment = kGpackDefaultAlignment) {
    std::vector<detail::PreparedPackItem> items;
    items.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        std::string norm = NormalizeAssetPath(entries[i].logicalPath);
        if (!detail::IsValidPackLogicalPath(norm)) {
            throw std::invalid_argument(
                "Invalid logical path in AssetPack: " + std::string(entries[i].logicalPath));
        }
        const std::uint64_t hash = HashAssetPath(norm);
        items.push_back({
            .normalizedPath = std::move(norm),
            .pathHash = hash,
            .dataSize = static_cast<std::uint64_t>(entries[i].data.size()),
            .flags = entries[i].flags,
            .sourceIndex = i,
        });
    }

    detail::WriteAssetPackInternal(
        outPath, items, dataAlignment,
        [&](std::ofstream& out, std::size_t srcIdx, std::uint64_t expectedSize) {
            if (expectedSize > 0) {
                out.write(
                    reinterpret_cast<const char*>(entries[srcIdx].data.data()),
                    static_cast<std::streamsize>(expectedSize));
            }
        });
}

inline void WriteAssetPack(
    const std::filesystem::path& outPath,
    std::span<const AssetPackMemoryEntry> entries,
    std::uint32_t dataAlignment = kGpackDefaultAlignment) {
    std::vector<AssetPackSpanEntry> spans;
    spans.reserve(entries.size());
    for (const AssetPackMemoryEntry& entry : entries) {
        spans.push_back({
            .logicalPath = entry.logicalPath,
            .data = entry.data,
            .flags = entry.flags,
        });
    }
    WriteAssetPack(outPath, spans, dataAlignment);
}

inline void WriteAssetPackFromFiles(
    const std::filesystem::path& outPath,
    std::span<const AssetPackFileEntry> entries,
    std::uint32_t dataAlignment = kGpackDefaultAlignment) {
    std::vector<detail::PreparedPackItem> items;
    items.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        std::string norm = NormalizeAssetPath(entries[i].logicalPath);
        if (!detail::IsValidPackLogicalPath(norm)) {
            throw std::invalid_argument(
                "Invalid logical path in AssetPack: " + entries[i].logicalPath);
        }
        std::error_code ec;
        const std::uint64_t fileSize = std::filesystem::file_size(entries[i].filePath, ec);
        if (ec) {
            throw std::runtime_error(
                "Failed to stat file for AssetPack: " + entries[i].filePath.string());
        }
        const std::uint64_t hash = HashAssetPath(norm);
        items.push_back({
            .normalizedPath = std::move(norm),
            .pathHash = hash,
            .dataSize = fileSize,
            .flags = entries[i].flags,
            .sourceIndex = i,
        });
    }

    std::vector<char> copyBuffer(64 * 1024);
    detail::WriteAssetPackInternal(
        outPath, items, dataAlignment,
        [&](std::ofstream& out, std::size_t srcIdx, std::uint64_t expectedSize) {
            if (expectedSize == 0) {
                return;
            }
            std::ifstream in(entries[srcIdx].filePath, std::ios::binary);
            if (!in) {
                throw std::runtime_error(
                    "Failed to open source file for AssetPack: " + entries[srcIdx].filePath.string());
            }
            std::uint64_t remaining = expectedSize;
            while (remaining > 0) {
                const std::size_t toRead = static_cast<std::size_t>(
                    std::min<std::uint64_t>(remaining, copyBuffer.size()));
                in.read(copyBuffer.data(), static_cast<std::streamsize>(toRead));
                const std::streamsize got = in.gcount();
                if (got <= 0) {
                    throw std::runtime_error(
                        "Unexpected EOF while packing file: " + entries[srcIdx].filePath.string());
                }
                out.write(copyBuffer.data(), got);
                remaining -= static_cast<std::uint64_t>(got);
            }
        });
}

} // namespace gck
