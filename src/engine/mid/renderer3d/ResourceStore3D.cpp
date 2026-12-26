#include "mid/renderer3d/ResourceStore3D.hpp"

#include "core/AssetFormat.hpp"
#include "mid/SceneRenderer3D.hpp"
#include "mid/TextureLoader.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace gck::detail3d {
namespace {

// NRI's AS stage also covers copy and post-build operations, incompatible with mesh SRVs.
constexpr nri::AccessStage vertexAccess{nri::AccessBits::VERTEX_BUFFER | nri::AccessBits::SHADER_RESOURCE,
    nri::StageBits::ALL};
constexpr nri::AccessStage indexAccess{nri::AccessBits::INDEX_BUFFER | nri::AccessBits::SHADER_RESOURCE,
    nri::StageBits::ALL};

nri::Format GtexFormatToNri(GtexPixelFormat format) noexcept {
    switch (format) {
        case GtexPixelFormat::RGBA8_SRGB:     return nri::Format::RGBA8_SRGB;
        case GtexPixelFormat::RGBA8_UNORM:    return nri::Format::RGBA8_UNORM;
        case GtexPixelFormat::BC1_RGBA_SRGB:  return nri::Format::BC1_RGBA_SRGB;
        case GtexPixelFormat::BC1_RGBA_UNORM: return nri::Format::BC1_RGBA_UNORM;
        case GtexPixelFormat::BC4_UNORM:      return nri::Format::BC4_R_UNORM;
        case GtexPixelFormat::BC5_UNORM:      return nri::Format::BC5_RG_UNORM;
        case GtexPixelFormat::BC7_RGBA_SRGB:  return nri::Format::BC7_RGBA_SRGB;
        case GtexPixelFormat::BC7_RGBA_UNORM: return nri::Format::BC7_RGBA_UNORM;
        case GtexPixelFormat::Unknown:
        default:                              return nri::Format::UNKNOWN;
    }
}

std::uint32_t GrowCapacitySafe(std::uint32_t current, std::uint32_t required, std::uint32_t initialMin,
    std::uint64_t elementSize) {
    std::uint32_t next = current ? current : initialMin;
    while (next < required) {
        if (next > std::numeric_limits<std::uint32_t>::max() / 2) {
            next = required;
            break;
        }
        next *= 2;
    }
    if (static_cast<std::uint64_t>(next) > std::numeric_limits<std::uint64_t>::max() / elementSize) {
        throw std::overflow_error("GPU buffer capacity byte size overflow");
    }
    return next;
}

struct PreparedMeshBatchItem {
    std::vector<std::uint32_t> combinedIndices;
    std::span<const std::uint32_t> uploadIndices;
    std::span<const Vertex3D> vertices;
    std::span<const SkinVertexWeights> weights;
    std::array<MeshLodRange, MaxMeshLods> lodRanges{};
    std::uint32_t lodCount = 1;
    std::uint32_t vCount = 0;
    std::uint32_t lod0IndexCount = 0;
    std::uint32_t totalICount = 0;
    std::uint32_t baseVertex = 0;
    std::uint32_t baseIndex = 0;
    std::uint32_t baseSkinWeight = 0xFFFFFFFFu;
    bool hasSkinning = false;
    Vec3 center{0.0f, 0.0f, 0.0f};
    float boundingRadius = 1.0f;
    Vec3 boundsMin{-0.5f, -0.5f, -0.5f};
    Vec3 boundsMax{0.5f, 0.5f, 0.5f};
};

} // namespace

ResourceStore3D::ResourceStore3D(GpuContext& gpu, nri::DescriptorSet* materialTextureSet,
    std::uint32_t maxMaterialTextures)
    : gpu_(gpu),
      materialTextureSet_(materialTextureSet),
      maxMaterialTextures_(std::clamp(maxMaterialTextures, MinMaterialTextures, MaxMaterialTexturesLimit)),
      textureSlots_(maxMaterialTextures_) {
    CreateDefaultTextures();
    EnsureMeshBufferCapacity(2048, 6144);
}

void ResourceStore3D::ProcessDeferredFrees(bool forceAll) noexcept {
    const std::uint64_t nowFrame = gpu_.FrameIndex();
    while (!pendingMeshFrees_.empty() && (forceAll || nowFrame >= pendingMeshFrees_.front().readyFrame)) {
        const PendingMeshFree& f = pendingMeshFrees_.front();
        vertexAllocator_.Free(f.baseVertex, f.vertexCount);
        indexAllocator_.Free(f.baseIndex, f.totalIndexCount);
        if (f.hasSkinning) {
            skinWeightAllocator_.Free(f.baseSkinWeight, f.vertexCount);
        }
        pendingMeshFrees_.erase(pendingMeshFrees_.begin());
    }
    while (!pendingTextureSlotFrees_.empty() &&
        (forceAll || nowFrame >= pendingTextureSlotFrees_.front().readyFrame)) {
        freeTextureSlots_.push_back(pendingTextureSlotFrees_.front().slotIndex);
        pendingTextureSlotFrees_.erase(pendingTextureSlotFrees_.begin());
    }
}

