#pragma once

// Pure C++20 binary asset format contract shared between GckCooker.exe (offline)
// and Engine.dll (runtime). Zero NRI, Win32, or third-party header dependencies.
//
// All multi-byte integers and IEEE-754 floats are little-endian.
// Unless explicitly noted as a string-table offset, every *Offset field is a byte
// offset from the start of the enclosing asset file.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace gck {

// ============================================================================
// Common Header, Versioning & Sentinels
// ============================================================================

inline constexpr std::uint32_t kGtexFormatVersion = 1;
inline constexpr std::uint32_t kGmdlFormatVersion = 1;
inline constexpr std::uint32_t kGskelFormatVersion = 1;
inline constexpr std::uint32_t kGanimFormatVersion = 1;
inline constexpr std::uint32_t kGpackFormatVersion = 1;
inline constexpr std::uint32_t kGcfgFormatVersion = 1;

inline constexpr char kGtexMagic[4] = {'G', 'T', 'E', 'X'};
inline constexpr char kGmdlMagic[4] = {'G', 'M', 'D', 'L'};
inline constexpr char kGskelMagic[4] = {'G', 'S', 'K', 'L'};
inline constexpr char kGanimMagic[4] = {'G', 'A', 'N', 'M'};
inline constexpr char kGpackMagic[4] = {'G', 'P', 'C', 'K'};
inline constexpr char kGcfgMagic[4] = {'G', 'C', 'F', 'G'};

inline constexpr std::uint32_t kAssetInvalidOffset = 0xFFFFFFFFu;
inline constexpr std::uint32_t kAssetInvalidIndex = 0xFFFFFFFFu;

struct AssetHeader {
    char magic[4]{};
    std::uint32_t version = 0;
    std::uint32_t flags = 0;
    std::uint32_t headerSize = 0;
};

static_assert(sizeof(AssetHeader) == 16, "AssetHeader must be 16 bytes");
static_assert(std::is_trivially_copyable_v<AssetHeader>);

constexpr AssetHeader MakeAssetHeader(
    const char (&magic)[4],
    std::uint32_t version,
    std::uint32_t flags,
    std::uint32_t headerSize) noexcept {
    AssetHeader hdr{};
    hdr.magic[0] = magic[0];
    hdr.magic[1] = magic[1];
    hdr.magic[2] = magic[2];
    hdr.magic[3] = magic[3];
    hdr.version = version;
    hdr.flags = flags;
    hdr.headerSize = headerSize;
    return hdr;
}

constexpr bool ValidateAssetHeader(
    const AssetHeader& hdr,
    const char (&expectedMagic)[4],
    std::uint32_t expectedVersion,
    std::uint32_t minHeaderSize) noexcept {
    return hdr.magic[0] == expectedMagic[0] &&
           hdr.magic[1] == expectedMagic[1] &&
           hdr.magic[2] == expectedMagic[2] &&
           hdr.magic[3] == expectedMagic[3] &&
           hdr.version == expectedVersion &&
           hdr.headerSize >= minHeaderSize;
}

constexpr std::uint64_t AssetAlignUp(std::uint64_t value, std::uint64_t alignment) noexcept {
    if (alignment <= 1) {
        return value;
    }
    const std::uint64_t mask = alignment - 1;
    return (value + mask) & ~mask;
}

// ============================================================================
// Path Normalization, Hashing & Safe String-Table Access
// ============================================================================

