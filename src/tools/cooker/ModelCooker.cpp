#include "ModelCooker.hpp"

#include "AnimationCooking.hpp"
#include "ModelImporters.hpp"
#include "TextureCooker.hpp"
#include "core/AssetFormat.hpp"

#include <meshoptimizer.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace gck::cooker {
namespace {

std::string JoinLogicalPath(std::string_view dir, std::string_view fileName) {
    if (dir.empty()) {
        return CleanAssetPath(fileName);
    }
    return CleanAssetPath(std::string(dir) + "/" + std::string(fileName));
}

std::string LogicalParentDir(std::string_view logicalPath) {
    const std::string cleaned = CleanAssetPath(logicalPath);
    const std::size_t slash = cleaned.find_last_of('/');
    if (slash == std::string::npos) {
        return {};
    }
    return cleaned.substr(0, slash);
}

std::string LogicalStem(std::string_view logicalPath) {
    const std::string cleaned = CleanAssetPath(logicalPath);
    const std::size_t slash = cleaned.find_last_of('/');
    const std::string_view fileName = (slash == std::string::npos)
        ? std::string_view(cleaned)
        : std::string_view(cleaned).substr(slash + 1);
    const std::size_t dot = fileName.find_last_of('.');
    return std::string((dot == std::string_view::npos) ? fileName : fileName.substr(0, dot));
}

std::string MakeUniqueLogicalFile(std::string_view dir, std::string_view baseName, std::string_view ext,
    std::unordered_set<std::string>& usedLower) {
    std::string candidate = JoinLogicalPath(dir, std::string(baseName) + std::string(ext));
    std::string lower = NormalizeAssetPath(candidate);
    if (usedLower.insert(lower).second) {
        return candidate;
    }
    for (std::size_t suffix = 1;; ++suffix) {
        candidate = JoinLogicalPath(dir, std::string(baseName) + "_" + std::to_string(suffix) + std::string(ext));
        lower = NormalizeAssetPath(candidate);
        if (usedLower.insert(lower).second) {
            return candidate;
        }
    }
}

std::vector<std::uint8_t> EncodeVertexData(const void* data, std::size_t count, std::size_t stride, bool compress) {
    if (count == 0) {
        return {};
    }
    if (!compress) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        return std::vector<std::uint8_t>(bytes, bytes + count * stride);
    }
    const std::size_t bound = meshopt_encodeVertexBufferBound(count, stride);
    std::vector<std::uint8_t> encoded(bound);
    const std::size_t written = meshopt_encodeVertexBuffer(encoded.data(), encoded.size(), data, count, stride);
    if (written == 0) {
        throw std::runtime_error("meshopt_encodeVertexBuffer failed");
    }
    encoded.resize(written);
    return encoded;
}

std::vector<std::uint8_t> EncodeIndexData(const std::vector<std::uint32_t>& indices, std::size_t vertexCount,
    bool compress) {
    if (indices.empty()) {
        return {};
    }
    if (!compress) {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(indices.data());
        return std::vector<std::uint8_t>(bytes, bytes + indices.size() * sizeof(std::uint32_t));
    }
    const std::size_t bound = meshopt_encodeIndexBufferBound(indices.size(), vertexCount);
    std::vector<std::uint8_t> encoded(bound);
    const std::size_t written = meshopt_encodeIndexBuffer(encoded.data(), encoded.size(), indices.data(), indices.size());
    if (written == 0) {
        throw std::runtime_error("meshopt_encodeIndexBuffer failed");
    }
    encoded.resize(written);
    return encoded;
}

