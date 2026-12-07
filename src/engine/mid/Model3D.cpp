#include "mid/Model3D.hpp"

#include "core/AssetFormat.hpp"
#include "core/AssetPath.hpp"
#include "mid/Illumination.hpp"
#include "mid/Mesh3D.hpp"
#include "mid/Shadow.hpp"
#include "mid/TextureLoader.hpp"
#include "mid/ecs/EcsComponents.hpp"
#include "mid/ecs/EcsWorld.hpp"

#include <meshoptimizer.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gck {
namespace {

thread_local ModelPreloadBank* gActiveModelPreloadBank = nullptr;

std::uint64_t ComputeModelCacheKey(std::string_view assetPath) {
    const std::string cooked = MapSourceToCookedPath(assetPath);
    const std::uint64_t h = HashAssetPath(cooked);
    return h != 0u ? h : 1u;
}

bool CheckByteRange(std::size_t totalSize, std::uint64_t offset, std::uint64_t size) noexcept {
    return offset <= totalSize && size <= (totalSize - offset);
}

template <typename T>
T ReadPodAt(std::span<const std::uint8_t> bytes, std::uint64_t offset) noexcept {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

struct PreparedModelMaterial {
    static constexpr std::size_t kNoTexture = std::numeric_limits<std::size_t>::max();

    std::string name;
    Color3f albedo{1.0f, 1.0f, 1.0f};
    bool illuminationEnabled = true;
    float metallic = 0.0f;
    float roughness = 1.0f;
    float ao = 1.0f;
    float normalStrength = 1.0f;
    float emissiveScalar = 0.0f;
    float uvScale = 1.0f;
    bool castShadows = true;
    bool receiveShadows = true;
    std::size_t albedoTexIdx = kNoTexture;
    std::size_t normalTexIdx = kNoTexture;
    std::size_t ormTexIdx = kNoTexture;
};

struct PreparedModelMesh {
    Mesh3DData baseMesh;
    std::vector<MeshLodLevel> extraLods;
    float baseMinScreenSize = 0.0f;
    bool hasSkinning = false;
    std::vector<SkinVertexWeights> skinWeights;
};

struct PreparedModelPart {
    std::uint32_t meshIndex = 0;
    std::uint32_t materialIndex = 0;
    Transform3D localTransform{};
    std::string name;
    std::int32_t skinIndex = -1;
};

} // namespace

struct PreparedModel3D::Data {
    std::string cookedPath;
    ModelLoadOptions options{};
    Vec3 boundsMin{0.0f, 0.0f, 0.0f};
    Vec3 boundsMax{0.0f, 0.0f, 0.0f};
    std::vector<std::string> uniqueTexPaths;
    std::vector<LoadedGtex> uniqueTextures;
    std::vector<PreparedModelMaterial> materials;
    std::vector<PreparedModelMesh> meshes;
    std::vector<PreparedModelPart> parts;
    std::vector<std::shared_ptr<SkeletonAsset>> skeletons;
    std::vector<std::shared_ptr<AnimationClipAsset>> animations;
};

PreparedModel3D::PreparedModel3D() noexcept = default;
PreparedModel3D::~PreparedModel3D() = default;
PreparedModel3D::PreparedModel3D(PreparedModel3D&& other) noexcept = default;
PreparedModel3D& PreparedModel3D::operator=(PreparedModel3D&& other) noexcept = default;

const std::string& PreparedModel3D::AssetPath() const noexcept {
    static const std::string kEmpty;
    return data_ ? data_->cookedPath : kEmpty;
}

struct ModelPreloadBank::Entry {
    std::uint64_t pathKey = 0;
    bool castShadows = true;
    bool receiveShadows = true;
    Model3D model;
};

ModelPreloadBank::ModelPreloadBank() = default;
ModelPreloadBank::~ModelPreloadBank() = default;
ModelPreloadBank::ModelPreloadBank(ModelPreloadBank&&) noexcept = default;
ModelPreloadBank& ModelPreloadBank::operator=(ModelPreloadBank&&) noexcept = default;

std::size_t ModelPreloadBank::Count() const noexcept {
    return entries_.size();
}

void ModelPreloadBank::Insert(std::string_view assetPath, const ModelLoadOptions& options, Model3D&& model) {
    if (!model.IsLoaded()) {
        return;
    }
    const std::uint64_t key = ComputeModelCacheKey(assetPath);
    entries_.push_back(Entry{
        .pathKey = key,
        .castShadows = options.castShadows,
        .receiveShadows = options.receiveShadows,
        .model = std::move(model),
    });
}

bool ModelPreloadBank::Take(std::string_view assetPath, const ModelLoadOptions& options, Model3D& outModel) {
    const std::uint64_t key = ComputeModelCacheKey(assetPath);
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        Entry& entry = entries_[i];
        if (entry.pathKey == key &&
            entry.castShadows == options.castShadows &&
            entry.receiveShadows == options.receiveShadows &&
            entry.model.IsLoaded()) {
            outModel = std::move(entry.model);
            if (i + 1u < entries_.size()) {
                entries_[i] = std::move(entries_.back());
            }
            entries_.pop_back();
            return true;
        }
    }
    return false;
}