namespace detail {

inline constexpr std::uint64_t kFnv1a64OffsetBasis = 14695981039346656037ULL;
inline constexpr std::uint64_t kFnv1a64Prime = 1099511628211ULL;

constexpr std::uint64_t Fnv1a64FeedByte(std::uint64_t hash, std::uint8_t byte) noexcept {
    hash ^= static_cast<std::uint64_t>(byte);
    hash *= kFnv1a64Prime;
    return hash;
}

constexpr int NextNormalizedAssetChar(
    std::string_view path,
    std::size_t& idx,
    bool& emittedAny,
    bool& prevSlash,
    bool toLower) noexcept {
    while (idx < path.size()) {
        char c = path[idx];
        if (c == '\\') {
            c = '/';
        }
        if (!emittedAny) {
            if (c == '/') {
                ++idx;
                continue;
            }
            if (c == '.' && (idx + 1 < path.size()) &&
                (path[idx + 1] == '/' || path[idx + 1] == '\\')) {
                idx += 2;
                continue;
            }
        }
        ++idx;
        if (c == '/') {
            if (prevSlash) {
                continue;
            }
            prevSlash = true;
            emittedAny = true;
            return '/';
        }
        prevSlash = false;
        emittedAny = true;
        if (toLower && c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        return static_cast<unsigned char>(c);
    }
    return -1;
}

constexpr bool AsciiEqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

} // namespace detail

// FNV-1a 64-bit hash over normalized logical asset path:
// '\' -> '/', strips leading '/' and './', collapses '//', lowercases ASCII.
// Zero allocations and constexpr-evaluatable.
constexpr std::uint64_t HashAssetPath(std::string_view path) noexcept {
    std::uint64_t hash = detail::kFnv1a64OffsetBasis;
    std::size_t idx = 0;
    bool emittedAny = false;
    bool prevSlash = false;
    for (;;) {
        const int ch = detail::NextNormalizedAssetChar(path, idx, emittedAny, prevSlash, true);
        if (ch < 0) {
            break;
        }
        hash = detail::Fnv1a64FeedByte(hash, static_cast<std::uint8_t>(ch));
    }
    return hash;
}

// Zero-allocation comparison of two logical asset paths under the exact same
// normalization rules as HashAssetPath().
constexpr bool AssetPathsEqual(std::string_view a, std::string_view b) noexcept {
    std::size_t idxA = 0;
    std::size_t idxB = 0;
    bool emittedA = false;
    bool emittedB = false;
    bool prevSlashA = false;
    bool prevSlashB = false;
    for (;;) {
        const int chA = detail::NextNormalizedAssetChar(a, idxA, emittedA, prevSlashA, true);
        const int chB = detail::NextNormalizedAssetChar(b, idxB, emittedB, prevSlashB, true);
        if (chA != chB) {
            return false;
        }
        if (chA < 0) {
            return true;
        }
    }
}

// Produces the canonical normalized asset path string matching HashAssetPath().
inline std::string NormalizeAssetPath(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    std::size_t idx = 0;
    bool emittedAny = false;
    bool prevSlash = false;
    for (;;) {
        const int ch = detail::NextNormalizedAssetChar(path, idx, emittedAny, prevSlash, true);
        if (ch < 0) {
            break;
        }
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

// Normalizes separators and strips leading '/' or './' while preserving readable casing.
inline std::string CleanAssetPath(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    std::size_t idx = 0;
    bool emittedAny = false;
    bool prevSlash = false;
    for (;;) {
        const int ch = detail::NextNormalizedAssetChar(path, idx, emittedAny, prevSlash, false);
        if (ch < 0) {
            break;
        }
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

constexpr bool IsConfigJsonPath(std::string_view path) noexcept {
    auto endsWithCI = [](std::string_view text, std::string_view suffix) noexcept -> bool {
        return text.size() >= suffix.size() &&
               detail::AsciiEqualsIgnoreCase(text.substr(text.size() - suffix.size()), suffix);
    };
    if (!endsWithCI(path, ".json")) {
        return false;
    }
    return !endsWithCI(path, ".ik.json") &&
           !endsWithCI(path, ".scene.json") &&
           !endsWithCI(path, ".cutscene.json");
}

// Maps raw source asset extensions to their cooked runtime equivalents:
//   .png/.jpg/.jpeg/.tga/.bmp -> .gtex
//   .glb/.gltf/.fbx/.obj      -> .gmdl
//   config .json              -> .gcfg (excluding .ik.json/.scene.json/.cutscene.json)
// Already-cooked (.gtex/.gmdl/.gskel/.ganim/.gcfg) and passthrough (.wav/.ttf/.ini)
// paths are returned cleaned with their original extension intact.
inline std::string MapSourceToCookedPath(std::string_view logicalPath) {
    std::string cleaned = CleanAssetPath(logicalPath);
    const std::size_t slashPos = cleaned.find_last_of('/');
    const std::size_t dotPos = cleaned.find_last_of('.');
    if (dotPos == std::string::npos || (slashPos != std::string::npos && dotPos < slashPos)) {
        return cleaned;
    }

    const std::string_view ext(cleaned.data() + dotPos, cleaned.size() - dotPos);
    if (detail::AsciiEqualsIgnoreCase(ext, ".png") ||
        detail::AsciiEqualsIgnoreCase(ext, ".jpg") ||
        detail::AsciiEqualsIgnoreCase(ext, ".jpeg") ||
        detail::AsciiEqualsIgnoreCase(ext, ".tga") ||
        detail::AsciiEqualsIgnoreCase(ext, ".bmp")) {
        cleaned.replace(dotPos, ext.size(), ".gtex");
    } else if (detail::AsciiEqualsIgnoreCase(ext, ".glb") ||
               detail::AsciiEqualsIgnoreCase(ext, ".gltf") ||
               detail::AsciiEqualsIgnoreCase(ext, ".fbx") ||
               detail::AsciiEqualsIgnoreCase(ext, ".obj") ||
               detail::AsciiEqualsIgnoreCase(ext, ".blend")) {
        cleaned.replace(dotPos, ext.size(), ".gmdl");
    } else if (IsConfigJsonPath(cleaned)) {
        cleaned.replace(dotPos, ext.size(), ".gcfg");
    }
    return cleaned;
}

static_assert(HashAssetPath("textures/vehicles/Paint_Albedo.gtex") ==
              HashAssetPath("./TEXTURES\\vehicles//paint_albedo.gtex"));
static_assert(AssetPathsEqual("textures/vehicles/Paint_Albedo.gtex",
                              "/./TEXTURES\\vehicles//paint_albedo.gtex"));
static_assert(!AssetPathsEqual("textures/a.gtex", "textures/b.gtex"));

// Bounds-checked reader for null-terminated UTF-8 strings in an asset string table.
// Returns empty string_view if strOffset == kAssetInvalidOffset or out of bounds.
inline std::string_view ReadAssetString(
    std::span<const std::uint8_t> fileBytes,
    std::uint64_t stringTableOffset,
    std::uint64_t stringTableSize,
    std::uint32_t strOffset) noexcept {
    if (strOffset == kAssetInvalidOffset) {
        return {};
    }
    if (stringTableOffset > fileBytes.size() ||
        stringTableSize > fileBytes.size() - stringTableOffset ||
        strOffset >= stringTableSize) {
        return {};
    }
    const char* base = reinterpret_cast<const char*>(fileBytes.data() + stringTableOffset + strOffset);
    const std::size_t maxLen = static_cast<std::size_t>(stringTableSize - strOffset);
    const void* nul = std::memchr(base, '\0', maxLen);
    if (!nul) {
        return {};
    }
    const std::size_t len = static_cast<std::size_t>(static_cast<const char*>(nul) - base);
    return std::string_view(base, len);
}

// Deterministic 64-bit compatibility hash computed from ozz joint names and parent indices.
// Both GckCooker and Engine.dll call this on ozz::animation::Skeleton::joint_names()/joint_parents().
inline std::uint64_t ComputeSkeletonHash(
    const char* const* jointNames,
    const std::int16_t* jointParents,
    std::size_t jointCount) noexcept {
    std::uint64_t hash = detail::kFnv1a64OffsetBasis;
    const auto feedU32 = [&hash](std::uint32_t v) noexcept {
        hash = detail::Fnv1a64FeedByte(hash, static_cast<std::uint8_t>(v & 0xFFu));
        hash = detail::Fnv1a64FeedByte(hash, static_cast<std::uint8_t>((v >> 8) & 0xFFu));
        hash = detail::Fnv1a64FeedByte(hash, static_cast<std::uint8_t>((v >> 16) & 0xFFu));
        hash = detail::Fnv1a64FeedByte(hash, static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    };

    feedU32(static_cast<std::uint32_t>(jointCount));
    for (std::size_t i = 0; i < jointCount; ++i) {
        const std::int16_t parent = jointParents ? jointParents[i] : static_cast<std::int16_t>(-1);
        feedU32(static_cast<std::uint32_t>(static_cast<std::int32_t>(parent)));
        const char* name = (jointNames && jointNames[i]) ? jointNames[i] : "";
        for (const char* p = name; *p != '\0'; ++p) {
            hash = detail::Fnv1a64FeedByte(hash, static_cast<std::uint8_t>(*p));
        }
        hash = detail::Fnv1a64FeedByte(hash, 0u);
    }
    return hash;
}

// ============================================================================
// .gtex (Cooked 2D Texture with Pre-Baked Mipmaps & BCn Compression)
// ============================================================================
// Binary layout:
//   [0 .. header.common.headerSize)              : GtexHeader
//   [header.common.headerSize .. +N*32)          : GtexMipDesc[arrayLayers * mipCount]
//                                                  indexed as [layer * mipCount + mip]
//   [mip.dataOffset .. +mip.dataSize)            : Raw or BCn mip payload (16B aligned recommended)

enum class GtexPixelFormat : std::uint32_t {
    Unknown = 0,
    RGBA8_SRGB = 1,
    RGBA8_UNORM = 2,
    BC1_RGBA_SRGB = 3,
    BC1_RGBA_UNORM = 4,
    BC4_UNORM = 5,
    BC5_UNORM = 6,
    BC7_RGBA_SRGB = 7,
    BC7_RGBA_UNORM = 8,
};

enum class GtexFlags : std::uint32_t {
    None = 0,
    NormalMapBC5 = 1u << 0,       // Tangent-space XY in RG, Z reconstructed in shader
    Srgb = 1u << 1,               // Format uses sRGB transfer curve
    PremultipliedAlpha = 1u << 2, // RGB channels premultiplied by alpha
};

constexpr GtexFlags operator|(GtexFlags a, GtexFlags b) noexcept {
    return static_cast<GtexFlags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

constexpr GtexFlags operator&(GtexFlags a, GtexFlags b) noexcept {
    return static_cast<GtexFlags>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}

constexpr bool HasGtexFlag(std::uint32_t mask, GtexFlags flag) noexcept {
    return (mask & static_cast<std::uint32_t>(flag)) != 0;
}

struct GtexHeader {
    AssetHeader common;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t mipCount = 0;
    std::uint32_t arrayLayers = 1;
    GtexPixelFormat format = GtexPixelFormat::Unknown;
    std::uint32_t flags = 0; // GtexFlags bitmask (mirrored with common.flags)
};

static_assert(sizeof(GtexHeader) == 40, "GtexHeader must be 40 bytes");
static_assert(std::is_trivially_copyable_v<GtexHeader>);

struct GtexMipDesc {
    std::uint64_t dataOffset = 0; // Byte offset from start of .gtex file
    std::uint64_t dataSize = 0;   // Byte size of this mip slice
    std::uint32_t rowPitch = 0;   // Bytes per pixel row (RGBA8) or per 4x4 block row (BCn)
    std::uint32_t width = 0;      // Pixel width (>= 1)
    std::uint32_t height = 0;     // Pixel height (>= 1)
    std::uint32_t rowCount = 0;   // Pixel rows (RGBA8) or block rows (height + 3) / 4 (BCn)
};

static_assert(sizeof(GtexMipDesc) == 32, "GtexMipDesc must be 32 bytes");
static_assert(std::is_trivially_copyable_v<GtexMipDesc>);

constexpr bool GtexIsBlockCompressed(GtexPixelFormat format) noexcept {
    switch (format) {
        case GtexPixelFormat::BC1_RGBA_SRGB:
        case GtexPixelFormat::BC1_RGBA_UNORM:
        case GtexPixelFormat::BC4_UNORM:
        case GtexPixelFormat::BC5_UNORM:
        case GtexPixelFormat::BC7_RGBA_SRGB:
        case GtexPixelFormat::BC7_RGBA_UNORM:
            return true;
        case GtexPixelFormat::Unknown:
        case GtexPixelFormat::RGBA8_SRGB:
        case GtexPixelFormat::RGBA8_UNORM:
        default:
            return false;
    }
}

constexpr bool GtexIsSrgb(GtexPixelFormat format) noexcept {
    switch (format) {
        case GtexPixelFormat::RGBA8_SRGB:
        case GtexPixelFormat::BC1_RGBA_SRGB:
        case GtexPixelFormat::BC7_RGBA_SRGB:
            return true;
        default:
            return false;
    }
}

// Bytes per 4x4 block for BCn formats, or bytes per pixel for uncompressed formats.
constexpr std::uint32_t GtexBlockBytes(GtexPixelFormat format) noexcept {
    switch (format) {
        case GtexPixelFormat::RGBA8_SRGB:
        case GtexPixelFormat::RGBA8_UNORM:
            return 4;
        case GtexPixelFormat::BC1_RGBA_SRGB:
        case GtexPixelFormat::BC1_RGBA_UNORM:
        case GtexPixelFormat::BC4_UNORM:
            return 8;
        case GtexPixelFormat::BC5_UNORM:
        case GtexPixelFormat::BC7_RGBA_SRGB:
        case GtexPixelFormat::BC7_RGBA_UNORM:
            return 16;
        case GtexPixelFormat::Unknown:
        default:
            return 0;
    }
}

constexpr std::uint32_t GtexRowPitch(GtexPixelFormat format, std::uint32_t width) noexcept {
    if (width == 0) {
        return 0;
    }
    const std::uint32_t blockBytes = GtexBlockBytes(format);
    if (blockBytes == 0) {
        return 0;
    }
    if (GtexIsBlockCompressed(format)) {
        const std::uint32_t blocksX = (width + 3u) / 4u;
        return blocksX * blockBytes;
    }
    return width * blockBytes;
}

constexpr std::uint32_t GtexRowCount(GtexPixelFormat format, std::uint32_t height) noexcept {
    if (height == 0) {
        return 0;
    }
    if (GtexIsBlockCompressed(format)) {
        return (height + 3u) / 4u;
    }
    return height;
}

constexpr std::uint64_t GtexSliceSize(
    GtexPixelFormat format, std::uint32_t width, std::uint32_t height) noexcept {
    return static_cast<std::uint64_t>(GtexRowPitch(format, width)) *
           static_cast<std::uint64_t>(GtexRowCount(format, height));
}

// ============================================================================
// .gmdl (Cooked 3D Model: Materials, Parts, LOD Meshes, Skeleton/Anim Refs)
// ============================================================================
// Binary layout:
//   GmdlHeader
//   GmdlMaterial[materialCount]       at materialsOffset
//   GmdlPart[partCount]               at partsOffset
//   GmdlMesh[meshCount]               at meshesOffset
//   uint32_t[skeletonPathCount]       at skeletonPathsOffset  (offsets into stringTable -> .gskel)
//   uint32_t[animationPathCount]      at animationPathsOffset (offsets into stringTable -> .ganim)
//   char[stringTableSize]             at stringTableOffset    (null-terminated UTF-8 strings)
//   uint8_t[dataBlobSize]             at dataBlobOffset       (vertex/index/skin buffers)

inline constexpr std::uint32_t kGmdlMaxLods = 4;
inline constexpr std::uint32_t kGmdlVertexStride = 48;     // sizeof(Vertex3D)
inline constexpr std::uint32_t kGmdlSkinWeightStride = 12; // sizeof(SkinVertexWeights)
inline constexpr std::uint32_t kGmdlIndexStride = 4;       // sizeof(uint32_t)

enum class GmdlFlags : std::uint32_t {
    None = 0,
    MeshoptCompressed = 1u << 0, // Vertex, index, and skin buffers are meshopt-encoded
};

constexpr GmdlFlags operator|(GmdlFlags a, GmdlFlags b) noexcept {
    return static_cast<GmdlFlags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

constexpr GmdlFlags operator&(GmdlFlags a, GmdlFlags b) noexcept {
    return static_cast<GmdlFlags>(static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}

constexpr bool HasGmdlFlag(std::uint32_t mask, GmdlFlags flag) noexcept {
    return (mask & static_cast<std::uint32_t>(flag)) != 0;
}

struct GmdlHeader {
    AssetHeader common;

    float boundsMin[3]{0.0f, 0.0f, 0.0f};
    float boundsMax[3]{0.0f, 0.0f, 0.0f};

    std::uint32_t materialCount = 0;
    std::uint32_t partCount = 0;
    std::uint32_t meshCount = 0;
    std::uint32_t skeletonPathCount = 0;
    std::uint32_t animationPathCount = 0;
    std::uint32_t reserved = 0;

    std::uint64_t materialsOffset = 0;
    std::uint64_t partsOffset = 0;
    std::uint64_t meshesOffset = 0;
    std::uint64_t skeletonPathsOffset = 0;
    std::uint64_t animationPathsOffset = 0;
    std::uint64_t stringTableOffset = 0;
    std::uint64_t stringTableSize = 0;
    std::uint64_t dataBlobOffset = 0;
    std::uint64_t dataBlobSize = 0;
};

static_assert(sizeof(GmdlHeader) == 136, "GmdlHeader must be 136 bytes");
static_assert(std::is_trivially_copyable_v<GmdlHeader>);

struct GmdlMaterial {
    float albedo[3]{1.0f, 1.0f, 1.0f};
    float metallic = 0.0f;
    float roughness = 0.5f;
    float ao = 1.0f;
    float normalStrength = 1.0f;
    float emissive[3]{0.0f, 0.0f, 0.0f};
    float uvScale[2]{1.0f, 1.0f};

    // Offsets into GmdlHeader stringTable (kAssetInvalidOffset if unused).
    std::uint32_t nameOffset = kAssetInvalidOffset;
    std::uint32_t albedoTexOffset = kAssetInvalidOffset; // Logical .gtex path
    std::uint32_t normalTexOffset = kAssetInvalidOffset; // Logical .gtex path
    std::uint32_t ormTexOffset = kAssetInvalidOffset;    // Logical .gtex path

    std::uint8_t castShadows = 1;
    std::uint8_t receiveShadows = 1;
    std::uint8_t illuminationEnabled = 1;
    std::uint8_t flags = 0;
};

static_assert(sizeof(GmdlMaterial) == 68, "GmdlMaterial must be 68 bytes");
static_assert(std::is_trivially_copyable_v<GmdlMaterial>);

struct GmdlPart {
    std::uint32_t nameOffset = kAssetInvalidOffset; // Offset into GmdlHeader stringTable
    std::uint32_t meshIndex = kAssetInvalidIndex;
    std::uint32_t materialIndex = kAssetInvalidIndex;
    std::int32_t skinIndex = -1; // -1 = unskinned, >=0 indexes skeletonPaths

    float localPosition[3]{0.0f, 0.0f, 0.0f};
    float localRotation[4]{0.0f, 0.0f, 0.0f, 1.0f}; // Quaternion (x, y, z, w)
    float localScale[3]{1.0f, 1.0f, 1.0f};
};

static_assert(sizeof(GmdlPart) == 56, "GmdlPart must be 56 bytes");
static_assert(std::is_trivially_copyable_v<GmdlPart>);

struct GmdlLodRange {
    std::uint32_t baseIndex = 0;  // Starting index in decoded uint32_t index buffer
    std::uint32_t indexCount = 0; // Number of indices in this LOD
    float minScreenSize = 0.0f;   // Minimum projected bounding-sphere size / viewport height
};

static_assert(sizeof(GmdlLodRange) == 12, "GmdlLodRange must be 12 bytes");
static_assert(std::is_trivially_copyable_v<GmdlLodRange>);

struct GmdlMesh {
    std::uint32_t vertexCount = 0;
    std::uint32_t totalIndexCount = 0; // Sum of lods[0..lodCount-1].indexCount
    std::uint32_t lodCount = 0;        // 1..kGmdlMaxLods
    std::uint32_t hasSkinning = 0;     // 0 = static, 1 = has SkinVertexWeights[vertexCount]

    GmdlLodRange lods[kGmdlMaxLods]{};

    float boundingCenter[3]{0.0f, 0.0f, 0.0f};
    float boundingRadius = 0.0f;

    // Byte offsets from start of .gmdl file (0 when absent).
    // When GmdlFlags::MeshoptCompressed is set, buffers are encoded via
    // meshopt_encodeVertexBuffer / meshopt_encodeIndexBuffer (concatenated LOD indices);
    // otherwise raw Vertex3D (48B), uint32_t (4B), SkinVertexWeights (12B).
    std::uint64_t vertexDataOffset = 0;
    std::uint64_t vertexDataSize = 0;
    std::uint64_t indexDataOffset = 0;
    std::uint64_t indexDataSize = 0;
    std::uint64_t skinDataOffset = 0;
    std::uint64_t skinDataSize = 0;
};

static_assert(sizeof(GmdlMesh) == 128, "GmdlMesh must be 128 bytes");
static_assert(std::is_trivially_copyable_v<GmdlMesh>);

// ============================================================================
// .gskel (Cooked Runtime Ozz Skeleton + Skin Palette Mapping & IBMs)
// ============================================================================
// Binary layout:
//   GskelHeader
//   int32_t[skinJointCount]       at skinJointIndicesOffset    (maps skin palette slot -> ozz joint index)
//   float[skinJointCount][16]     at inverseBindMatricesOffset (column-major 4x4 Mat4)
//   uint8_t[ozzBlobSize]          at ozzBlobOffset             (raw ozz::animation::Skeleton IArchive bytes)

struct GskelHeader {
    AssetHeader common;
    std::uint64_t skeletonHash = 0; // ComputeSkeletonHash() of ozz joint names + parents
    std::uint32_t skinJointCount = 0;
    std::uint32_t reserved = 0;
    std::uint64_t skinJointIndicesOffset = 0;
    std::uint64_t inverseBindMatricesOffset = 0;
    std::uint64_t ozzBlobOffset = 0;
    std::uint64_t ozzBlobSize = 0;
};

static_assert(sizeof(GskelHeader) == 64, "GskelHeader must be 64 bytes");
static_assert(std::is_trivially_copyable_v<GskelHeader>);

// ============================================================================
// .ganim (Cooked Runtime Ozz Animation Clip + Timeline Events)
// ============================================================================
// Binary layout:
//   GanimHeader
//   GanimEvent[eventCount]        at eventsOffset
//   char[stringTableSize]         at stringTableOffset (clip name + event names, null-terminated UTF-8)
//   uint8_t[ozzBlobSize]          at ozzBlobOffset     (raw ozz::animation::Animation IArchive bytes)

struct GanimEvent {
    float timeSeconds = 0.0f;
    std::uint32_t nameOffset = kAssetInvalidOffset; // Offset into Ganim string table
};

static_assert(sizeof(GanimEvent) == 8, "GanimEvent must be 8 bytes");
static_assert(std::is_trivially_copyable_v<GanimEvent>);

struct GanimHeader {
    AssetHeader common;
    std::uint64_t skeletonHash = 0; // Target skeleton compatibility hash (0 = unchecked)
    float duration = 0.0f;
    std::uint32_t eventCount = 0;
    std::uint32_t nameOffset = kAssetInvalidOffset; // Clip name offset in string table
    std::uint32_t reserved = 0;
    std::uint64_t eventsOffset = 0;
    std::uint64_t stringTableOffset = 0;
    std::uint64_t stringTableSize = 0;
    std::uint64_t ozzBlobOffset = 0;
    std::uint64_t ozzBlobSize = 0;
};

static_assert(sizeof(GanimHeader) == 80, "GanimHeader must be 80 bytes");
static_assert(std::is_trivially_copyable_v<GanimHeader>);

// ============================================================================
// .gpack (Single-File Read-Only Asset Archive for Fast Shipping & VFS Lookup)
// ============================================================================
// Binary layout:
//   GpackHeader
//   GpackEntry[entryCount]        at tocOffset (sorted ascending by pathHash)
//   char[stringTableSize]         at stringTableOffset (normalized lowercase UTF-8 paths, null-terminated)
//   aligned asset payloads        each at entry.dataOffset (aligned to dataAlignment, default 16)

inline constexpr std::uint32_t kGpackDefaultAlignment = 16;

enum class GpackEntryFlags : std::uint32_t {
    None = 0,
};

struct GpackHeader {
    AssetHeader common;
    std::uint32_t entryCount = 0;
    std::uint32_t dataAlignment = kGpackDefaultAlignment;
    std::uint64_t tocOffset = 0;
    std::uint64_t stringTableOffset = 0;
    std::uint64_t stringTableSize = 0;
};

static_assert(sizeof(GpackHeader) == 48, "GpackHeader must be 48 bytes");
static_assert(std::is_trivially_copyable_v<GpackHeader>);

struct GpackEntry {
    std::uint64_t pathHash = 0;    // HashAssetPath(normalizedPath)
    std::uint64_t dataOffset = 0;  // Byte offset from file start (aligned to dataAlignment)
    std::uint64_t dataSize = 0;    // Exact byte length of payload
    std::uint32_t pathOffset = 0;  // Offset into string table
    std::uint32_t pathLength = 0;  // Byte length of path excluding null terminator
    std::uint32_t flags = 0;       // GpackEntryFlags
    std::uint32_t reserved = 0;
};

static_assert(sizeof(GpackEntry) == 40, "GpackEntry must be 40 bytes");
static_assert(std::is_trivially_copyable_v<GpackEntry>);

// ============================================================================
// .gcfg (Cooked Binary Typed Key-Value Config Asset)
// ============================================================================
// Binary layout:
//   GcfgHeader
//   GcfgEntry[entryCount]         at entriesOffset (sorted ascending by keyHash)
//   char[stringTableSize]         at stringTableOffset (null-terminated UTF-8 keys & string values)

enum class GcfgValueType : std::uint8_t {
    Invalid = 0,
    Bool = 1,
    Int64 = 2,
    Float = 3,
    Vec2 = 4,
    Vec3 = 5,
    Vec4 = 6,
    String = 7,
};

struct GcfgHeader {
    AssetHeader common;
    std::uint32_t entryCount = 0;
    std::uint32_t reserved = 0;
    std::uint64_t entriesOffset = 0;
    std::uint64_t stringTableOffset = 0;
    std::uint64_t stringTableSize = 0;
};

static_assert(sizeof(GcfgHeader) == 48, "GcfgHeader must be 48 bytes");
static_assert(std::is_trivially_copyable_v<GcfgHeader>);

struct GcfgEntry {
    std::uint64_t keyHash = 0;       // FNV-1a 64-bit hash over lowercase dot-separated key
    std::uint32_t keyOffset = kAssetInvalidOffset; // Offset into string table
    std::uint8_t valueType = 0;      // GcfgValueType
    std::uint8_t reserved[3]{};
    // Inline 16-byte value payload:
    //   Bool:   uint64_t (0/1) in bytes [0..7]
    //   Int64:  int64_t        in bytes [0..7]
    //   Float:  float          in bytes [0..3]
    //   Vec2..4: float[2..4]   in bytes [0..15]
    //   String: uint32_t strOffset in [0..3], uint32_t strLength in [4..7]
    std::uint8_t payload[16]{};
};

static_assert(sizeof(GcfgEntry) == 32, "GcfgEntry must be 32 bytes");
static_assert(std::is_trivially_copyable_v<GcfgEntry>);

} // namespace gck