void ResourceStore3D::CreateDefaultTextures() {
    const auto& core = gpu_.Core();

    static constexpr std::array<std::uint8_t, 4> kWhite{255, 255, 255, 255};
    static constexpr std::array<std::uint8_t, 4> kFlatNormal{128, 128, 255, 255};

    struct DefaultSpec {
        std::uint32_t slot;
        const std::uint8_t* pixels;
        nri::Format format;
    };
    const std::array<DefaultSpec, 3> specs{{
        {DefaultAlbedoSlot, kWhite.data(), nri::Format::RGBA8_SRGB},
        {DefaultNormalSlot, kFlatNormal.data(), nri::Format::RGBA8_UNORM},
        {DefaultOrmSlot, kWhite.data(), nri::Format::RGBA8_UNORM},
    }};

    std::array<TextureUploadSlice, 3> uploads{};
    for (std::size_t i = 0; i < specs.size(); ++i) {
        TextureSlot& slot = textureSlots_[specs[i].slot];
        const nri::TextureDesc desc{
            .type = nri::TextureType::TEXTURE_2D,
            .usage = nri::TextureUsageBits::SHADER_RESOURCE,
            .format = specs[i].format,
            .width = 1,
            .height = 1,
            .mipNum = 1,
            .layerNum = 1,
            .sampleNum = 1,
        };
        CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, desc,
            slot.texture.Out(core)), "Create default 3D material texture");
        uploads[i] = {
            .dst = slot.texture.Get(),
            .data = specs[i].pixels,
            .rowPitch = 4,
            .width = 1,
            .height = 1,
        };
    }

    gpu_.UploadResources(uploads, {});

    for (const DefaultSpec& spec : specs) {
        TextureSlot& slot = textureSlots_[spec.slot];
        CheckNri(core.CreateTextureView({
            .texture = slot.texture.Get(),
            .type = nri::TextureView::TEXTURE,
            .planes = nri::PlaneBits::COLOR,
        }, slot.srv.Out(core)), "Create default 3D material texture SRV");
        slot.refCount = 1;
        slot.occupied = true;
    }

    std::vector<const nri::Descriptor*> initialDescriptors(
        maxMaterialTextures_, textureSlots_[DefaultAlbedoSlot].srv.Get());
    initialDescriptors[DefaultAlbedoSlot] = textureSlots_[DefaultAlbedoSlot].srv.Get();
    initialDescriptors[DefaultNormalSlot] = textureSlots_[DefaultNormalSlot].srv.Get();
    initialDescriptors[DefaultOrmSlot] = textureSlots_[DefaultOrmSlot].srv.Get();

    const nri::UpdateDescriptorRangeDesc update{
        .descriptorSet = materialTextureSet_,
        .rangeIndex = 0,
        .baseDescriptor = 0,
        .descriptors = initialDescriptors.data(),
        .descriptorNum = maxMaterialTextures_,
    };
    core.UpdateDescriptorRanges(&update, 1);
}

void ResourceStore3D::EnsureMeshBufferCapacity(std::uint32_t requiredVertices, std::uint32_t requiredIndices) {
    const auto& core = gpu_.Core();
    const bool growVertices = requiredVertices > vertexCapacity_;
    const bool growIndices = requiredIndices > indexCapacity_;
    if (!growVertices && !growIndices) {
        return;
    }
    auto meshUsage = nri::BufferUsageBits::SHADER_RESOURCE;
    if (core.GetDeviceDesc(gpu_.Device()).tiers.rayTracing >= 2)
        meshUsage |= nri::BufferUsageBits::ACCELERATION_STRUCTURE_BUILD_INPUT;

    if (growVertices) {
        const std::uint32_t newCapacity = GrowCapacitySafe(vertexCapacity_, requiredVertices, 2048u, sizeof(Vertex3D));
        NriBuffer newBuffer;
        const std::uint64_t bytes = static_cast<std::uint64_t>(newCapacity) * sizeof(Vertex3D);
        CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
            {
                .size = bytes,
                .structureStride = sizeof(Vertex3D),
                .usage = nri::BufferUsageBits::VERTEX | meshUsage,
            }, newBuffer.Out(core)), "Create 3D vertex buffer");

        NriDescriptor newSrv;
        CheckNri(core.CreateBufferView({
            .buffer = newBuffer.Get(),
            .type = nri::BufferView::STRUCTURED_BUFFER,
            .offset = 0,
            .size = bytes,
            .structureStride = sizeof(Vertex3D),
        }, newSrv.Out(core)), "Create 3D vertex buffer SRV");

        if (vertexBuffer_ && meshBuffersInitialized_) {
            const std::uint64_t copyCount = std::min(vertexCapacity_, vertexAllocator_.HighWaterMark());
            const std::uint64_t copyBytes = copyCount * sizeof(Vertex3D);
            if (copyBytes > 0) {
                gpu_.CopyBufferRegion(*newBuffer, 0, *vertexBuffer_, 0, copyBytes, vertexAccess, vertexAccess);
            }
        }
        if (vertexBufferSrv_) gpu_.DeferRelease(std::move(vertexBufferSrv_));
        if (vertexBuffer_) gpu_.DeferRelease(std::move(vertexBuffer_));
        vertexBufferSrv_ = std::move(newSrv);
        vertexBuffer_ = std::move(newBuffer);
        vertexCapacity_ = newCapacity;
        ++bufferRevision_;
    }

    if (growIndices) {
        const std::uint32_t newCapacity = GrowCapacitySafe(indexCapacity_, requiredIndices, 6144u, sizeof(std::uint32_t));
        NriBuffer newBuffer;
        const std::uint64_t bytes = static_cast<std::uint64_t>(newCapacity) * sizeof(std::uint32_t);
        CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
            {bytes, sizeof(std::uint32_t), nri::BufferUsageBits::INDEX | meshUsage},
            newBuffer.Out(core)), "Create 3D index buffer");
        NriDescriptor newSrv;
        CheckNri(core.CreateBufferView({newBuffer.Get(), nri::BufferView::STRUCTURED_BUFFER, 0, bytes,
            nri::Format::UNKNOWN, sizeof(std::uint32_t)}, newSrv.Out(core)), "Create 3D index SRV");
        if (indexBuffer_ && meshBuffersInitialized_) {
            const std::uint64_t copyCount = std::min(indexCapacity_, indexAllocator_.HighWaterMark());
            const std::uint64_t copyBytes = copyCount * sizeof(std::uint32_t);
            if (copyBytes > 0) {
                gpu_.CopyBufferRegion(*newBuffer, 0, *indexBuffer_, 0, copyBytes, indexAccess, indexAccess);
            }
        }
        if (indexBufferSrv_) gpu_.DeferRelease(std::move(indexBufferSrv_));
        if (indexBuffer_) gpu_.DeferRelease(std::move(indexBuffer_));
        indexBufferSrv_ = std::move(newSrv);
        indexBuffer_ = std::move(newBuffer);
        indexCapacity_ = newCapacity;
    }
}