void ModelPreloadBank::Clear() noexcept {
    entries_.clear();
}

ScopedModelPreloadScope::ScopedModelPreloadScope(ModelPreloadBank* bank) noexcept
    : previous_(gActiveModelPreloadBank) {
    gActiveModelPreloadBank = bank;
}

ScopedModelPreloadScope::~ScopedModelPreloadScope() {
    gActiveModelPreloadBank = previous_;
}

Model3D::~Model3D() {
    Unload();
}

Model3D::Model3D(Model3D&& other) noexcept
    : renderer_(std::exchange(other.renderer_, nullptr)),
      ownedMeshes_(std::move(other.ownedMeshes_)),
      ownedTextures_(std::move(other.ownedTextures_)),
      materials_(std::move(other.materials_)),
      parts_(std::move(other.parts_)),
      skeletons_(std::move(other.skeletons_)),
      animations_(std::move(other.animations_)),
      boundsMin_(other.boundsMin_),
      boundsMax_(other.boundsMax_) {}

Model3D& Model3D::operator=(Model3D&& other) noexcept {
    if (this != &other) {
        Unload();
        renderer_ = std::exchange(other.renderer_, nullptr);
        ownedMeshes_ = std::move(other.ownedMeshes_);
        ownedTextures_ = std::move(other.ownedTextures_);
        materials_ = std::move(other.materials_);
        parts_ = std::move(other.parts_);
        skeletons_ = std::move(other.skeletons_);
        animations_ = std::move(other.animations_);
        boundsMin_ = other.boundsMin_;
        boundsMax_ = other.boundsMax_;
    }
    return *this;
}

void Model3D::Unload() noexcept {
    if (!renderer_) {
        return;
    }
    renderer_->UnregisterMeshes(ownedMeshes_);
    renderer_->UnloadTextures(ownedTextures_);
    ownedMeshes_.clear();
    ownedTextures_.clear();
    materials_.clear();
    parts_.clear();
    skeletons_.clear();
    animations_.clear();
    boundsMin_ = {0.0f, 0.0f, 0.0f};
    boundsMax_ = {0.0f, 0.0f, 0.0f};
    renderer_ = nullptr;
}

std::shared_ptr<AnimationClipAsset> Model3D::LoadAnimation(
    const SkeletonAsset& skeleton, std::string_view ganimPath) {
    return AnimationClipAsset::LoadGanim(ganimPath, &skeleton);
}

