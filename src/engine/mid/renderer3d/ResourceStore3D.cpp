#include "mid/renderer3d/ResourceStore3D.hpp"

#include "core/AssetFormat.hpp"
#include "mid/TextureLoader.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace gck::detail3d {
namespace {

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

std::uint64_t ComputeTextureCacheKey(std::string_view assetPath) {
    const std::string cookedPath = MapSourceToCookedPath(assetPath);
    const std::uint64_t hash = HashAssetPath(cookedPath);
    return hash != 0u ? hash : 1u;
}

} // namespace

ResourceStore3D::ResourceStore3D(GpuContext& gpu, nri::DescriptorSet* materialTextureSet)
    : gpu_(gpu), materialTextureSet_(materialTextureSet) {
    CreateDefaultTextures();
    EnsureMeshBufferCapacity(2048, 6144);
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

    // Batch-upload all 3 neutral defaults in a single GPU submit.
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

    std::array<const nri::Descriptor*, MaxMaterialTextures> initialDescriptors{};
    initialDescriptors.fill(textureSlots_[DefaultAlbedoSlot].srv.Get());
    initialDescriptors[DefaultAlbedoSlot] = textureSlots_[DefaultAlbedoSlot].srv.Get();
    initialDescriptors[DefaultNormalSlot] = textureSlots_[DefaultNormalSlot].srv.Get();
    initialDescriptors[DefaultOrmSlot] = textureSlots_[DefaultOrmSlot].srv.Get();

    const nri::UpdateDescriptorRangeDesc update{
        .descriptorSet = materialTextureSet_,
        .rangeIndex = 0,
        .baseDescriptor = 0,
        .descriptors = initialDescriptors.data(),
        .descriptorNum = MaxMaterialTextures,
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

    if (meshBuffersInitialized_) {
        gpu_.WaitIdle();
    }

    if (growVertices) {
        std::uint32_t newCapacity = vertexCapacity_ ? vertexCapacity_ : 2048;
        while (newCapacity < requiredVertices) {
            newCapacity *= 2;
        }
        NriBuffer newBuffer;
        const std::uint64_t bytes = static_cast<std::uint64_t>(newCapacity) * sizeof(Vertex3D);
        CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
            {
                .size = bytes,
                .structureStride = sizeof(Vertex3D),
                .usage = nri::BufferUsageBits::VERTEX | nri::BufferUsageBits::SHADER_RESOURCE,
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
                constexpr nri::AccessStage kVertexAccess{
                    nri::AccessBits::VERTEX_BUFFER | nri::AccessBits::SHADER_RESOURCE,
                    nri::StageBits::VERTEX_SHADER | nri::StageBits::COMPUTE_SHADER,
                };
                gpu_.CopyBufferRegion(*newBuffer, 0, *vertexBuffer_, 0, copyBytes, kVertexAccess, kVertexAccess);
            }
        }
        vertexBufferSrv_ = std::move(newSrv);
        vertexBuffer_ = std::move(newBuffer);
        vertexCapacity_ = newCapacity;
        ++bufferRevision_;
    }

    if (growIndices) {
        std::uint32_t newCapacity = indexCapacity_ ? indexCapacity_ : 6144;
        while (newCapacity < requiredIndices) {
            newCapacity *= 2;
        }
        NriBuffer newBuffer;
        const std::uint64_t bytes = static_cast<std::uint64_t>(newCapacity) * sizeof(std::uint32_t);
        CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
            {.size = bytes, .usage = nri::BufferUsageBits::INDEX}, newBuffer.Out(core)), "Create 3D index buffer");
        if (indexBuffer_ && meshBuffersInitialized_) {
            const std::uint64_t copyCount = std::min(indexCapacity_, indexAllocator_.HighWaterMark());
            const std::uint64_t copyBytes = copyCount * sizeof(std::uint32_t);
            if (copyBytes > 0) {
                gpu_.CopyBufferRegion(*newBuffer, 0, *indexBuffer_, 0, copyBytes,
                    {nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT},
                    {nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT});
            }
        }
        indexBuffer_ = std::move(newBuffer);
        indexCapacity_ = newCapacity;
    }
}

