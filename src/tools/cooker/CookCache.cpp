#include "CookCache.hpp"

#include "CookerCommon.hpp"

#include <cstring>

namespace gck::cooker {
namespace {

constexpr char kCacheMagic[4]{'G', 'C', 'K', 'C'};

void AppendU32(std::vector<std::uint8_t>& buf, std::uint32_t v) {
    const std::size_t off = buf.size();
    buf.resize(off + sizeof(v));
    std::memcpy(buf.data() + off, &v, sizeof(v));
}

void AppendU64(std::vector<std::uint8_t>& buf, std::uint64_t v) {
    const std::size_t off = buf.size();
    buf.resize(off + sizeof(v));
    std::memcpy(buf.data() + off, &v, sizeof(v));
}

void AppendString(std::vector<std::uint8_t>& buf, std::string_view s) {
    AppendU32(buf, static_cast<std::uint32_t>(s.size()));
    if (!s.empty()) {
        const std::size_t off = buf.size();
        buf.resize(off + s.size());
        std::memcpy(buf.data() + off, s.data(), s.size());
    }
}

bool ReadU32(std::span<const std::uint8_t> data, std::size_t& cursor, std::uint32_t& out) noexcept {
    if (cursor + sizeof(out) > data.size()) {
        return false;
    }
    std::memcpy(&out, data.data() + cursor, sizeof(out));
    cursor += sizeof(out);
    return true;
}

bool ReadU64(std::span<const std::uint8_t> data, std::size_t& cursor, std::uint64_t& out) noexcept {
    if (cursor + sizeof(out) > data.size()) {
        return false;
    }
    std::memcpy(&out, data.data() + cursor, sizeof(out));
    cursor += sizeof(out);
    return true;
}

bool ReadString(std::span<const std::uint8_t> data, std::size_t& cursor, std::string& out) {
    std::uint32_t len = 0;
    if (!ReadU32(data, cursor, len) || cursor + len > data.size()) {
        return false;
    }
    out.assign(reinterpret_cast<const char*>(data.data() + cursor), len);
    cursor += len;
    return true;
}

} // namespace

bool CookCache::Load(const std::filesystem::path& cacheFilePath) {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();

    std::vector<std::uint8_t> bytes;
    if (!ReadFileBytes(cacheFilePath, bytes) || bytes.size() < 16) {
        return false;
    }
    if (std::memcmp(bytes.data(), kCacheMagic, 4) != 0) {
        return false;
    }

    std::size_t cursor = 4;
    std::uint32_t formatVer = 0;
    std::uint32_t schemaVer = 0;
    std::uint32_t entryCount = 0;
    if (!ReadU32(bytes, cursor, formatVer) || !ReadU32(bytes, cursor, schemaVer) || !ReadU32(bytes, cursor, entryCount)) {
        return false;
    }
    if (formatVer != kCacheFormatVersion || schemaVer != kCookerSchemaVersion) {
        return false;
    }

    if (entryCount > (bytes.size() - cursor) / 16u) {
        return false;
    }

    std::unordered_map<std::string, CookCacheEntry> loaded;
    loaded.reserve(entryCount);
    for (std::uint32_t i = 0; i < entryCount; ++i) {
        std::string key;
        CookCacheEntry entry;
        std::uint32_t depCount = 0;
        std::uint32_t outCount = 0;
        if (!ReadString(bytes, cursor, key) || !ReadU64(bytes, cursor, entry.inputHash) ||
            !ReadU32(bytes, cursor, depCount) ||
            depCount > (bytes.size() - cursor) / sizeof(std::uint32_t)) {
            return false;
        }
        entry.dependencyLogicalPaths.reserve(depCount);
        for (std::uint32_t d = 0; d < depCount; ++d) {
            std::string dep;
            if (!ReadString(bytes, cursor, dep)) {
                return false;
            }
            entry.dependencyLogicalPaths.push_back(std::move(dep));
        }
        if (!ReadU32(bytes, cursor, outCount) ||
            outCount > (bytes.size() - cursor) / sizeof(std::uint32_t)) {
            return false;
        }
        entry.outputLogicalPaths.reserve(outCount);
        for (std::uint32_t o = 0; o < outCount; ++o) {
            std::string outPath;
            if (!ReadString(bytes, cursor, outPath)) {
                return false;
            }
            entry.outputLogicalPaths.push_back(std::move(outPath));
        }
        loaded.emplace(std::move(key), std::move(entry));
    }

    entries_ = std::move(loaded);
    return true;
}

void CookCache::Save(const std::filesystem::path& cacheFilePath) const {
    std::lock_guard<std::mutex> lock(mutex_);

    std::vector<std::uint8_t> bytes;
    bytes.reserve(entries_.size() * 128 + 32);
    bytes.insert(bytes.end(), std::begin(kCacheMagic), std::end(kCacheMagic));
    AppendU32(bytes, kCacheFormatVersion);
    AppendU32(bytes, kCookerSchemaVersion);
    AppendU32(bytes, static_cast<std::uint32_t>(entries_.size()));

    for (const auto& [key, entry] : entries_) {
        AppendString(bytes, key);
        AppendU64(bytes, entry.inputHash);
        AppendU32(bytes, static_cast<std::uint32_t>(entry.dependencyLogicalPaths.size()));
        for (const std::string& dep : entry.dependencyLogicalPaths) {
            AppendString(bytes, dep);
        }
        AppendU32(bytes, static_cast<std::uint32_t>(entry.outputLogicalPaths.size()));
        for (const std::string& out : entry.outputLogicalPaths) {
            AppendString(bytes, out);
        }
    }

    WriteFileBytesAtomic(cacheFilePath, bytes);
}

bool CookCache::ComputeInputHash(
    std::uint32_t assetFormatVersion,
    const std::filesystem::path& sourceFile,
    const std::filesystem::path& srcRoot,
    const std::vector<std::string>& dependencyLogicalPaths,
    std::uint64_t& outHash) {
    std::vector<std::uint8_t> sourceBytes;
    if (!ReadFileBytes(sourceFile, sourceBytes)) {
        return false;
    }

    std::uint64_t h = kFnv1aOffsetBasis;
    const std::uint32_t versions[2]{kCookerSchemaVersion, assetFormatVersion};
    h = HashBytesFnv1a64({reinterpret_cast<const std::uint8_t*>(versions), sizeof(versions)}, h);
    h = HashBytesFnv1a64(sourceBytes, h);

    // Hash optional .import sidecar
    std::filesystem::path importPath = sourceFile;
    importPath += L".import";
    std::vector<std::uint8_t> importBytes;
    const std::uint8_t hasImport = ReadFileBytes(importPath, importBytes) ? 1u : 0u;
    h = HashBytesFnv1a64({&hasImport, 1}, h);
    if (hasImport) {
        h = HashBytesFnv1a64(importBytes, h);
    }

    // Hash every dependency in deterministic order
    const std::uint32_t depCount = static_cast<std::uint32_t>(dependencyLogicalPaths.size());
    h = HashBytesFnv1a64({reinterpret_cast<const std::uint8_t*>(&depCount), sizeof(depCount)}, h);
    std::vector<std::uint8_t> depBytes;
    for (const std::string& depLogical : dependencyLogicalPaths) {
        h = HashStringFnv1a64(depLogical, h);
        const std::filesystem::path depPath = (srcRoot / std::filesystem::path(Utf8ToWide(depLogical))).lexically_normal();
        if (!ReadFileBytes(depPath, depBytes)) {
            return false;
        }
        const std::uint64_t depSize = static_cast<std::uint64_t>(depBytes.size());
        h = HashBytesFnv1a64({reinterpret_cast<const std::uint8_t*>(&depSize), sizeof(depSize)}, h);
        h = HashBytesFnv1a64(depBytes, h);
    }

    outHash = h;
    return true;
}

bool CookCache::TryReuseCached(
    std::string_view sourceLogicalPath,
    std::uint32_t assetFormatVersion,
    const std::filesystem::path& sourceFile,
    const std::filesystem::path& srcRoot,
    const std::filesystem::path& outRoot,
    std::vector<std::string>& outExistingOutputs) const {
    const std::string key = ToLowerAscii(NormalizeLogicalPath(sourceLogicalPath));
    CookCacheEntry cached;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(key);
        if (it == entries_.end()) {
            return false;
        }
        cached = it->second;
    }