void ResourceStore3D::EnsureSkinWeightCapacity(std::uint32_t requiredSkinVertices) {
    if (requiredSkinVertices <= skinWeightCapacity_) {
        return;
    }

    const std::uint32_t newCapacity =
        GrowCapacitySafe(skinWeightCapacity_, requiredSkinVertices, 2048u, sizeof(SkinVertexWeights));

    const auto& core = gpu_.Core();
    NriBuffer newBuffer;
    const std::uint64_t bytes = static_cast<std::uint64_t>(newCapacity) * sizeof(SkinVertexWeights);
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
        {
            .size = bytes,
            .structureStride = sizeof(SkinVertexWeights),
            .usage = nri::BufferUsageBits::SHADER_RESOURCE,
        }, newBuffer.Out(core)), "Create 3D skin weight buffer");

    NriDescriptor newSrv;
    CheckNri(core.CreateBufferView({
        .buffer = newBuffer.Get(),
        .type = nri::BufferView::STRUCTURED_BUFFER,
        .offset = 0,
        .size = bytes,
        .structureStride = sizeof(SkinVertexWeights),
    }, newSrv.Out(core)), "Create 3D skin weight buffer SRV");

    if (skinWeightBuffer_ && skinWeightsInitialized_) {
        const std::uint64_t copyCount = std::min(skinWeightCapacity_, skinWeightAllocator_.HighWaterMark());
        const std::uint64_t copyBytes = copyCount * sizeof(SkinVertexWeights);
        if (copyBytes > 0) {
            constexpr nri::AccessStage kSkinAccess{nri::AccessBits::SHADER_RESOURCE, nri::StageBits::COMPUTE_SHADER};
            gpu_.CopyBufferRegion(*newBuffer, 0, *skinWeightBuffer_, 0, copyBytes, kSkinAccess, kSkinAccess);
        }
    }

    if (skinWeightSrv_) gpu_.DeferRelease(std::move(skinWeightSrv_));
    if (skinWeightBuffer_) gpu_.DeferRelease(std::move(skinWeightBuffer_));
    skinWeightSrv_ = std::move(newSrv);
    skinWeightBuffer_ = std::move(newBuffer);
    skinWeightCapacity_ = newCapacity;
    ++bufferRevision_;
}

MeshHandle ResourceStore3D::RegisterMesh(const Mesh3DData& data, bool generateLods) {
    (void)generateLods;
    const MeshUploadRequest req{&data, {}, {}, 0.0f};
    return RegisterMeshesWithLods(std::span<const MeshUploadRequest>(&req, 1))[0];
}

MeshHandle ResourceStore3D::RegisterMeshWithLods(const Mesh3DData& baseMesh, std::span<const MeshLodLevel> extraLods,
    float baseMinScreenSize) {
    const MeshUploadRequest req{&baseMesh, {}, extraLods, baseMinScreenSize};
    return RegisterMeshesWithLods(std::span<const MeshUploadRequest>(&req, 1))[0];
}

MeshHandle ResourceStore3D::RegisterSkinnedMesh(const Mesh3DData& data, std::span<const SkinVertexWeights> weights,
    bool generateLods) {
    (void)generateLods;
    const MeshUploadRequest req{&data, weights, {}, 0.0f};
    return RegisterMeshesWithLods(std::span<const MeshUploadRequest>(&req, 1))[0];
}

MeshHandle ResourceStore3D::RegisterSkinnedMeshWithLods(const Mesh3DData& baseMesh,
    std::span<const SkinVertexWeights> weights, std::span<const MeshLodLevel> extraLods, float baseMinScreenSize) {
    const MeshUploadRequest req{&baseMesh, weights, extraLods, baseMinScreenSize};
    return RegisterMeshesWithLods(std::span<const MeshUploadRequest>(&req, 1))[0];
}