std::vector<std::uint8_t> SerializeGmdl(
    const ImportedModel& model,
    const std::vector<std::string>& textureLogicalPaths,
    const std::vector<std::string>& skeletonLogicalPaths,
    const std::vector<std::string>& animationLogicalPaths,
    bool meshoptCompress) {
    static_assert(sizeof(Vertex3D) == kGmdlVertexStride, "Vertex3D size must match kGmdlVertexStride");
    static_assert(sizeof(SkinVertexWeights) == kGmdlSkinWeightStride, "SkinVertexWeights size must match kGmdlSkinWeightStride");
    static_assert(sizeof(std::uint32_t) == kGmdlIndexStride, "Index size must match kGmdlIndexStride");

    std::string stringTable;
    std::unordered_map<std::string, std::uint32_t> stringDedup;
    const auto addString = [&](std::string_view s) -> std::uint32_t {
        if (s.empty()) {
            return kAssetInvalidOffset;
        }
        std::string key(s);
        if (const auto it = stringDedup.find(key); it != stringDedup.end()) {
            return it->second;
        }
        const auto off = static_cast<std::uint32_t>(stringTable.size());
        stringDedup.emplace(std::move(key), off);
        stringTable.append(s);
        stringTable.push_back('\0');
        return off;
    };

    const auto resolveTexOffset = [&](std::int32_t texIdx) -> std::uint32_t {
        if (texIdx < 0 || static_cast<std::size_t>(texIdx) >= textureLogicalPaths.size()) {
            return kAssetInvalidOffset;
        }
        return addString(textureLogicalPaths[static_cast<std::size_t>(texIdx)]);
    };

    // 1. Materials
    std::vector<GmdlMaterial> materials;
    materials.reserve(model.materials.size());
    for (const ImportedMaterial& src : model.materials) {
        GmdlMaterial dst{};
        dst.albedo[0] = src.albedo[0];
        dst.albedo[1] = src.albedo[1];
        dst.albedo[2] = src.albedo[2];
        dst.metallic = src.metallic;
        dst.roughness = src.roughness;
        dst.ao = src.ao;
        dst.normalStrength = src.normalStrength;
        dst.emissive[0] = src.emissive[0];
        dst.emissive[1] = src.emissive[1];
        dst.emissive[2] = src.emissive[2];
        dst.uvScale[0] = src.uvScale[0];
        dst.uvScale[1] = src.uvScale[1];
        dst.nameOffset = addString(src.name);
        dst.albedoTexOffset = resolveTexOffset(src.albedoTexIndex);
        dst.normalTexOffset = resolveTexOffset(src.normalTexIndex);
        dst.ormTexOffset = resolveTexOffset(src.ormTexIndex);
        dst.castShadows = src.castShadows ? 1u : 0u;
        dst.receiveShadows = src.receiveShadows ? 1u : 0u;
        dst.illuminationEnabled = src.illuminationEnabled ? 1u : 0u;
        dst.flags = 0u;
        materials.push_back(dst);
    }

    // 2. Parts
    std::vector<GmdlPart> parts;
    parts.reserve(model.parts.size());
    for (const ImportedPart& src : model.parts) {
        GmdlPart dst{};
        dst.nameOffset = addString(src.name);
        dst.meshIndex = src.meshIndex;
        dst.materialIndex = src.materialIndex;
        dst.skinIndex = src.skinIndex;
        dst.localPosition[0] = src.localTransform.position.x;
        dst.localPosition[1] = src.localTransform.position.y;
        dst.localPosition[2] = src.localTransform.position.z;
        dst.localRotation[0] = src.localTransform.rotation.x;
        dst.localRotation[1] = src.localTransform.rotation.y;
        dst.localRotation[2] = src.localTransform.rotation.z;
        dst.localRotation[3] = src.localTransform.rotation.w;
        dst.localScale[0] = src.localTransform.scale.x;
        dst.localScale[1] = src.localTransform.scale.y;
        dst.localScale[2] = src.localTransform.scale.z;
        parts.push_back(dst);
    }

    // 3. Skeleton & Animation path string offsets
    std::vector<std::uint32_t> skelPathOffsets;
    skelPathOffsets.reserve(skeletonLogicalPaths.size());
    for (const std::string& p : skeletonLogicalPaths) {
        skelPathOffsets.push_back(addString(p));
    }
    std::vector<std::uint32_t> animPathOffsets;
    animPathOffsets.reserve(animationLogicalPaths.size());
    for (const std::string& p : animationLogicalPaths) {
        animPathOffsets.push_back(addString(p));
    }

    // 4. Encode mesh vertex/index/skin blobs
    struct EncodedMeshBuffers {
        std::vector<std::uint8_t> vertices;
        std::vector<std::uint8_t> indices;
        std::vector<std::uint8_t> skin;
    };
    std::vector<EncodedMeshBuffers> encodedMeshes(model.meshes.size());
    for (std::size_t i = 0; i < model.meshes.size(); ++i) {
        const CookedMesh& m = model.meshes[i];
        encodedMeshes[i].vertices = EncodeVertexData(m.vertices.data(), m.vertices.size(), sizeof(Vertex3D), meshoptCompress);
        encodedMeshes[i].indices = EncodeIndexData(m.indices, m.vertices.size(), meshoptCompress);
        if (m.hasSkinning && m.skinWeights.size() == m.vertices.size()) {
            encodedMeshes[i].skin = EncodeVertexData(
                m.skinWeights.data(), m.skinWeights.size(), sizeof(SkinVertexWeights), meshoptCompress);
        }
    }

    // 5. Compute file layout (16-byte aligned sections)
    const std::uint64_t materialsOffset = AssetAlignUp(sizeof(GmdlHeader), 16);
    const std::uint64_t materialsBytes = static_cast<std::uint64_t>(materials.size()) * sizeof(GmdlMaterial);
    const std::uint64_t partsOffset = AssetAlignUp(materialsOffset + materialsBytes, 16);
    const std::uint64_t partsBytes = static_cast<std::uint64_t>(parts.size()) * sizeof(GmdlPart);
    const std::uint64_t meshesOffset = AssetAlignUp(partsOffset + partsBytes, 16);
    const std::uint64_t meshesBytes = static_cast<std::uint64_t>(model.meshes.size()) * sizeof(GmdlMesh);
    const std::uint64_t skelPathsOffset = AssetAlignUp(meshesOffset + meshesBytes, 16);
    const std::uint64_t skelPathsBytes = static_cast<std::uint64_t>(skelPathOffsets.size()) * sizeof(std::uint32_t);
    const std::uint64_t animPathsOffset = AssetAlignUp(skelPathsOffset + skelPathsBytes, 16);
    const std::uint64_t animPathsBytes = static_cast<std::uint64_t>(animPathOffsets.size()) * sizeof(std::uint32_t);
    const std::uint64_t stringTableOffset = AssetAlignUp(animPathsOffset + animPathsBytes, 16);
    const std::uint64_t stringTableSize = static_cast<std::uint64_t>(stringTable.size());
    const std::uint64_t dataBlobOffset = AssetAlignUp(stringTableOffset + stringTableSize, 16);

    std::uint64_t cursor = dataBlobOffset;
    std::vector<GmdlMesh> meshDescs(model.meshes.size());
    for (std::size_t i = 0; i < model.meshes.size(); ++i) {
        const CookedMesh& src = model.meshes[i];
        const EncodedMeshBuffers& enc = encodedMeshes[i];

        GmdlMesh dst{};
        dst.vertexCount = static_cast<std::uint32_t>(src.vertices.size());
        dst.totalIndexCount = static_cast<std::uint32_t>(src.indices.size());
        dst.lodCount = std::min<std::uint32_t>(src.lodCount, kGmdlMaxLods);
        dst.hasSkinning = (!enc.skin.empty()) ? 1u : 0u;
        for (std::uint32_t l = 0; l < dst.lodCount; ++l) {
            dst.lods[l] = {
                .baseIndex = src.lods[l].baseIndex,
                .indexCount = src.lods[l].indexCount,
                .minScreenSize = src.lods[l].minScreenSize,
            };
        }
        dst.boundingCenter[0] = src.boundingCenter.x;
        dst.boundingCenter[1] = src.boundingCenter.y;
        dst.boundingCenter[2] = src.boundingCenter.z;
        dst.boundingRadius = src.boundingRadius;

        if (!enc.vertices.empty()) {
            dst.vertexDataOffset = cursor;
            dst.vertexDataSize = static_cast<std::uint64_t>(enc.vertices.size());
            cursor = AssetAlignUp(cursor + dst.vertexDataSize, 16);
        }
        if (!enc.indices.empty()) {
            dst.indexDataOffset = cursor;
            dst.indexDataSize = static_cast<std::uint64_t>(enc.indices.size());
            cursor = AssetAlignUp(cursor + dst.indexDataSize, 16);
        }
        if (!enc.skin.empty()) {
            dst.skinDataOffset = cursor;
            dst.skinDataSize = static_cast<std::uint64_t>(enc.skin.size());
            cursor = AssetAlignUp(cursor + dst.skinDataSize, 16);
        }
        meshDescs[i] = dst;
    }

    const std::uint64_t dataBlobSize = cursor - dataBlobOffset;
    const std::uint32_t headerFlags = meshoptCompress
        ? static_cast<std::uint32_t>(GmdlFlags::MeshoptCompressed)
        : 0u;

    GmdlHeader hdr{};
    hdr.common = MakeAssetHeader(kGmdlMagic, kGmdlFormatVersion, headerFlags, sizeof(GmdlHeader));
    hdr.boundsMin[0] = model.boundsMin.x;
    hdr.boundsMin[1] = model.boundsMin.y;
    hdr.boundsMin[2] = model.boundsMin.z;
    hdr.boundsMax[0] = model.boundsMax.x;
    hdr.boundsMax[1] = model.boundsMax.y;
    hdr.boundsMax[2] = model.boundsMax.z;
    hdr.materialCount = static_cast<std::uint32_t>(materials.size());
    hdr.partCount = static_cast<std::uint32_t>(parts.size());
    hdr.meshCount = static_cast<std::uint32_t>(meshDescs.size());
    hdr.skeletonPathCount = static_cast<std::uint32_t>(skelPathOffsets.size());
    hdr.animationPathCount = static_cast<std::uint32_t>(animPathOffsets.size());
    hdr.reserved = 0;
    hdr.materialsOffset = !materials.empty() ? materialsOffset : 0;
    hdr.partsOffset = !parts.empty() ? partsOffset : 0;
    hdr.meshesOffset = !meshDescs.empty() ? meshesOffset : 0;
    hdr.skeletonPathsOffset = !skelPathOffsets.empty() ? skelPathsOffset : 0;
    hdr.animationPathsOffset = !animPathOffsets.empty() ? animPathsOffset : 0;
    hdr.stringTableOffset = stringTableSize > 0 ? stringTableOffset : 0;
    hdr.stringTableSize = stringTableSize;
    hdr.dataBlobOffset = dataBlobSize > 0 ? dataBlobOffset : 0;
    hdr.dataBlobSize = dataBlobSize;

    std::vector<std::uint8_t> out(static_cast<std::size_t>(cursor), 0u);
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    if (!materials.empty()) {
        std::memcpy(out.data() + materialsOffset, materials.data(), static_cast<std::size_t>(materialsBytes));
    }
    if (!parts.empty()) {
        std::memcpy(out.data() + partsOffset, parts.data(), static_cast<std::size_t>(partsBytes));
    }
    if (!meshDescs.empty()) {
        std::memcpy(out.data() + meshesOffset, meshDescs.data(), static_cast<std::size_t>(meshesBytes));
    }
    if (!skelPathOffsets.empty()) {
        std::memcpy(out.data() + skelPathsOffset, skelPathOffsets.data(), static_cast<std::size_t>(skelPathsBytes));
    }
    if (!animPathOffsets.empty()) {
        std::memcpy(out.data() + animPathsOffset, animPathOffsets.data(), static_cast<std::size_t>(animPathsBytes));
    }
    if (stringTableSize > 0) {
        std::memcpy(out.data() + stringTableOffset, stringTable.data(), static_cast<std::size_t>(stringTableSize));
    }
    for (std::size_t i = 0; i < meshDescs.size(); ++i) {
        const GmdlMesh& desc = meshDescs[i];
        const EncodedMeshBuffers& enc = encodedMeshes[i];
        if (!enc.vertices.empty()) {
            std::memcpy(out.data() + desc.vertexDataOffset, enc.vertices.data(), enc.vertices.size());
        }
        if (!enc.indices.empty()) {
            std::memcpy(out.data() + desc.indexDataOffset, enc.indices.data(), enc.indices.size());
        }
        if (!enc.skin.empty()) {
            std::memcpy(out.data() + desc.skinDataOffset, enc.skin.data(), enc.skin.size());
        }
    }
    return out;
}

} // namespace