    if (cached.outputLogicalPaths.empty()) {
        return false;
    }

    // Verify all expected output files still exist on disk
    for (const std::string& outLogical : cached.outputLogicalPaths) {
        const std::filesystem::path outPath = outRoot / std::filesystem::path(Utf8ToWide(outLogical));
        std::error_code ec;
        if (!std::filesystem::is_regular_file(outPath, ec) || ec) {
            return false;
        }
    }

    std::uint64_t currentHash = 0;
    if (!ComputeInputHash(assetFormatVersion, sourceFile, srcRoot, cached.dependencyLogicalPaths, currentHash)) {
        return false;
    }
    if (currentHash != cached.inputHash) {
        return false;
    }

    outExistingOutputs = std::move(cached.outputLogicalPaths);
    return true;
}

void CookCache::Record(
    std::string_view sourceLogicalPath,
    std::uint64_t inputHash,
    std::vector<std::string> dependencyLogicalPaths,
    std::vector<std::string> outputLogicalPaths) {
    const std::string key = ToLowerAscii(NormalizeLogicalPath(sourceLogicalPath));
    std::lock_guard<std::mutex> lock(mutex_);
    entries_[key] = CookCacheEntry{
        .inputHash = inputHash,
        .dependencyLogicalPaths = std::move(dependencyLogicalPaths),
        .outputLogicalPaths = std::move(outputLogicalPaths),
    };
}

std::uint64_t CookCache::GetStoredHash(std::string_view key) const {
    const std::string normKey = ToLowerAscii(NormalizeLogicalPath(key));
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(normKey);
    return (it != entries_.end()) ? it->second.inputHash : 0ull;
}

} // namespace gck::cooker