PreparedModel3D Model3D::PrepareCpu(std::string_view assetPath, const ModelLoadOptions& options) {
    const std::string cookedPath = MapSourceToCookedPath(assetPath);
    const std::vector<std::uint8_t> bytes = ReadAssetBytesOrThrow(cookedPath);
    if (bytes.size() < sizeof(GmdlHeader)) {
        throw std::runtime_error("Truncated .gmdl file: " + cookedPath);
    }

    const GmdlHeader header = ReadPodAt<GmdlHeader>(bytes, 0);
    if (!ValidateAssetHeader(header.common, kGmdlMagic, kGmdlFormatVersion, sizeof(GmdlHeader))) {
        throw std::runtime_error("Invalid .gmdl header or unsupported version: " + cookedPath);
    }

    const std::uint64_t materialsBytes = static_cast<std::uint64_t>(header.materialCount) * sizeof(GmdlMaterial);
    const std::uint64_t partsBytes = static_cast<std::uint64_t>(header.partCount) * sizeof(GmdlPart);
    const std::uint64_t meshesBytes = static_cast<std::uint64_t>(header.meshCount) * sizeof(GmdlMesh);
    const std::uint64_t skelPathsBytes = static_cast<std::uint64_t>(header.skeletonPathCount) * sizeof(std::uint32_t);
    const std::uint64_t animPathsBytes = static_cast<std::uint64_t>(header.animationPathCount) * sizeof(std::uint32_t);

    if ((header.materialCount > 0 && !CheckByteRange(bytes.size(), header.materialsOffset, materialsBytes)) ||
        (header.partCount > 0 && !CheckByteRange(bytes.size(), header.partsOffset, partsBytes)) ||
        (header.meshCount > 0 && !CheckByteRange(bytes.size(), header.meshesOffset, meshesBytes)) ||
        (header.skeletonPathCount > 0 && !CheckByteRange(bytes.size(), header.skeletonPathsOffset, skelPathsBytes)) ||
        (header.animationPathCount > 0 && !CheckByteRange(bytes.size(), header.animationPathsOffset, animPathsBytes)) ||
        !CheckByteRange(bytes.size(), header.stringTableOffset, header.stringTableSize) ||
        !CheckByteRange(bytes.size(), header.dataBlobOffset, header.dataBlobSize)) {
        throw std::runtime_error("Corrupt .gmdl section ranges: " + cookedPath);
    }

    if (header.meshCount == 0 || header.partCount == 0) {
        throw std::runtime_error("Cooked .gmdl contains no renderable parts/meshes: " + cookedPath);
    }

    const auto readString = [&](std::uint32_t offset) noexcept -> std::string_view {
        return ReadAssetString(bytes, header.stringTableOffset, header.stringTableSize, offset);
    };

    PreparedModel3D prepared;
    prepared.data_ = std::make_unique<PreparedModel3D::Data>();
    auto& data = *prepared.data_;
    data.cookedPath = cookedPath;
    data.options = options;
    data.boundsMin = {header.boundsMin[0], header.boundsMin[1], header.boundsMin[2]};
    data.boundsMax = {header.boundsMax[0], header.boundsMax[1], header.boundsMax[2]};

    // 1. Collect unique .gtex paths and load them into CPU buffers on this thread.
    std::unordered_map<std::uint64_t, std::size_t> texPathToBatchIdx;
    const auto resolveOrQueueTex = [&](std::uint32_t strOffset) -> std::size_t {
        const std::string_view path = readString(strOffset);
        if (path.empty()) {
            return PreparedModelMaterial::kNoTexture;
        }
        const std::uint64_t key = HashAssetPath(path);
        const auto [it, inserted] = texPathToBatchIdx.emplace(key, data.uniqueTexPaths.size());
        if (inserted) {
            data.uniqueTexPaths.emplace_back(path);
        }
        return it->second;
    };

    data.materials.reserve(header.materialCount);
    for (std::uint32_t i = 0; i < header.materialCount; ++i) {
        const GmdlMaterial src = ReadPodAt<GmdlMaterial>(
            bytes, header.materialsOffset + static_cast<std::uint64_t>(i) * sizeof(GmdlMaterial));
        const std::string_view nameView = readString(src.nameOffset);
        PreparedModelMaterial mat{};
        mat.name = !nameView.empty() ? std::string(nameView) : ("Material_" + std::to_string(i));
        mat.albedo = {src.albedo[0], src.albedo[1], src.albedo[2]};
        mat.illuminationEnabled = src.illuminationEnabled != 0;
        mat.metallic = src.metallic;
        mat.roughness = src.roughness;
        mat.ao = src.ao;
        mat.normalStrength = src.normalStrength;
        mat.emissiveScalar = std::max(0.0f, std::max({src.emissive[0], src.emissive[1], src.emissive[2]}));
        mat.uvScale = src.uvScale[0] > 0.0f ? src.uvScale[0] : 1.0f;
        mat.castShadows = options.castShadows && (src.castShadows != 0);
        mat.receiveShadows = options.receiveShadows && (src.receiveShadows != 0);
        mat.albedoTexIdx = resolveOrQueueTex(src.albedoTexOffset);
        mat.normalTexIdx = resolveOrQueueTex(src.normalTexOffset);
        mat.ormTexIdx = resolveOrQueueTex(src.ormTexOffset);
        data.materials.push_back(std::move(mat));
    }

    data.uniqueTextures.reserve(data.uniqueTexPaths.size());
    for (const std::string& texPath : data.uniqueTexPaths) {
        data.uniqueTextures.push_back(LoadAssetGtex(texPath));
    }

    // 2. Decode pre-baked LOD meshes (raw or meshopt-compressed) purely in CPU memory.
    const bool meshoptCompressed = HasGmdlFlag(header.common.flags, GmdlFlags::MeshoptCompressed);
    data.meshes.resize(header.meshCount);
    std::vector<std::uint32_t> decodedIndices;

    for (std::uint32_t i = 0; i < header.meshCount; ++i) {
        const GmdlMesh src = ReadPodAt<GmdlMesh>(
            bytes, header.meshesOffset + static_cast<std::uint64_t>(i) * sizeof(GmdlMesh));

        if (src.vertexCount == 0 || src.totalIndexCount == 0 || src.lodCount == 0 || src.lodCount > kGmdlMaxLods) {
            throw std::runtime_error("Invalid mesh counts in .gmdl: " + cookedPath);
        }
        if (src.vertexDataSize == 0 || !CheckByteRange(bytes.size(), src.vertexDataOffset, src.vertexDataSize) ||
            src.indexDataSize == 0 || !CheckByteRange(bytes.size(), src.indexDataOffset, src.indexDataSize)) {
            throw std::runtime_error("Corrupt mesh buffer ranges in .gmdl: " + cookedPath);
        }

        PreparedModelMesh& dstMesh = data.meshes[i];
        dstMesh.baseMesh.vertices.resize(src.vertexCount);
        if (meshoptCompressed) {
            const int rc = meshopt_decodeVertexBuffer(
                dstMesh.baseMesh.vertices.data(), src.vertexCount, sizeof(Vertex3D),
                bytes.data() + src.vertexDataOffset, static_cast<std::size_t>(src.vertexDataSize));
            if (rc != 0) {
                throw std::runtime_error("meshopt_decodeVertexBuffer failed in .gmdl: " + cookedPath);
            }
        } else {
            const std::uint64_t expectedVertBytes = static_cast<std::uint64_t>(src.vertexCount) * sizeof(Vertex3D);
            if (src.vertexDataSize != expectedVertBytes) {
                throw std::runtime_error("Unexpected raw vertex buffer size in .gmdl: " + cookedPath);
            }
            std::memcpy(dstMesh.baseMesh.vertices.data(), bytes.data() + src.vertexDataOffset,
                static_cast<std::size_t>(expectedVertBytes));
        }

        decodedIndices.resize(src.totalIndexCount);
        if (meshoptCompressed) {
            const int rc = meshopt_decodeIndexBuffer(
                decodedIndices.data(), src.totalIndexCount, sizeof(std::uint32_t),
                bytes.data() + src.indexDataOffset, static_cast<std::size_t>(src.indexDataSize));
            if (rc != 0) {
                throw std::runtime_error("meshopt_decodeIndexBuffer failed in .gmdl: " + cookedPath);
            }
        } else {
            const std::uint64_t expectedIdxBytes = static_cast<std::uint64_t>(src.totalIndexCount) * sizeof(std::uint32_t);
            if (src.indexDataSize != expectedIdxBytes) {
                throw std::runtime_error("Unexpected raw index buffer size in .gmdl: " + cookedPath);
            }
            std::memcpy(decodedIndices.data(), bytes.data() + src.indexDataOffset,
                static_cast<std::size_t>(expectedIdxBytes));
        }

        for (std::uint32_t l = 0; l < src.lodCount; ++l) {
            const GmdlLodRange& r = src.lods[l];
            if (r.indexCount == 0 ||
                static_cast<std::uint64_t>(r.baseIndex) + r.indexCount > src.totalIndexCount) {
                throw std::runtime_error("Corrupt LOD range in .gmdl: " + cookedPath);
            }
        }

        const GmdlLodRange& lod0 = src.lods[0];
        dstMesh.baseMesh.indices.assign(
            decodedIndices.begin() + static_cast<std::ptrdiff_t>(lod0.baseIndex),
            decodedIndices.begin() + static_cast<std::ptrdiff_t>(lod0.baseIndex + lod0.indexCount));
        dstMesh.baseMinScreenSize = lod0.minScreenSize;

        dstMesh.extraLods.reserve(src.lodCount - 1u);
        for (std::uint32_t l = 1; l < src.lodCount; ++l) {
            const GmdlLodRange& r = src.lods[l];
            MeshLodLevel level{};
            level.indices.assign(
                decodedIndices.begin() + static_cast<std::ptrdiff_t>(r.baseIndex),
                decodedIndices.begin() + static_cast<std::ptrdiff_t>(r.baseIndex + r.indexCount));
            level.minScreenSize = r.minScreenSize;
            dstMesh.extraLods.push_back(std::move(level));
        }

        if (src.hasSkinning != 0) {
            if (src.skinDataSize == 0 || !CheckByteRange(bytes.size(), src.skinDataOffset, src.skinDataSize)) {
                throw std::runtime_error("Corrupt skin weight buffer range in .gmdl: " + cookedPath);
            }
            dstMesh.hasSkinning = true;
            dstMesh.skinWeights.resize(src.vertexCount);
            if (meshoptCompressed) {
                const int rc = meshopt_decodeVertexBuffer(
                    dstMesh.skinWeights.data(), src.vertexCount, sizeof(SkinVertexWeights),
                    bytes.data() + src.skinDataOffset, static_cast<std::size_t>(src.skinDataSize));
                if (rc != 0) {
                    throw std::runtime_error("meshopt_decodeVertexBuffer (skin) failed in .gmdl: " + cookedPath);
                }
            } else {
                const std::uint64_t expectedSkinBytes =
                    static_cast<std::uint64_t>(src.vertexCount) * sizeof(SkinVertexWeights);
                if (src.skinDataSize != expectedSkinBytes) {
                    throw std::runtime_error("Unexpected raw skin weight buffer size in .gmdl: " + cookedPath);
                }
                std::memcpy(dstMesh.skinWeights.data(), bytes.data() + src.skinDataOffset,
                    static_cast<std::size_t>(expectedSkinBytes));
            }
        }
    }

    // 3. Copy model part table.
    data.parts.reserve(header.partCount);
    for (std::uint32_t i = 0; i < header.partCount; ++i) {
        const GmdlPart src = ReadPodAt<GmdlPart>(
            bytes, header.partsOffset + static_cast<std::uint64_t>(i) * sizeof(GmdlPart));
        if (src.meshIndex >= data.meshes.size()) {
            throw std::runtime_error("Out-of-range meshIndex in .gmdl part: " + cookedPath);
        }
        const std::string_view partName = readString(src.nameOffset);
        data.parts.push_back(PreparedModelPart{
            .meshIndex = src.meshIndex,
            .materialIndex = src.materialIndex,
            .localTransform = {
                .position = {src.localPosition[0], src.localPosition[1], src.localPosition[2]},
                .rotation = QuatNormalize(Quat{
                    src.localRotation[0], src.localRotation[1], src.localRotation[2], src.localRotation[3]}),
                .scale = {src.localScale[0], src.localScale[1], src.localScale[2]},
            },
            .name = std::string(partName),
            .skinIndex = src.skinIndex,
        });
    }

    // 4. Load linked .gskel skeletons and .ganim animation clips.
    data.skeletons.reserve(header.skeletonPathCount);
    for (std::uint32_t i = 0; i < header.skeletonPathCount; ++i) {
        const std::uint32_t strOffset = ReadPodAt<std::uint32_t>(
            bytes, header.skeletonPathsOffset + static_cast<std::uint64_t>(i) * sizeof(std::uint32_t));
        const std::string_view skelPath = readString(strOffset);
        if (skelPath.empty()) {
            throw std::runtime_error("Empty skeleton path in .gmdl: " + cookedPath);
        }
        data.skeletons.push_back(SkeletonAsset::LoadGskel(skelPath));
    }

    const SkeletonAsset* singleSkeleton =
        (data.skeletons.size() == 1) ? data.skeletons.front().get() : nullptr;
    data.animations.reserve(header.animationPathCount);
    for (std::uint32_t i = 0; i < header.animationPathCount; ++i) {
        const std::uint32_t strOffset = ReadPodAt<std::uint32_t>(
            bytes, header.animationPathsOffset + static_cast<std::uint64_t>(i) * sizeof(std::uint32_t));
        const std::string_view animPath = readString(strOffset);
        if (animPath.empty()) {
            throw std::runtime_error("Empty animation path in .gmdl: " + cookedPath);
        }
        data.animations.push_back(AnimationClipAsset::LoadGanim(animPath, singleSkeleton));
    }

    return prepared;
}