ModelCookResult CookModelAsset(
    const std::filesystem::path& sourcePath,
    std::string_view logicalSourcePath,
    const std::filesystem::path& srcRoot,
    const std::filesystem::path& outRoot,
    const ImportConfig& importCfg) {
    ModelImportOptions importOpts{};
    if (const auto v = importCfg.GetBool("optimizemeshes")) importOpts.optimizeMeshes = *v;
    if (const auto v = importCfg.GetBool("optimizeanimations")) importOpts.optimizeAnimations = *v;
    if (const auto v = importCfg.GetBool("generatelods")) importOpts.generateLods = *v;
    if (const auto v = importCfg.GetBool("castshadows")) importOpts.castShadows = *v;
    if (const auto v = importCfg.GetBool("receiveshadows")) importOpts.receiveShadows = *v;

    bool meshoptCompress = true;
    if (const auto v = importCfg.GetBool("meshoptcompression")) {
        meshoptCompress = *v;
    }
    int bc7Level = 1;
    if (const auto v = importCfg.GetInt("bc7level")) {
        bc7Level = *v;
    } else if (const auto v2 = importCfg.GetInt("quality")) {
        bc7Level = *v2;
    }

    const ImportedModel model = ImportModelFromFile(sourcePath, srcRoot, importOpts);
    const std::string modelDir = LogicalParentDir(logicalSourcePath);
    const std::string modelStem = LogicalStem(logicalSourcePath);

    ModelCookResult result;
    std::unordered_set<std::string> usedOutputPathsLower;

    // 1. Cook embedded/synthesized textures or link external cooked .gtex paths
    std::vector<std::string> textureLogicalPaths(model.textures.size());
    for (std::size_t i = 0; i < model.textures.size(); ++i) {
        const ImportedTextureRef& texRef = model.textures[i];
        if (!texRef.externalSourceLogicalPath.empty()) {
            textureLogicalPaths[i] = MapSourceToCookedPath(texRef.externalSourceLogicalPath);
            continue;
        }
        if (texRef.embeddedImage.Empty()) {
            continue;
        }
        const TextureUsage usage = (texRef.role == ImportedTextureRole::Normal) ? TextureUsage::Normal
            : (texRef.role == ImportedTextureRole::Orm ? TextureUsage::Linear : TextureUsage::Albedo);
        const TextureCookSettings texSettings = MakeModelTextureCookSettings(usage, bc7Level);
        const std::string baseName = modelStem + "_" + SanitizeFilenameComponent(texRef.suggestedName);
        const std::string texLogical = MakeUniqueLogicalFile(modelDir, baseName, ".gtex", usedOutputPathsLower);
        const std::filesystem::path texOutPath = outRoot / std::filesystem::path(Utf8ToWide(texLogical));
        CookImageToGtexFile(texRef.embeddedImage, texSettings, texOutPath);
        textureLogicalPaths[i] = texLogical;
        result.outputLogicalPaths.push_back(texLogical);
    }

    // 2. Write skeletons (.gskel)
    std::vector<std::string> skeletonLogicalPaths;
    skeletonLogicalPaths.reserve(model.skeletons.size());
    for (std::size_t s = 0; s < model.skeletons.size(); ++s) {
        const std::string baseName = (model.skeletons.size() == 1)
            ? modelStem
            : (modelStem + "_skel" + std::to_string(s));
        const std::string skelLogical = MakeUniqueLogicalFile(modelDir, baseName, ".gskel", usedOutputPathsLower);
        const std::filesystem::path skelOutPath = outRoot / std::filesystem::path(Utf8ToWide(skelLogical));
        WriteGskelFile(skelOutPath, model.skeletons[s]);
        skeletonLogicalPaths.push_back(skelLogical);
        result.outputLogicalPaths.push_back(skelLogical);
    }

    // 3. Write animations (.ganim)
    std::vector<std::string> animationLogicalPaths;
    animationLogicalPaths.reserve(model.animations.size());
    for (std::size_t a = 0; a < model.animations.size(); ++a) {
        const std::string clipPart = SanitizeFilenameComponent(model.animations[a].name);
        const std::string baseName = modelStem + "_" + clipPart;
        const std::string animLogical = MakeUniqueLogicalFile(modelDir, baseName, ".ganim", usedOutputPathsLower);
        const std::filesystem::path animOutPath = outRoot / std::filesystem::path(Utf8ToWide(animLogical));
        WriteGanimFile(animOutPath, model.animations[a]);
        animationLogicalPaths.push_back(animLogical);
        result.outputLogicalPaths.push_back(animLogical);
    }

    // 4. Write model (.gmdl)
    const std::string gmdlLogical = MapSourceToCookedPath(logicalSourcePath);
    const std::filesystem::path gmdlOutPath = outRoot / std::filesystem::path(Utf8ToWide(gmdlLogical));
    const std::vector<std::uint8_t> gmdlBytes = SerializeGmdl(
        model, textureLogicalPaths, skeletonLogicalPaths, animationLogicalPaths, meshoptCompress);
    WriteFileBytesAtomic(gmdlOutPath, gmdlBytes);
    result.outputLogicalPaths.push_back(gmdlLogical);

    // 5. Collect deduplicated dependency paths relative to srcRoot
    std::unordered_set<std::string> seenDeps;
    for (const std::filesystem::path& depPath : model.dependencyFiles) {
        if (!IsSubpathSafe(depPath, srcRoot)) {
            continue;
        }
        const std::filesystem::path rel = depPath.lexically_normal().lexically_relative(srcRoot.lexically_normal());
        const std::string depLogical = CleanAssetPath(WideToUtf8(rel.wstring()));
        const std::string depLower = NormalizeAssetPath(depLogical);
        if (!depLogical.empty() && seenDeps.insert(depLower).second) {
            result.dependencyLogicalPaths.push_back(depLogical);
        }
    }
    std::sort(result.dependencyLogicalPaths.begin(), result.dependencyLogicalPaths.end());

    return result;
}