void ResourceStore3D::EnsureSkinWeightCapacity(std::uint32_t requiredSkinVertices) {
    if (requiredSkinVertices <= skinWeightCapacity_) {
        return;
    }

    if (skinWeightsInitialized_) {
        gpu_.WaitIdle();
    }

    std::uint32_t newCapacity = skinWeightCapacity_ ? skinWeightCapacity_ : 2048;
    while (newCapacity < requiredSkinVertices) {
        newCapacity *= 2;
    }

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

    skinWeightSrv_ = std::move(newSrv);
    skinWeightBuffer_ = std::move(newBuffer);
    skinWeightCapacity_ = newCapacity;
    ++bufferRevision_;
}

MeshHandle ResourceStore3D::RegisterMesh(const Mesh3DData& data, bool generateLods) {
    (void)generateLods;
    return RegisterMeshInternal(data, {}, {}, 0.0f);
}

MeshHandle ResourceStore3D::RegisterMeshWithLods(const Mesh3DData& baseMesh, std::span<const MeshLodLevel> extraLods,
    float baseMinScreenSize) {
    return RegisterMeshInternal(baseMesh, {}, extraLods, baseMinScreenSize);
}

MeshHandle ResourceStore3D::RegisterSkinnedMesh(const Mesh3DData& data, std::span<const SkinVertexWeights> weights,
    bool generateLods) {
    (void)generateLods;
    return RegisterMeshInternal(data, weights, {}, 0.0f);
}

MeshHandle ResourceStore3D::RegisterSkinnedMeshWithLods(const Mesh3DData& baseMesh,
    std::span<const SkinVertexWeights> weights, std::span<const MeshLodLevel> extraLods, float baseMinScreenSize) {
    return RegisterMeshInternal(baseMesh, weights, extraLods, baseMinScreenSize);
}