Model3D Model3D::CommitGpu(SceneRenderer3D& renderer, PreparedModel3D&& prepared) {
    if (!prepared.data_) {
        return {};
    }
    std::unique_ptr<PreparedModel3D::Data> data = std::move(prepared.data_);

    Model3D model;
    model.renderer_ = &renderer;
    model.boundsMin_ = data->boundsMin;
    model.boundsMax_ = data->boundsMax;

    // 1. Batch-upload prepared .gtex textures to GPU.
    if (!data->uniqueTexPaths.empty()) {
        std::vector<PreparedTextureUpload> uploads;
        uploads.reserve(data->uniqueTexPaths.size());
        for (std::size_t i = 0; i < data->uniqueTexPaths.size(); ++i) {
            uploads.push_back({
                .assetPath = data->uniqueTexPaths[i],
                .gtex = &data->uniqueTextures[i],
            });
        }
        model.ownedTextures_ = renderer.UploadPreparedTextures(uploads);
    }

    const auto resolveTexHandle = [&](std::size_t batchIdx) noexcept -> TextureHandle {
        return (batchIdx < model.ownedTextures_.size()) ? model.ownedTextures_[batchIdx] : TextureHandle{};
    };

    model.materials_.reserve(data->materials.size());
    for (PreparedModelMaterial& src : data->materials) {
        auto mat = Material::Create(std::move(src.name), src.albedo);
        mat->AddExtension<Illumination>(Illumination{
            .enabled = src.illuminationEnabled,
            .metallic = src.metallic,
            .roughness = src.roughness,
            .ao = src.ao,
            .normalStrength = src.normalStrength,
            .emissive = src.emissiveScalar,
            .uvScale = src.uvScale,
            .albedoMap = resolveTexHandle(src.albedoTexIdx),
            .normalMap = resolveTexHandle(src.normalTexIdx),
            .metallicRoughnessMap = resolveTexHandle(src.ormTexIdx),
        });
        mat->AddExtension<Shadow>(Shadow{
            .cast = src.castShadows,
            .receive = src.receiveShadows,
        });
        model.materials_.push_back(std::move(mat));
    }

    // 2. Batch-register pre-decoded LOD meshes on GPU in a single upload submit.
    if (!data->meshes.empty()) {
        std::vector<MeshUploadRequest3D> meshReqs;
        meshReqs.reserve(data->meshes.size());
        for (const PreparedModelMesh& src : data->meshes) {
            meshReqs.push_back({
                .baseMesh = &src.baseMesh,
                .weights = src.hasSkinning
                    ? std::span<const SkinVertexWeights>(src.skinWeights)
                    : std::span<const SkinVertexWeights>{},
                .extraLods = src.extraLods,
                .baseMinScreenSize = src.baseMinScreenSize,
            });
        }
        model.ownedMeshes_ = renderer.RegisterMeshesWithLods(meshReqs);
    }

    // 3. Build model part table.
    std::shared_ptr<Material> fallbackMat;
    model.parts_.reserve(data->parts.size());
    for (PreparedModelPart& src : data->parts) {
        std::shared_ptr<Material> mat;
        if (src.materialIndex < model.materials_.size()) {
            mat = model.materials_[src.materialIndex];
        } else {
            if (!fallbackMat) {
                fallbackMat = Material::Create("Default", Color3f{1.0f, 1.0f, 1.0f});
                fallbackMat->AddExtension<Illumination>(Illumination{});
                fallbackMat->AddExtension<Shadow>(Shadow{
                    .cast = data->options.castShadows,
                    .receive = data->options.receiveShadows,
                });
                model.materials_.push_back(fallbackMat);
            }
            mat = fallbackMat;
        }

        model.parts_.push_back(ModelPart3D{
            .mesh = model.ownedMeshes_[src.meshIndex],
            .material = std::move(mat),
            .localTransform = src.localTransform,
            .name = std::move(src.name),
            .skinIndex = src.skinIndex,
        });
    }

    model.skeletons_ = std::move(data->skeletons);
    model.animations_ = std::move(data->animations);
    return model;
}