std::vector<MeshHandle> ResourceStore3D::RegisterMeshesWithLods(std::span<const MeshUploadRequest> requests) {
    if (requests.empty()) {
        return {};
    }
    ProcessDeferredFrees(false);

    std::vector<PreparedMeshBatchItem> prepared(requests.size());
    bool anySkinning = false;
    for (std::size_t idx = 0; idx < requests.size(); ++idx) {
        const MeshUploadRequest& req = requests[idx];
        if (!req.baseMesh || req.baseMesh->vertices.empty() || req.baseMesh->indices.empty()) {
            throw std::invalid_argument("3D mesh must contain vertices and indices");
        }
        const Mesh3DData& data = *req.baseMesh;
        if ((data.indices.size() % 3u) != 0u) {
            throw std::invalid_argument("3D mesh index count must be a multiple of 3");
        }
        const bool hasSkinning = !req.weights.empty();
        if (hasSkinning && req.weights.size() != data.vertices.size()) {
            throw std::invalid_argument("3D skinned mesh weights count must match vertex count");
        }
        anySkinning = anySkinning || hasSkinning;

        PreparedMeshBatchItem& item = prepared[idx];
        item.vertices = data.vertices;
        item.weights = req.weights;
        item.hasSkinning = hasSkinning;
        item.vCount = static_cast<std::uint32_t>(data.vertices.size());
        item.lod0IndexCount = static_cast<std::uint32_t>(data.indices.size());

        Vec3 minPos = data.vertices[0].position;
        Vec3 maxPos = data.vertices[0].position;
        for (const Vertex3D& v : data.vertices) {
            minPos.x = std::min(minPos.x, v.position.x);
            minPos.y = std::min(minPos.y, v.position.y);
            minPos.z = std::min(minPos.z, v.position.z);
            maxPos.x = std::max(maxPos.x, v.position.x);
            maxPos.y = std::max(maxPos.y, v.position.y);
            maxPos.z = std::max(maxPos.z, v.position.z);
        }
        item.boundsMin = minPos;
        item.boundsMax = maxPos;
        item.center = (minPos + maxPos) * 0.5f;
        float maxRadiusSq = 0.0f;
        for (const Vertex3D& v : data.vertices) {
            maxRadiusSq = std::max(maxRadiusSq, LengthSq(v.position - item.center));
        }
        item.boundingRadius = std::sqrt(maxRadiusSq);

        item.lodCount = 1u;
        item.lodRanges[0] = {.baseIndex = 0u, .indexCount = item.lod0IndexCount, .minScreenSize = 0.0f};
        if (!req.extraLods.empty()) {
            const std::size_t extraCount = std::min<std::size_t>(req.extraLods.size(), MaxMeshLods - 1u);
            std::size_t totalIndices = data.indices.size();
            for (std::size_t l = 0; l < extraCount; ++l) {
                const auto& level = req.extraLods[l];
                if (level.indices.empty() || (level.indices.size() % 3u) != 0u) {
                    throw std::invalid_argument("Explicit mesh LOD indices must be non-empty and a multiple of 3");
                }
                totalIndices += level.indices.size();
            }
            item.combinedIndices.reserve(totalIndices);
            item.combinedIndices.insert(item.combinedIndices.end(), data.indices.begin(), data.indices.end());
            item.lodRanges[0].minScreenSize = req.baseMinScreenSize;
            for (std::size_t l = 0; l < extraCount; ++l) {
                const auto& level = req.extraLods[l];
                const auto relBase = static_cast<std::uint32_t>(item.combinedIndices.size());
                const auto count = static_cast<std::uint32_t>(level.indices.size());
                item.combinedIndices.insert(item.combinedIndices.end(), level.indices.begin(), level.indices.end());
                item.lodRanges[item.lodCount++] = {.baseIndex = relBase, .indexCount = count,
                    .minScreenSize = level.minScreenSize};
            }
            item.lodRanges[item.lodCount - 1u].minScreenSize = 0.0f;
        }

        item.uploadIndices = item.combinedIndices.empty()
            ? std::span<const std::uint32_t>(data.indices)
            : std::span<const std::uint32_t>(item.combinedIndices);
        if (std::any_of(item.uploadIndices.begin(), item.uploadIndices.end(),
                [&](auto index) { return index >= item.vCount; })) {
            throw std::invalid_argument("Mesh index exceeds vertex range");
        }
        item.totalICount = static_cast<std::uint32_t>(item.uploadIndices.size());
    }

    for (PreparedMeshBatchItem& item : prepared) {
        item.baseVertex = vertexAllocator_.Allocate(item.vCount);
        item.baseIndex = indexAllocator_.Allocate(item.totalICount);
        item.baseSkinWeight = item.hasSkinning ? skinWeightAllocator_.Allocate(item.vCount) : 0xFFFFFFFFu;
        for (std::uint32_t l = 0; l < item.lodCount; ++l) {
            item.lodRanges[l].baseIndex += item.baseIndex;
        }
    }

    try {
        EnsureMeshBufferCapacity(vertexAllocator_.HighWaterMark(), indexAllocator_.HighWaterMark());
        if (anySkinning) {
            EnsureSkinWeightCapacity(skinWeightAllocator_.HighWaterMark());
        }

        const nri::AccessStage vertexBefore = meshBuffersInitialized_
            ? vertexAccess
            : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};
        const nri::AccessStage indexBefore = meshBuffersInitialized_
            ? indexAccess
            : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};
        const nri::AccessStage skinBefore = skinWeightsInitialized_
            ? nri::AccessStage{nri::AccessBits::SHADER_RESOURCE, nri::StageBits::COMPUTE_SHADER}
            : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};

        std::vector<BufferUploadSlice> uploads;
        uploads.reserve(prepared.size() * 3u);
        for (const PreparedMeshBatchItem& item : prepared) {
            uploads.push_back({
                .dst = vertexBuffer_.Get(),
                .dstOffset = static_cast<std::uint64_t>(item.baseVertex) * sizeof(Vertex3D),
                .data = item.vertices.data(),
                .size = static_cast<std::uint64_t>(item.vCount) * sizeof(Vertex3D),
                .before = vertexBefore,
                .after = vertexAccess,
            });
            uploads.push_back({
                .dst = indexBuffer_.Get(),
                .dstOffset = static_cast<std::uint64_t>(item.baseIndex) * sizeof(std::uint32_t),
                .data = item.uploadIndices.data(),
                .size = static_cast<std::uint64_t>(item.totalICount) * sizeof(std::uint32_t),
                .before = indexBefore,
                .after = indexAccess,
            });
            if (item.hasSkinning) {
                uploads.push_back({
                    .dst = skinWeightBuffer_.Get(),
                    .dstOffset = static_cast<std::uint64_t>(item.baseSkinWeight) * sizeof(SkinVertexWeights),
                    .data = item.weights.data(),
                    .size = static_cast<std::uint64_t>(item.vCount) * sizeof(SkinVertexWeights),
                    .before = skinBefore,
                    .after = {nri::AccessBits::SHADER_RESOURCE, nri::StageBits::COMPUTE_SHADER},
                });
            }
        }

        gpu_.UploadResources({}, uploads);
        meshBuffersInitialized_ = true;
        if (anySkinning) {
            skinWeightsInitialized_ = true;
        }

        std::vector<MeshHandle> handles;
        handles.reserve(prepared.size());
        for (const PreparedMeshBatchItem& item : prepared) {
            std::uint32_t slotIndex = 0;
            if (!freeMeshIndices_.empty()) {
                slotIndex = freeMeshIndices_.back();
                freeMeshIndices_.pop_back();
            } else {
                slotIndex = static_cast<std::uint32_t>(meshSlots_.size());
                meshSlots_.emplace_back();
            }
            MeshSlot& slot = meshSlots_[slotIndex];
            slot.mesh = {
                item.baseVertex,
                item.vCount,
                item.baseIndex,
                item.lod0IndexCount,
                item.totalICount,
                item.lodCount,
                item.lodRanges,
                item.baseSkinWeight,
                item.hasSkinning,
                item.center,
                item.boundingRadius,
                item.boundsMin,
                item.boundsMax,
            };
            slot.occupied = true;
            handles.push_back(MeshHandle{slotIndex, slot.generation});
        }
        return handles;
    } catch (...) {
        for (const PreparedMeshBatchItem& item : prepared) {
            if (item.vCount > 0) {
                vertexAllocator_.Free(item.baseVertex, item.vCount);
                indexAllocator_.Free(item.baseIndex, item.totalICount);
                if (item.hasSkinning) {
                    skinWeightAllocator_.Free(item.baseSkinWeight, item.vCount);
                }
            }
        }
        throw;
    }
}