MeshHandle ResourceStore3D::RegisterMeshInternal(const Mesh3DData& data, std::span<const SkinVertexWeights> weights,
    std::span<const MeshLodLevel> explicitExtraLods, float baseMinScreenSize) {
    if (data.vertices.empty() || data.indices.empty()) {
        throw std::invalid_argument("3D mesh must contain vertices and indices");
    }
    if ((data.indices.size() % 3u) != 0u) {
        throw std::invalid_argument("3D mesh index count must be a multiple of 3");
    }
    const bool hasSkinning = !weights.empty();
    if (hasSkinning && weights.size() != data.vertices.size()) {
        throw std::invalid_argument("3D skinned mesh weights count must match vertex count");
    }

    // Compute tight AABB center and bounding sphere radius around that center.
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
    const Vec3 center = (minPos + maxPos) * 0.5f;
    float maxRadiusSq = 0.0f;
    for (const Vertex3D& v : data.vertices) {
        maxRadiusSq = std::max(maxRadiusSq, LengthSq(v.position - center));
    }
    const float boundingRadius = std::sqrt(maxRadiusSq);

    const auto vCount = static_cast<std::uint32_t>(data.vertices.size());
    const auto lod0IndexCount = static_cast<std::uint32_t>(data.indices.size());

    // Build contiguous LOD index stream [LOD0 | LOD1 | ... | LODk] sharing the same LOD0 vertex range.
    std::vector<std::uint32_t> combinedIndices;
    std::array<MeshLodRange, MaxMeshLods> lodRanges{};
    std::uint32_t lodCount = 1u;
    lodRanges[0] = {.baseIndex = 0u, .indexCount = lod0IndexCount, .minScreenSize = 0.0f};

    if (!explicitExtraLods.empty()) {
        const std::size_t extraCount = std::min<std::size_t>(explicitExtraLods.size(), MaxMeshLods - 1u);
        std::size_t totalIndices = data.indices.size();
        for (std::size_t l = 0; l < extraCount; ++l) {
            const auto& level = explicitExtraLods[l];
            if (level.indices.empty() || (level.indices.size() % 3u) != 0u) {
                throw std::invalid_argument("Explicit mesh LOD indices must be non-empty and a multiple of 3");
            }
            totalIndices += level.indices.size();
        }
        combinedIndices.reserve(totalIndices);
        combinedIndices.insert(combinedIndices.end(), data.indices.begin(), data.indices.end());
        lodRanges[0].minScreenSize = baseMinScreenSize;
        for (std::size_t l = 0; l < extraCount; ++l) {
            const auto& level = explicitExtraLods[l];
            const auto relBase = static_cast<std::uint32_t>(combinedIndices.size());
            const auto count = static_cast<std::uint32_t>(level.indices.size());
            combinedIndices.insert(combinedIndices.end(), level.indices.begin(), level.indices.end());
            lodRanges[lodCount++] = {.baseIndex = relBase, .indexCount = count, .minScreenSize = level.minScreenSize};
        }
        lodRanges[lodCount - 1u].minScreenSize = 0.0f;
    }

    const std::span<const std::uint32_t> uploadIndices =
        combinedIndices.empty() ? std::span<const std::uint32_t>(data.indices) : std::span<const std::uint32_t>(combinedIndices);
    const auto totalICount = static_cast<std::uint32_t>(uploadIndices.size());

    const std::uint32_t baseVertex = vertexAllocator_.Allocate(vCount);
    const std::uint32_t baseIndex = indexAllocator_.Allocate(totalICount);
    const std::uint32_t baseSkinWeight = hasSkinning ? skinWeightAllocator_.Allocate(vCount) : 0xFFFFFFFFu;

    for (std::uint32_t l = 0; l < lodCount; ++l) {
        lodRanges[l].baseIndex += baseIndex;
    }

    try {
        EnsureMeshBufferCapacity(vertexAllocator_.HighWaterMark(), indexAllocator_.HighWaterMark());
        if (hasSkinning) {
            EnsureSkinWeightCapacity(skinWeightAllocator_.HighWaterMark());
        }

        const nri::AccessStage vertexBefore = meshBuffersInitialized_
            ? nri::AccessStage{nri::AccessBits::VERTEX_BUFFER | nri::AccessBits::SHADER_RESOURCE,
                  nri::StageBits::VERTEX_SHADER | nri::StageBits::COMPUTE_SHADER}
            : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};
        const nri::AccessStage indexBefore = meshBuffersInitialized_
            ? nri::AccessStage{nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT}
            : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};
        const nri::AccessStage skinBefore = skinWeightsInitialized_
            ? nri::AccessStage{nri::AccessBits::SHADER_RESOURCE, nri::StageBits::COMPUTE_SHADER}
            : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};

        std::array<BufferUploadSlice, 3> uploads{};
        uploads[0] = {
            .dst = vertexBuffer_.Get(),
            .dstOffset = static_cast<std::uint64_t>(baseVertex) * sizeof(Vertex3D),
            .data = data.vertices.data(),
            .size = static_cast<std::uint64_t>(vCount) * sizeof(Vertex3D),
            .before = vertexBefore,
            .after = {nri::AccessBits::VERTEX_BUFFER | nri::AccessBits::SHADER_RESOURCE,
                nri::StageBits::VERTEX_SHADER | nri::StageBits::COMPUTE_SHADER},
        };
        uploads[1] = {
            .dst = indexBuffer_.Get(),
            .dstOffset = static_cast<std::uint64_t>(baseIndex) * sizeof(std::uint32_t),
            .data = uploadIndices.data(),
            .size = static_cast<std::uint64_t>(totalICount) * sizeof(std::uint32_t),
            .before = indexBefore,
            .after = {nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT},
        };
        std::size_t uploadCount = 2;
        if (hasSkinning) {
            uploads[2] = {
                .dst = skinWeightBuffer_.Get(),
                .dstOffset = static_cast<std::uint64_t>(baseSkinWeight) * sizeof(SkinVertexWeights),
                .data = weights.data(),
                .size = static_cast<std::uint64_t>(vCount) * sizeof(SkinVertexWeights),
                .before = skinBefore,
                .after = {nri::AccessBits::SHADER_RESOURCE, nri::StageBits::COMPUTE_SHADER},
            };
            uploadCount = 3;
        }

        gpu_.UploadResources({}, std::span<const BufferUploadSlice>(uploads.data(), uploadCount));
        meshBuffersInitialized_ = true;
        if (hasSkinning) {
            skinWeightsInitialized_ = true;
        }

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
            baseVertex,
            vCount,
            baseIndex,
            lod0IndexCount,
            totalICount,
            lodCount,
            lodRanges,
            baseSkinWeight,
            hasSkinning,
            center,
            boundingRadius,
        };
        slot.occupied = true;
        return MeshHandle{slotIndex, slot.generation};
    } catch (...) {
        vertexAllocator_.Free(baseVertex, vCount);
        indexAllocator_.Free(baseIndex, totalICount);
        if (hasSkinning) {
            skinWeightAllocator_.Free(baseSkinWeight, vCount);
        }
        throw;
    }
}