Model3D Model3D::Load(SceneRenderer3D& renderer, std::string_view assetPath, const ModelLoadOptions& options) {
    if (gActiveModelPreloadBank) {
        Model3D preloaded;
        if (gActiveModelPreloadBank->Take(assetPath, options, preloaded)) {
            return preloaded;
        }
    }
    return CommitGpu(renderer, PrepareCpu(assetPath, options));
}

std::size_t Model3D::AppendInstances(std::vector<Object3D>& outObjects, const Transform3D& rootTransform,
    Color3f colorTint) const {
    const std::size_t firstIndex = outObjects.size();
    outObjects.reserve(firstIndex + parts_.size());
    for (const ModelPart3D& part : parts_) {
        outObjects.emplace_back(
            part.mesh, CombineTransform3D(rootTransform, part.localTransform), part.material, colorTint);
    }
    return firstIndex;
}

void Model3D::UpdateInstances(std::span<Object3D> objects, std::size_t firstIndex,
    const Transform3D& rootTransform) const noexcept {
    if (firstIndex + parts_.size() > objects.size()) {
        return;
    }
    for (std::size_t i = 0; i < parts_.size(); ++i) {
        objects[firstIndex + i].transform = CombineTransform3D(rootTransform, parts_[i].localTransform);
    }
}