bool ResourceStore3D::UnregisterMesh(MeshHandle handle) {
    return UnregisterMeshes(std::span<const MeshHandle>(&handle, 1)) > 0u;
}

std::uint32_t ResourceStore3D::UnregisterMeshes(std::span<const MeshHandle> handles) {
    const std::uint64_t readyFrame = gpu_.FrameIndex() + GpuContext::FramesInFlight + 1ull;
    std::uint32_t removed = 0;
    for (MeshHandle handle : handles) {
        if (!handle.IsValid() || handle.index >= meshSlots_.size()) {
            continue;
        }
        MeshSlot& slot = meshSlots_[handle.index];
        if (!slot.occupied || slot.generation != handle.generation) {
            continue;
        }
        pendingMeshFrees_.push_back({
            .readyFrame = readyFrame,
            .baseVertex = slot.mesh.baseVertex,
            .vertexCount = slot.mesh.vertexCount,
            .baseIndex = slot.mesh.baseIndex,
            .totalIndexCount = slot.mesh.totalIndexCount,
            .baseSkinWeight = slot.mesh.baseSkinWeight,
            .hasSkinning = slot.mesh.hasSkinning,
        });
        slot.occupied = false;
        ++slot.generation;
        freeMeshIndices_.push_back(handle.index);
        ++removed;
    }
    return removed;
}

const GpuMesh* ResourceStore3D::FindMesh(MeshHandle handle) const noexcept {
    if (!handle.IsValid() || handle.index >= meshSlots_.size()) {
        return nullptr;
    }
    const MeshSlot& slot = meshSlots_[handle.index];
    if (!slot.occupied || slot.generation != handle.generation) {
        return nullptr;
    }
    return &slot.mesh;
}

std::uint32_t ResourceStore3D::AcquireTextureSlot() {
    ProcessDeferredFrees(false);
    if (!freeTextureSlots_.empty()) {
        const std::uint32_t slot = freeTextureSlots_.back();
        freeTextureSlots_.pop_back();
        return slot;
    }
    if (nextTextureSlot_ < maxMaterialTextures_) {
        return nextTextureSlot_++;
    }
    if (!pendingTextureSlotFrees_.empty()) {
        gpu_.WaitIdle();
        ProcessDeferredFrees(true);
        if (!freeTextureSlots_.empty()) {
            const std::uint32_t slot = freeTextureSlots_.back();
            freeTextureSlots_.pop_back();
            return slot;
        }
    }
    throw std::runtime_error("SceneRenderer3D material texture capacity exceeded (max " +
        std::to_string(maxMaterialTextures_) + ")");
}

TextureHandle ResourceStore3D::LoadTexture(std::string_view assetPath, bool srgb) {
    (void)srgb;
    const std::vector<TextureHandle> handles = LoadTextures(std::span<const std::string_view>(&assetPath, 1));
    return handles[0];
}