ModelCookResult CookStandaloneFbxAnimationAsset(
    const std::filesystem::path& sourcePath,
    std::string_view logicalSourcePath,
    const std::filesystem::path& srcRoot,
    const std::filesystem::path& outRoot,
    const ImportConfig& importCfg) {
    const auto targetOpt = importCfg.GetString("targetskeleton");
    if (!targetOpt || targetOpt->empty()) {
        throw std::runtime_error(
            "Standalone animation FBX '" + std::string(logicalSourcePath) +
            "' requires 'targetSkeleton = <path/to/skeleton.gskel>' in its .import sidecar");
    }

    std::string targetLogical = CleanAssetPath(*targetOpt);
    // Allow specifying either a .gskel or the owning source model (.glb/.fbx)
    const std::filesystem::path targetAsFs(Utf8ToWide(targetLogical));
    std::string depSourceLogical;
    if (!HasExtensionCI(targetAsFs, ".gskel")) {
        depSourceLogical = targetLogical;
        const std::size_t dot = targetLogical.find_last_of('.');
        const std::size_t slash = targetLogical.find_last_of('/');
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
            targetLogical.replace(dot, targetLogical.size() - dot, ".gskel");
        } else {
            targetLogical += ".gskel";
        }
    }

    const std::filesystem::path gskelOutPath = outRoot / std::filesystem::path(Utf8ToWide(targetLogical));
    const CookedSkeleton targetSkeleton = LoadCookedSkeletonFromGskel(gskelOutPath);

    bool optimizeAnimations = true;
    if (const auto v = importCfg.GetBool("optimizeanimations")) {
        optimizeAnimations = *v;
    }

    const std::vector<CookedAnimation> clips =
        ImportStandaloneFbxAnimations(sourcePath, targetSkeleton, optimizeAnimations);
    if (clips.empty()) {
        throw std::runtime_error(
            "Standalone animation FBX produced no matching tracks for target skeleton '" + targetLogical + "': " +
            std::string(logicalSourcePath));
    }

    const std::string animDir = LogicalParentDir(logicalSourcePath);
    const std::string animStem = LogicalStem(logicalSourcePath);

    ModelCookResult result;
    std::unordered_set<std::string> usedLower;
    for (std::size_t i = 0; i < clips.size(); ++i) {
        const std::string baseName = (clips.size() == 1)
            ? animStem
            : (animStem + "_" + SanitizeFilenameComponent(clips[i].name));
        const std::string animLogical = MakeUniqueLogicalFile(animDir, baseName, ".ganim", usedLower);
        const std::filesystem::path animOutPath = outRoot / std::filesystem::path(Utf8ToWide(animLogical));
        WriteGanimFile(animOutPath, clips[i]);
        result.outputLogicalPaths.push_back(animLogical);
    }

    if (!depSourceLogical.empty()) {
        const std::filesystem::path depSrc = (srcRoot / std::filesystem::path(Utf8ToWide(depSourceLogical))).lexically_normal();
        if (std::filesystem::exists(depSrc)) {
            result.dependencyLogicalPaths.push_back(depSourceLogical);
        }
    }
    return result;
}

} // namespace gck::cooker