std::shared_ptr<AnimationClipAsset> Model3D::FindAnimation(std::string_view name) const noexcept {
    for (const auto& clip : animations_) {
        if (clip && clip->Name() == name) {
            return clip;
        }
    }
    return nullptr;
}

Animator Model3D::CreateAnimator(std::size_t skeletonIndex) const {
    if (skeletonIndex >= skeletons_.size() || !skeletons_[skeletonIndex]) {
        throw std::runtime_error("Model3D has no skeleton at requested index");
    }
    return Animator(skeletons_[skeletonIndex]);
}

void Model3D::BindAnimator(std::span<Object3D> objects, std::size_t firstIndex, const Animator& animator,
    std::int32_t skinIndex, float boundsPadding) const noexcept {
    if (firstIndex + parts_.size() > objects.size()) {
        return;
    }
    const SkinnedPose pose = animator.BuildSkinnedPose(boundsPadding);
    for (std::size_t i = 0; i < parts_.size(); ++i) {
        if (parts_[i].skinIndex >= 0 && (skinIndex < 0 || parts_[i].skinIndex == skinIndex)) {
            if (SkinnedPose* existing = objects[firstIndex + i].GetExtension<SkinnedPose>()) {
                *existing = pose;
            } else {
                objects[firstIndex + i].AddExtension<SkinnedPose>(pose);
            }
        }
    }
}