void ResourceStore3D::CommitGtexUploadBatch(std::span<const PendingGtexUpload> pending,
    std::span<const std::uint32_t> incrementedCachedSlots, std::vector<TextureHandle>& results) {
    if (pending.empty()) {
        return;
    }

    std::vector<std::uint32_t> acquiredSlots;
    try {
        const auto& core = gpu_.Core();
        std::size_t totalSliceCount = 0;
        for (const PendingGtexUpload& item : pending) {
            totalSliceCount += item.gtex->header.mipCount;
        }

        acquiredSlots.reserve(pending.size());
        std::vector<NriTexture> createdTextures(pending.size());
        std::vector<NriDescriptor> createdSrvs(pending.size());
        std::vector<TextureUploadSlice> slices;
        slices.reserve(totalSliceCount);

        for (std::size_t k = 0; k < pending.size(); ++k) {
            const std::uint32_t slotIndex = AcquireTextureSlot();
            acquiredSlots.push_back(slotIndex);

            const GtexHeader& hdr = pending[k].gtex->header;
            const nri::TextureDesc desc{
                .type = nri::TextureType::TEXTURE_2D,
                .usage = nri::TextureUsageBits::SHADER_RESOURCE,
                .format = GtexFormatToNri(hdr.format),
                .width = static_cast<nri::Dim_t>(hdr.width),
                .height = static_cast<nri::Dim_t>(hdr.height),
                .mipNum = static_cast<nri::Dim_t>(hdr.mipCount),
                .layerNum = 1,
                .sampleNum = 1,
            };
            CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, desc,
                createdTextures[k].Out(core)), "Create 3D material texture (.gtex)");

            for (std::uint32_t m = 0; m < hdr.mipCount; ++m) {
                const GtexMipDesc& mip = pending[k].gtex->mips[m];
                slices.push_back({
                    .dst = createdTextures[k].Get(),
                    .data = pending[k].gtex->fileBytes.data() + mip.dataOffset,
                    .rowPitch = mip.rowPitch,
                    .width = mip.width,
                    .height = mip.height,
                    .rowCount = mip.rowCount,
                    .mipOffset = static_cast<std::uint16_t>(m),
                    .layerOffset = 0,
                });
            }
        }

        gpu_.UploadResources(slices, {});

        std::vector<const nri::Descriptor*> srvPtrs(pending.size());
        std::vector<nri::UpdateDescriptorRangeDesc> updates;
        updates.reserve(pending.size());
        for (std::size_t k = 0; k < pending.size(); ++k) {
            CheckNri(core.CreateTextureView({
                .texture = createdTextures[k].Get(),
                .type = nri::TextureView::TEXTURE,
                .mipNum = nri::REMAINING,
                .planes = nri::PlaneBits::COLOR,
            }, createdSrvs[k].Out(core)), "Create 3D material texture SRV (.gtex)");
            srvPtrs[k] = createdSrvs[k].Get();
            updates.push_back({
                .descriptorSet = materialTextureSet_,
                .rangeIndex = 0,
                .baseDescriptor = acquiredSlots[k],
                .descriptors = &srvPtrs[k],
                .descriptorNum = 1,
            });
        }

        textureCache_.reserve(textureCache_.size() + pending.size());
        core.UpdateDescriptorRanges(updates.data(), static_cast<std::uint32_t>(updates.size()));

        for (std::size_t k = 0; k < pending.size(); ++k) {
            const std::uint32_t slotIndex = acquiredSlots[k];
            TextureSlot& slot = textureSlots_[slotIndex];
            slot.texture = std::move(createdTextures[k]);
            slot.srv = std::move(createdSrvs[k]);
            slot.canonicalPath = pending[k].canonicalPath;
            slot.refCount = pending[k].refCount;
            slot.occupied = true;
            textureCache_[slot.canonicalPath] = slotIndex;

            const TextureHandle handle{slotIndex, slot.generation};
            for (const std::size_t outIdx : pending[k].outputIndices) {
                results[outIdx] = handle;
            }
        }
    } catch (...) {
        for (std::uint32_t slotIndex : incrementedCachedSlots) {
            if (textureSlots_[slotIndex].refCount > 0u) {
                --textureSlots_[slotIndex].refCount;
            }
        }
        for (std::uint32_t slotIndex : acquiredSlots) {
            freeTextureSlots_.push_back(slotIndex);
        }
        throw;
    }
}