bool ResourceStore3D::UnregisterMesh(MeshHandle handle) {
    if (!handle.IsValid() || handle.index >= meshSlots_.size()) {
        return false;
    }
    MeshSlot& slot = meshSlots_[handle.index];
    if (!slot.occupied || slot.generation != handle.generation) {
        return false;
    }
    gpu_.WaitIdle();
    vertexAllocator_.Free(slot.mesh.baseVertex, slot.mesh.vertexCount);
    indexAllocator_.Free(slot.mesh.baseIndex, slot.mesh.totalIndexCount);
    if (slot.mesh.hasSkinning) {
        skinWeightAllocator_.Free(slot.mesh.baseSkinWeight, slot.mesh.vertexCount);
    }
    slot.occupied = false;
    ++slot.generation;
    freeMeshIndices_.push_back(handle.index);
    return true;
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
    if (!freeTextureSlots_.empty()) {
        const std::uint32_t slot = freeTextureSlots_.back();
        freeTextureSlots_.pop_back();
        return slot;
    }
    if (nextTextureSlot_ >= MaxMaterialTextures) {
        throw std::runtime_error("SceneRenderer3D material texture capacity exceeded (max " +
            std::to_string(MaxMaterialTextures) + ")");
    }
    return nextTextureSlot_++;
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

        // Single batched GPU upload for all newly loaded .gtex textures and their pre-baked mips.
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

        // Reserve cache capacity before updating descriptors & committing slots for strong exception safety.
        textureCache_.reserve(textureCache_.size() + pending.size());
        core.UpdateDescriptorRanges(updates.data(), static_cast<std::uint32_t>(updates.size()));

        for (std::size_t k = 0; k < pending.size(); ++k) {
            const std::uint32_t slotIndex = acquiredSlots[k];
            TextureSlot& slot = textureSlots_[slotIndex];
            slot.texture = std::move(createdTextures[k]);
            slot.srv = std::move(createdSrvs[k]);
            slot.cacheKey = pending[k].cacheKey;
            slot.refCount = pending[k].refCount;
            slot.occupied = true;
            textureCache_[slot.cacheKey] = slotIndex;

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
    std::unordered_map<std::uint64_t, std::size_t> pendingIndexByKey;
    pendingIndexByKey.reserve(assetPaths.size());
    std::vector<std::uint32_t> incrementedCachedSlots;
    incrementedCachedSlots.reserve(assetPaths.size());

    try {
        for (std::size_t i = 0; i < assetPaths.size(); ++i) {
            const std::string_view path = assetPaths[i];
            if (path.empty()) {
                throw std::invalid_argument("3D texture asset path must not be empty");
            }

            const std::uint64_t cacheKey = ComputeTextureCacheKey(path);
            if (const auto cacheIt = textureCache_.find(cacheKey); cacheIt != textureCache_.end()) {
                const std::uint32_t slotIndex = cacheIt->second;
                TextureSlot& slot = textureSlots_[slotIndex];
                ++slot.refCount;
                incrementedCachedSlots.push_back(slotIndex);
                results[i] = TextureHandle{slotIndex, slot.generation};
                continue;
            }

            if (const auto pendIt = pendingIndexByKey.find(cacheKey); pendIt != pendingIndexByKey.end()) {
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
            PendingGtexUpload item{};
            item.cacheKey = cacheKey;
            item.gtex = &loadedStorage.back();
            item.refCount = 1u;
            item.outputIndices.push_back(i);
            pending.push_back(std::move(item));
            pendingIndexByKey.emplace(cacheKey, pendingIdx);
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
    std::unordered_map<std::uint64_t, std::size_t> pendingIndexByKey;
    pendingIndexByKey.reserve(items.size());
    std::vector<std::uint32_t> incrementedCachedSlots;
    incrementedCachedSlots.reserve(items.size());

    try {
        for (std::size_t i = 0; i < items.size(); ++i) {
            const PreparedTextureUpload& req = items[i];
            if (req.assetPath.empty()) {
                throw std::invalid_argument("3D texture asset path must not be empty");
            }

            const std::uint64_t cacheKey = ComputeTextureCacheKey(req.assetPath);
            if (const auto cacheIt = textureCache_.find(cacheKey); cacheIt != textureCache_.end()) {
                const std::uint32_t slotIndex = cacheIt->second;
                TextureSlot& slot = textureSlots_[slotIndex];
                ++slot.refCount;
                incrementedCachedSlots.push_back(slotIndex);
                results[i] = TextureHandle{slotIndex, slot.generation};
                continue;
            }

            if (const auto pendIt = pendingIndexByKey.find(cacheKey); pendIt != pendingIndexByKey.end()) {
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
            PendingGtexUpload item{};
            item.cacheKey = cacheKey;
            item.gtex = req.gtex;
            item.refCount = 1u;
            item.outputIndices.push_back(i);
            pending.push_back(std::move(item));
            pendingIndexByKey.emplace(cacheKey, pendingIdx);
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

        // Single batched GPU upload for all procedural textures.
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
            slot.cacheKey = 0;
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
    if (!handle.IsValid() || handle.slot < 3 || handle.slot >= MaxMaterialTextures) {
        return false;
    }
    TextureSlot& slot = textureSlots_[handle.slot];
    if (!slot.occupied || slot.generation != handle.generation) {
        return false;
    }
    if (slot.refCount > 1u) {
        --slot.refCount;
        return true;
    }

    if (slot.cacheKey != 0u) {
        const auto cacheIt = textureCache_.find(slot.cacheKey);
        if (cacheIt != textureCache_.end() && cacheIt->second == handle.slot) {
            textureCache_.erase(cacheIt);
        }
        slot.cacheKey = 0u;
    }

    gpu_.WaitIdle();
    const nri::Descriptor* fallback = textureSlots_[DefaultAlbedoSlot].srv.Get();
    const nri::UpdateDescriptorRangeDesc reset{
        .descriptorSet = materialTextureSet_,
        .rangeIndex = 0,
        .baseDescriptor = handle.slot,
        .descriptors = &fallback,
        .descriptorNum = 1,
    };
    gpu_.Core().UpdateDescriptorRanges(&reset, 1);

    slot.srv.Reset();
    slot.texture.Reset();
    slot.refCount = 0;
    slot.occupied = false;
    ++slot.generation;
    freeTextureSlots_.push_back(handle.slot);
    return true;
}

std::uint32_t ResourceStore3D::ResolveTextureSlot(TextureHandle handle, std::uint32_t fallbackSlot) const noexcept {
    if (!handle.IsValid() || handle.slot >= MaxMaterialTextures) {
        return fallbackSlot;
    }
    const TextureSlot& slot = textureSlots_[handle.slot];
    return (slot.occupied && slot.generation == handle.generation) ? handle.slot : fallbackSlot;
}

} // namespace gck::detail3d