std::uint64_t Model3D::SpawnEntities(
    ecs::EcsWorld& world,
    const Transform3D& rootTransform,
    const char* name,
    std::uint64_t parentEntityId,
    Color3f colorTint,
    bool isViewmodel,
    std::vector<std::uint64_t>* outPartEntities) const {
    flecs::world& fw = world.Raw();
    flecs::entity root{};
    if (parentEntityId != 0) {
        const flecs::entity parentEnt(fw, parentEntityId);
        if (parentEnt.is_alive()) {
            root = name ? fw.entity(name).child_of(parentEnt) : fw.entity().child_of(parentEnt);
        }
    }
    if (!root.is_valid()) {
        root = name ? fw.entity(name) : fw.entity();
    }

    root.set<ecs::LocalTransform>({rootTransform})
        .set<ecs::WorldTransform>({rootTransform});
    if (isViewmodel) {
        root.add<ecs::ViewmodelTag>();
    }

    if (outPartEntities) {
        outPartEntities->clear();
        outPartEntities->reserve(parts_.size());
    }

    for (std::size_t i = 0; i < parts_.size(); ++i) {
        const ModelPart3D& part = parts_[i];
        flecs::entity partEnt = fw.entity().child_of(root);
        if (!part.name.empty()) {
            partEnt.set_name(part.name.c_str());
        }
        partEnt.set<ecs::LocalTransform>({part.localTransform})
            .set<ecs::WorldTransform>({CombineTransform3D(rootTransform, part.localTransform)})
            .set<ecs::MeshRenderer>({
                .mesh = part.mesh,
                .material = part.material,
                .colorTint = colorTint,
                .visible = true,
            });
        if (isViewmodel) {
            partEnt.add<ecs::ViewmodelTag>();
        }
        if (part.skinIndex >= 0) {
            partEnt.set<ecs::SkinnedMeshComponent>({
                .pose = {},
                .skinIndex = part.skinIndex,
                .active = false,
            });
        }
        if (outPartEntities) {
            outPartEntities->push_back(partEnt.id());
        }
    }

    return root.id();
}

void Model3D::BindAnimatorEntities(
    ecs::EcsWorld& world,
    std::span<const std::uint64_t> partEntities,
    const Animator& animator,
    std::int32_t skinIndex,
    float boundsPadding) const noexcept {
    const std::size_t count = std::min(parts_.size(), partEntities.size());
    const SkinnedPose pose = animator.BuildSkinnedPose(boundsPadding);
    flecs::world& fw = world.Raw();
    for (std::size_t i = 0; i < count; ++i) {
        if (parts_[i].skinIndex >= 0 && (skinIndex < 0 || parts_[i].skinIndex == skinIndex)) {
            const flecs::entity partEnt(fw, partEntities[i]);
            if (partEnt.is_alive()) {
                partEnt.set<ecs::SkinnedMeshComponent>({
                    .pose = pose,
                    .skinIndex = parts_[i].skinIndex,
                    .active = true,
                });
            }
        }
    }
}

} // namespace gck