std::vector<TextureHandle> ResourceStore3D::LoadTextures(std::span<const std::string_view> assetPaths) {
    if (assetPaths.empty()) {
        return {};
    }

    std::vector<TextureHandle> results(assetPaths.size());
    std::vector<LoadedGtex> loadedStorage;
    loadedStorage.reserve(assetPaths.size());
    std::vector<PendingGtexUpload> pending;
    pending.reserve(assetPaths.size());
    std::unordered_map<std::string, std::size_t, TransparentStringHash, std::equal_to<>> pendingIndexByPath;
    pendingIndexByPath.reserve(assetPaths.size());
    std::vector<std::uint32_t> incrementedCachedSlots;
    incrementedCachedSlots.reserve(assetPaths.size());

    try {
        for (std::size_t i = 0; i < assetPaths.size(); ++i) {
            const std::string_view path = assetPaths[i];
            if (path.empty()) {
                throw std::invalid_argument("3D texture asset path must not be empty");
            }

            std::string canonicalPath = MapSourceToCookedPath(path);
            if (const auto cacheIt = textureCache_.find(canonicalPath); cacheIt != textureCache_.end()) {
                const std::uint32_t slotIndex = cacheIt->second;
                TextureSlot& slot = textureSlots_[slotIndex];
                ++slot.refCount;
                incrementedCachedSlots.push_back(slotIndex);
                results[i] = TextureHandle{slotIndex, slot.generation};
                continue;
            }

            if (const auto pendIt = pendingIndexByPath.find(canonicalPath); pendIt != pendingIndexByPath.end()) {
                PendingGtexUpload& existing = pending[pendIt->second];
                ++existing.refCount;
                existing.outputIndices.push_back(i);
                continue;
            }

            LoadedGtex gtex = LoadAssetGtex(path);
            if (gtex.header.arrayLayers != 1u) {
                throw std::runtime_error("3D material texture '" + std::string(path) +
                    "' must be a single-layer 2D .gtex texture");
            }
            if (GtexFormatToNri(gtex.header.format) == nri::Format::UNKNOWN) {
                throw std::runtime_error("3D material texture '" + std::string(path) +
                    "' has an unsupported .gtex pixel format");
            }

            loadedStorage.push_back(std::move(gtex));
            const std::size_t pendingIdx = pending.size();
            pendingIndexByPath.emplace(canonicalPath, pendingIdx);
            PendingGtexUpload item{};
            item.canonicalPath = std::move(canonicalPath);
            item.gtex = &loadedStorage.back();
            item.refCount = 1u;
            item.outputIndices.push_back(i);
            pending.push_back(std::move(item));
        }
    } catch (...) {
        for (std::uint32_t slotIndex : incrementedCachedSlots) {
            if (textureSlots_[slotIndex].refCount > 0u) {
                --textureSlots_[slotIndex].refCount;
            }
        }
        throw;
    }

    CommitGtexUploadBatch(pending, incrementedCachedSlots, results);
    return results;
}

std::vector<TextureHandle> ResourceStore3D::UploadPreparedTextures(std::span<const PreparedTextureUpload> items) {
    if (items.empty()) {
        return {};
    }

    std::vector<TextureHandle> results(items.size());
    std::vector<PendingGtexUpload> pending;
    pending.reserve(items.size());
    std::unordered_map<std::string, std::size_t, TransparentStringHash, std::equal_to<>> pendingIndexByPath;
    pendingIndexByPath.reserve(items.size());
    std::vector<std::uint32_t> incrementedCachedSlots;
    incrementedCachedSlots.reserve(items.size());

    try {
        for (std::size_t i = 0; i < items.size(); ++i) {
            const PreparedTextureUpload& req = items[i];
            if (req.assetPath.empty()) {
                throw std::invalid_argument("3D texture asset path must not be empty");
            }

            std::string canonicalPath = MapSourceToCookedPath(req.assetPath);
            if (const auto cacheIt = textureCache_.find(canonicalPath); cacheIt != textureCache_.end()) {
                const std::uint32_t slotIndex = cacheIt->second;
                TextureSlot& slot = textureSlots_[slotIndex];
                ++slot.refCount;
                incrementedCachedSlots.push_back(slotIndex);
                results[i] = TextureHandle{slotIndex, slot.generation};
                continue;
            }

            if (const auto pendIt = pendingIndexByPath.find(canonicalPath); pendIt != pendingIndexByPath.end()) {
                PendingGtexUpload& existing = pending[pendIt->second];
                ++existing.refCount;
                existing.outputIndices.push_back(i);
                continue;
            }

            if (!req.gtex) {
                throw std::invalid_argument("Prepared .gtex texture is null for '" + std::string(req.assetPath) + "'");
            }
            if (req.gtex->header.arrayLayers != 1u) {
                throw std::runtime_error("3D material texture '" + std::string(req.assetPath) +
                    "' must be a single-layer 2D .gtex texture");
            }
            if (GtexFormatToNri(req.gtex->header.format) == nri::Format::UNKNOWN) {
                throw std::runtime_error("3D material texture '" + std::string(req.assetPath) +
                    "' has an unsupported .gtex pixel format");
            }

            const std::size_t pendingIdx = pending.size();
            pendingIndexByPath.emplace(canonicalPath, pendingIdx);
            PendingGtexUpload item{};
            item.canonicalPath = std::move(canonicalPath);
            item.gtex = req.gtex;
            item.refCount = 1u;
            item.outputIndices.push_back(i);
            pending.push_back(std::move(item));
        }
    } catch (...) {
        for (std::uint32_t slotIndex : incrementedCachedSlots) {
            if (textureSlots_[slotIndex].refCount > 0u) {
                --textureSlots_[slotIndex].refCount;
            }
        }
        throw;
    }

    CommitGtexUploadBatch(pending, incrementedCachedSlots, results);
    return results;
}

TextureHandle ResourceStore3D::CreateTexture(std::uint16_t width, std::uint16_t height,
    std::span<const std::uint8_t> rgba, bool srgb) {
    const TextureCreateRequest req{width, height, rgba, srgb};
    const std::vector<TextureHandle> handles = CreateTextures(std::span<const TextureCreateRequest>(&req, 1));
    return handles[0];
}

std::vector<TextureHandle> ResourceStore3D::CreateTextures(std::span<const TextureCreateRequest> requests) {
    if (requests.empty()) {
        return {};
    }

    for (const TextureCreateRequest& req : requests) {
        const std::uint64_t expectedBytes = static_cast<std::uint64_t>(req.width) * req.height * 4u;
        if (expectedBytes == 0 || req.rgba.size() != expectedBytes) {
            throw std::invalid_argument("3D texture data must contain width * height RGBA8 pixels");
        }
    }

    const auto& core = gpu_.Core();
    std::vector<std::uint32_t> acquiredSlots;
    acquiredSlots.reserve(requests.size());
    std::vector<NriTexture> createdTextures(requests.size());
    std::vector<NriDescriptor> createdSrvs(requests.size());

    try {
        std::vector<TextureUploadSlice> slices;
        slices.reserve(requests.size());

        for (std::size_t i = 0; i < requests.size(); ++i) {
            const std::uint32_t slotIndex = AcquireTextureSlot();
            acquiredSlots.push_back(slotIndex);

            const nri::TextureDesc desc{
                .type = nri::TextureType::TEXTURE_2D,
                .usage = nri::TextureUsageBits::SHADER_RESOURCE,
                .format = requests[i].srgb ? nri::Format::RGBA8_SRGB : nri::Format::RGBA8_UNORM,
                .width = requests[i].width,
                .height = requests[i].height,
                .mipNum = 1,
                .layerNum = 1,
                .sampleNum = 1,
            };
            CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, desc,
                createdTextures[i].Out(core)), "Create 3D material texture");

            slices.push_back({
                .dst = createdTextures[i].Get(),
                .data = requests[i].rgba.data(),
                .rowPitch = static_cast<std::uint32_t>(requests[i].width) * 4u,
                .width = requests[i].width,
                .height = requests[i].height,
                .rowCount = requests[i].height,
                .mipOffset = 0,
                .layerOffset = 0,
            });
        }

        gpu_.UploadResources(slices, {});

        std::vector<const nri::Descriptor*> srvPtrs(requests.size());
        std::vector<nri::UpdateDescriptorRangeDesc> updates;
        updates.reserve(requests.size());
        for (std::size_t i = 0; i < requests.size(); ++i) {
            CheckNri(core.CreateTextureView({
                .texture = createdTextures[i].Get(),
                .type = nri::TextureView::TEXTURE,
                .mipNum = nri::REMAINING,
                .planes = nri::PlaneBits::COLOR,
            }, createdSrvs[i].Out(core)), "Create 3D material texture SRV");
            srvPtrs[i] = createdSrvs[i].Get();
            updates.push_back({
                .descriptorSet = materialTextureSet_,
                .rangeIndex = 0,
                .baseDescriptor = acquiredSlots[i],
                .descriptors = &srvPtrs[i],
                .descriptorNum = 1,
            });
        }
        core.UpdateDescriptorRanges(updates.data(), static_cast<std::uint32_t>(updates.size()));

        std::vector<TextureHandle> handles;
        handles.reserve(requests.size());
        for (std::size_t i = 0; i < requests.size(); ++i) {
            TextureSlot& slot = textureSlots_[acquiredSlots[i]];
            slot.texture = std::move(createdTextures[i]);
            slot.srv = std::move(createdSrvs[i]);
            slot.canonicalPath.clear();
            slot.refCount = 1;
            slot.occupied = true;
            handles.push_back(TextureHandle{acquiredSlots[i], slot.generation});
        }
        return handles;
    } catch (...) {
        for (std::uint32_t slotIndex : acquiredSlots) {
            freeTextureSlots_.push_back(slotIndex);
        }
        throw;
    }
}

bool ResourceStore3D::UnloadTexture(TextureHandle handle) {
    return UnloadTextures(std::span<const TextureHandle>(&handle, 1)) > 0u;
}

std::uint32_t ResourceStore3D::UnloadTextures(std::span<const TextureHandle> handles) {
    const std::uint64_t readyFrame = gpu_.FrameIndex() + GpuContext::FramesInFlight + 1ull;
    const nri::Descriptor* fallback = textureSlots_[DefaultAlbedoSlot].srv.Get();
    std::vector<nri::UpdateDescriptorRangeDesc> resets;
    resets.reserve(handles.size());
    std::uint32_t unloaded = 0;

    for (TextureHandle handle : handles) {
        if (!handle.IsValid() || handle.slot < 3 || handle.slot >= maxMaterialTextures_) {
            continue;
        }
        TextureSlot& slot = textureSlots_[handle.slot];
        if (!slot.occupied || slot.generation != handle.generation) {
            continue;
        }
        if (slot.refCount > 1u) {
            --slot.refCount;
            ++unloaded;
            continue;
        }

        if (!slot.canonicalPath.empty()) {
            const auto cacheIt = textureCache_.find(slot.canonicalPath);
            if (cacheIt != textureCache_.end() && cacheIt->second == handle.slot) {
                textureCache_.erase(cacheIt);
            }
            slot.canonicalPath.clear();
        }

        resets.push_back({
            .descriptorSet = materialTextureSet_,
            .rangeIndex = 0,
            .baseDescriptor = handle.slot,
            .descriptors = &fallback,
            .descriptorNum = 1,
        });

        if (slot.srv) gpu_.DeferRelease(std::move(slot.srv));
        if (slot.texture) gpu_.DeferRelease(std::move(slot.texture));
        slot.refCount = 0;
        slot.occupied = false;
        ++slot.generation;
        pendingTextureSlotFrees_.push_back({readyFrame, handle.slot});
        ++unloaded;
    }

    if (!resets.empty()) {
        gpu_.Core().UpdateDescriptorRanges(resets.data(), static_cast<std::uint32_t>(resets.size()));
    }
    return unloaded;
}

std::uint32_t ResourceStore3D::ResolveTextureSlot(TextureHandle handle, std::uint32_t fallbackSlot) const noexcept {
    if (!handle.IsValid() || handle.slot >= maxMaterialTextures_) {
        return fallbackSlot;
    }
    const TextureSlot& slot = textureSlots_[handle.slot];
    return (slot.occupied && slot.generation == handle.generation) ? handle.slot : fallbackSlot;
}

} // namespace gck::detail3d
