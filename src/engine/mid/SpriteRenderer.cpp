#include "mid/SpriteRenderer.hpp"

#include "mid/TextureLoader.hpp"

#include <SpritePS.hpp>
#include <SpriteVS.hpp>
#ifndef NDEBUG
#include <SpriteWireframePS.hpp>
#endif

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <utility>

namespace gck {
namespace {

struct SpriteInstance {
    float centerX, centerY;
    float axisXX, axisXY;
    float axisYX, axisYY;
};

SpriteInstance MakeSpriteInstance(const Transform& transform, std::uint16_t textureWidth, std::uint16_t textureHeight,
    float inverseWidth, float inverseHeight, float aspect, float inverseAspect) noexcept {
    const Size2D size = transform.size ? *transform.size :
        Size2D{textureWidth * inverseWidth, textureHeight * inverseHeight};
    const float centerX = 2.0f * transform.position.x - 1.0f;
    const float centerY = 1.0f - 2.0f * transform.position.y;
    if (transform.rotationRadians == 0.0f) {
        return {centerX, centerY, size.width, 0.0f, 0.0f, -size.height};
    }
    const float sine = std::sin(transform.rotationRadians);
    const float cosine = std::cos(transform.rotationRadians);
    return {
        centerX, centerY,
        size.width * cosine, -size.width * sine * aspect,
        -size.height * sine * inverseAspect, -size.height * cosine,
    };
}

} // namespace

std::unique_ptr<SpriteRenderer> SpriteRenderer::Create(GpuContext& gpu, std::uint32_t textureCapacity,
    SpriteFilter filter, std::uint32_t initialInstanceCapacity) {
    auto renderer = std::unique_ptr<SpriteRenderer>(
        new SpriteRenderer(gpu, textureCapacity, filter, initialInstanceCapacity));
    renderer->Initialize();
    return renderer;
}

void SpriteRenderer::Initialize() {
    const auto& core = gpu_.Core();
    textures_.reserve(textureCapacity_);
    batches_.reserve(16);

    const nri::Filter nriFilter = filter_ == SpriteFilter::Linear ? nri::Filter::LINEAR : nri::Filter::NEAREST;
    nri::RootSamplerDesc sampler{};
    sampler.shaderStages = nri::StageBits::FRAGMENT_SHADER;
    sampler.desc.filters = {nriFilter, nriFilter, nriFilter};
    sampler.desc.addressModes = {nri::AddressMode::CLAMP_TO_EDGE, nri::AddressMode::CLAMP_TO_EDGE,
        nri::AddressMode::CLAMP_TO_EDGE};
    const nri::DescriptorRangeDesc texture{0, 1, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER};
    const nri::DescriptorSetDesc set{0, &texture, 1};
    const nri::PipelineLayoutDesc layout{
        .rootRegisterSpace = 1,
        .rootSamplers = &sampler,
        .rootSamplerNum = 1,
        .descriptorSets = &set,
        .descriptorSetNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), layout, layout_.Out(core)), "Create sprite pipeline layout");

    const nri::DescriptorPoolDesc pool{.descriptorSetMaxNum = textureCapacity_, .textureMaxNum = textureCapacity_};
    CheckNri(core.CreateDescriptorPool(gpu_.Device(), pool, pool_.Out(core)), "Create sprite descriptor pool");

    EnsureMeshBufferCapacity(4096, 12288);
    EnsureInstanceCapacity(std::max<std::uint32_t>(initialInstanceCapacity_, 64));
}

SpriteRenderer::~SpriteRenderer() {
    gpu_.WaitIdle();
    if (instanceMapped_ && instanceBuffer_) {
        gpu_.Core().UnmapBuffer(*instanceBuffer_);
        instanceMapped_ = nullptr;
    }
#ifndef NDEBUG
    wireframePipeline_.Reset();
#endif
    pipeline_.Reset();
    instanceBuffer_.Reset();
    meshIndexBuffer_.Reset();
    meshVertexBuffer_.Reset();
    textures_.clear();
    pool_.Reset();
    layout_.Reset();
}

nri::DescriptorSet* SpriteRenderer::AcquireDescriptorSet() {
    const std::uint64_t currentFrame = gpu_.FrameIndex();
    std::size_t write = 0;
    for (std::size_t i = 0; i < retiredDescriptorSets_.size(); ++i) {
        const RetiredDescriptorSet& entry = retiredDescriptorSets_[i];
        if (currentFrame >= entry.retireFrame &&
            (currentFrame - entry.retireFrame) >= GpuContext::FramesInFlight) {
            if (entry.set) {
                freeDescriptorSets_.push_back(entry.set);
            }
        } else {
            retiredDescriptorSets_[write++] = entry;
        }
    }
    retiredDescriptorSets_.resize(write);

    if (!freeDescriptorSets_.empty()) {
        nri::DescriptorSet* reused = freeDescriptorSets_.back();
        freeDescriptorSets_.pop_back();
        return reused;
    }
    nri::DescriptorSet* set = nullptr;
    CheckNri(gpu_.Core().AllocateDescriptorSets(*pool_, *layout_, 0, &set, 1, 0),
        "Allocate sprite texture descriptor set");
    return set;
}

void SpriteRenderer::EnsureMeshBufferCapacity(std::uint32_t requiredVertices, std::uint32_t requiredIndices) {
    const auto& core = gpu_.Core();
    const bool growVertices = requiredVertices > meshVertexCapacity_;
    const bool growIndices = requiredIndices > meshIndexCapacity_;
    if (!growVertices && !growIndices) {
        return;
    }

    if (growVertices) {
        std::uint32_t newCapacity = meshVertexCapacity_ ? meshVertexCapacity_ : 4096;
        while (newCapacity < requiredVertices) {
            if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
                newCapacity = requiredVertices;
                break;
            }
            newCapacity *= 2;
        }
        NriBuffer newBuffer;
        const std::uint64_t bytes = static_cast<std::uint64_t>(newCapacity) * sizeof(SpriteVertex);
        CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
            {.size = bytes, .usage = nri::BufferUsageBits::VERTEX}, newBuffer.Out(core)), "Create shared sprite vertex buffer");
        if (meshVertexBuffer_) {
            if (meshBuffersInitialized_) {
                const std::uint64_t copyBytes = static_cast<std::uint64_t>(
                    std::min(meshVertexCapacity_, vertexAllocator_.HighWaterMark())) * sizeof(SpriteVertex);
                if (copyBytes > 0) {
                    gpu_.CopyBufferRegion(*newBuffer, 0, *meshVertexBuffer_, 0, copyBytes,
                        {nri::AccessBits::VERTEX_BUFFER, nri::StageBits::VERTEX_SHADER},
                        {nri::AccessBits::VERTEX_BUFFER, nri::StageBits::VERTEX_SHADER});
                }
            }
            gpu_.DeferRelease(std::move(meshVertexBuffer_));
        }
        meshVertexBuffer_ = std::move(newBuffer);
        meshVertexCapacity_ = newCapacity;
    }

    if (growIndices) {
        std::uint32_t newCapacity = meshIndexCapacity_ ? meshIndexCapacity_ : 12288;
        while (newCapacity < requiredIndices) {
            if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
                newCapacity = requiredIndices;
                break;
            }
            newCapacity *= 2;
        }
        NriBuffer newBuffer;
        const std::uint64_t bytes = static_cast<std::uint64_t>(newCapacity) * sizeof(std::uint32_t);
        CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f,
            {.size = bytes, .usage = nri::BufferUsageBits::INDEX}, newBuffer.Out(core)), "Create shared sprite index buffer");
        if (meshIndexBuffer_) {
            if (meshBuffersInitialized_) {
                const std::uint64_t copyBytes = static_cast<std::uint64_t>(
                    std::min(meshIndexCapacity_, indexAllocator_.HighWaterMark())) * sizeof(std::uint32_t);
                if (copyBytes > 0) {
                    gpu_.CopyBufferRegion(*newBuffer, 0, *meshIndexBuffer_, 0, copyBytes,
                        {nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT},
                        {nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT});
                }
            }
            gpu_.DeferRelease(std::move(meshIndexBuffer_));
        }
        meshIndexBuffer_ = std::move(newBuffer);
        meshIndexCapacity_ = newCapacity;
    }
}

void SpriteRenderer::EnsureInstanceCapacity(std::uint32_t requiredInstances) {
    if (requiredInstances <= instanceCapacity_) {
        return;
    }

    std::uint32_t newCapacity = instanceCapacity_ ? instanceCapacity_ : 64;
    while (newCapacity < requiredInstances) {
        if (newCapacity > std::numeric_limits<std::uint32_t>::max() / 2) {
            newCapacity = requiredInstances;
            break;
        }
        newCapacity *= 2;
    }

    const auto& core = gpu_.Core();
    const std::uint64_t totalBytes = static_cast<std::uint64_t>(newCapacity) * GpuContext::FramesInFlight *
        sizeof(SpriteInstance);
    NriBuffer newBuffer;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {.size = totalBytes, .usage = nri::BufferUsageBits::VERTEX}, newBuffer.Out(core)),
        "Create sprite instance buffer");
    auto* newMapped = static_cast<std::uint8_t*>(core.MapBuffer(*newBuffer, 0, totalBytes));
    if (!newMapped) {
        throw std::runtime_error("Could not persistently map sprite instance buffer");
    }

    if (instanceBuffer_) {
        if (instanceMapped_) {
            core.UnmapBuffer(*instanceBuffer_);
            instanceMapped_ = nullptr;
        }
        gpu_.DeferRelease(std::move(instanceBuffer_));
    }
    instanceBuffer_ = std::move(newBuffer);
    instanceMapped_ = newMapped;
    instanceCapacity_ = newCapacity;
}

void SpriteRenderer::LoadTexture(std::string_view resourceName, const SpriteMeshOptions& meshOptions) {
    const SpriteTextureLoadRequest request{resourceName, meshOptions};
    LoadTextures(std::span<const SpriteTextureLoadRequest>(&request, 1));
}

void SpriteRenderer::LoadTextures(std::span<const SpriteTextureLoadRequest> requests) {
    if (requests.empty()) {
        return;
    }

    struct PendingTexture {
        std::string name;
        LoadedImage image;
        SpriteMesh mesh;
        std::unique_ptr<GpuTexture> gpuTexture;
    };

    std::vector<PendingTexture> pending;
    pending.reserve(requests.size());
    for (const auto& req : requests) {
        if (req.resourceName.empty()) {
            throw std::invalid_argument("Sprite texture resource name must not be empty");
        }
        if (textures_.contains(req.resourceName)) {
            continue;
        }
        const bool duplicateInBatch = std::any_of(pending.begin(), pending.end(),
            [&](const PendingTexture& item) { return item.name == req.resourceName; });
        if (duplicateInBatch) {
            continue;
        }
        if (textures_.size() + pending.size() >= textureCapacity_) {
            throw std::runtime_error("Sprite renderer texture capacity exceeded");
        }
        LoadedImage image = LoadAssetImage(req.resourceName);
        SpriteMesh mesh = BuildSpriteMesh(image.width, image.height, image.Rgba(), req.meshOptions);
        pending.push_back({std::string(req.resourceName), std::move(image), std::move(mesh), nullptr});
    }
    if (pending.empty()) {
        return;
    }

    const auto& core = gpu_.Core();
    std::vector<TextureUploadSlice> textureUploads;
    std::vector<BufferUploadSlice> bufferUploads;
    textureUploads.reserve(pending.size());
    bufferUploads.reserve(pending.size() * 2);

    const nri::AccessStage vertexBefore = meshBuffersInitialized_
        ? nri::AccessStage{nri::AccessBits::VERTEX_BUFFER, nri::StageBits::VERTEX_SHADER}
        : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};
    const nri::AccessStage indexBefore = meshBuffersInitialized_
        ? nri::AccessStage{nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT}
        : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};

    std::vector<std::pair<std::uint32_t, std::uint32_t>> allocatedVerts;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> allocatedIndices;
    std::vector<nri::DescriptorSet*> allocatedSets;
    allocatedVerts.reserve(pending.size());
    allocatedIndices.reserve(pending.size());
    allocatedSets.reserve(pending.size());

    try {
        for (auto& item : pending) {
            item.gpuTexture = std::make_unique<GpuTexture>(item.image.width, item.image.height);
            const nri::TextureDesc desc{
                .type = nri::TextureType::TEXTURE_2D,
                .usage = nri::TextureUsageBits::SHADER_RESOURCE,
                .format = nri::Format::RGBA8_UNORM,
                .width = item.image.width,
                .height = item.image.height,
                .mipNum = 1,
                .layerNum = 1,
                .sampleNum = 1,
            };
            CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, desc,
                item.gpuTexture->texture.Out(core)), "Create sprite texture");

            textureUploads.push_back({
                .dst = item.gpuTexture->texture.Get(),
                .data = item.image.Rgba().data(),
                .rowPitch = static_cast<std::uint32_t>(item.image.width) * 4,
                .width = item.image.width,
                .height = item.image.height,
            });

            if (!item.mesh.indices.empty()) {
                const auto vCount = static_cast<std::uint32_t>(item.mesh.vertices.size());
                const auto iCount = static_cast<std::uint32_t>(item.mesh.indices.size());
                const std::uint32_t baseVertex = vertexAllocator_.Allocate(vCount);
                allocatedVerts.emplace_back(baseVertex, vCount);
                const std::uint32_t baseIndex = indexAllocator_.Allocate(iCount);
                allocatedIndices.emplace_back(baseIndex, iCount);
                EnsureMeshBufferCapacity(vertexAllocator_.HighWaterMark(), indexAllocator_.HighWaterMark());

                item.gpuTexture->baseVertex = baseVertex;
                item.gpuTexture->vertexCount = vCount;
                item.gpuTexture->baseIndex = baseIndex;
                item.gpuTexture->indexCount = iCount;
            }
        }

        for (auto& item : pending) {
            if (!item.mesh.indices.empty()) {
                bufferUploads.push_back({
                    .dst = meshVertexBuffer_.Get(),
                    .dstOffset = static_cast<std::uint64_t>(item.gpuTexture->baseVertex) * sizeof(SpriteVertex),
                    .data = item.mesh.vertices.data(),
                    .size = static_cast<std::uint64_t>(item.gpuTexture->vertexCount) * sizeof(SpriteVertex),
                    .before = vertexBefore,
                    .after = {nri::AccessBits::VERTEX_BUFFER, nri::StageBits::VERTEX_SHADER},
                });
                bufferUploads.push_back({
                    .dst = meshIndexBuffer_.Get(),
                    .dstOffset = static_cast<std::uint64_t>(item.gpuTexture->baseIndex) * sizeof(std::uint32_t),
                    .data = item.mesh.indices.data(),
                    .size = static_cast<std::uint64_t>(item.gpuTexture->indexCount) * sizeof(std::uint32_t),
                    .before = indexBefore,
                    .after = {nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT},
                });
            }
        }

        gpu_.UploadResources(textureUploads, bufferUploads);
        if (!bufferUploads.empty()) {
            meshBuffersInitialized_ = true;
        }

        for (auto& item : pending) {
            const nri::TextureViewDesc view{
                .texture = item.gpuTexture->texture.Get(),
                .type = nri::TextureView::TEXTURE,
                .planes = nri::PlaneBits::COLOR,
            };
            CheckNri(core.CreateTextureView(view, item.gpuTexture->view.Out(core)), "Create sprite texture view");
            item.gpuTexture->set = AcquireDescriptorSet();
            allocatedSets.push_back(item.gpuTexture->set);
            const nri::Descriptor* viewPtr = item.gpuTexture->view.Get();
            const nri::UpdateDescriptorRangeDesc update{
                .descriptorSet = item.gpuTexture->set,
                .descriptors = &viewPtr,
                .descriptorNum = 1,
            };
            core.UpdateDescriptorRanges(&update, 1);
        }

        textures_.reserve(textures_.size() + pending.size());
        for (auto& item : pending) {
            textures_.emplace(std::move(item.name), std::move(item.gpuTexture));
        }
    } catch (...) {
        for (nri::DescriptorSet* set : allocatedSets) {
            if (set) {
                freeDescriptorSets_.push_back(set);
            }
        }
        for (const auto& [offset, count] : allocatedVerts) {
            vertexAllocator_.Free(offset, count);
        }
        for (const auto& [offset, count] : allocatedIndices) {
            indexAllocator_.Free(offset, count);
        }
        throw;
    }
}

void SpriteRenderer::CreateTexture(std::string_view resourceName, std::uint16_t width, std::uint16_t height,
    std::span<const std::uint8_t> rgba, const SpriteMeshOptions& meshOptions) {
    if (resourceName.empty()) {
        throw std::invalid_argument("Sprite texture resource name must not be empty");
    }
    if (textures_.contains(resourceName)) {
        throw std::invalid_argument("Sprite texture already exists: " + std::string(resourceName));
    }

    const auto rowPitch = static_cast<std::uint32_t>(width) * 4;
    const auto bytes = static_cast<std::uint64_t>(rowPitch) * height;
    if (bytes == 0 || rgba.size() != bytes || bytes > std::numeric_limits<std::uint32_t>::max()) {
        throw std::invalid_argument("Sprite texture data must contain width * height RGBA8 pixels");
    }
    if (textures_.size() == textureCapacity_) {
        throw std::runtime_error("Sprite renderer texture capacity exceeded");
    }

    const SpriteMesh mesh = BuildSpriteMesh(width, height, rgba, meshOptions);
    const auto& core = gpu_.Core();
    auto texture = std::make_unique<GpuTexture>(width, height);
    const nri::TextureDesc desc{
        .type = nri::TextureType::TEXTURE_2D,
        .usage = nri::TextureUsageBits::SHADER_RESOURCE,
        .format = nri::Format::RGBA8_UNORM,
        .width = width,
        .height = height,
        .mipNum = 1,
        .layerNum = 1,
        .sampleNum = 1,
    };
    CheckNri(core.CreateCommittedTexture(gpu_.Device(), nri::MemoryLocation::DEVICE, 0.0f, desc, texture->texture.Out(core)),
        "Create sprite texture");

    const TextureUploadSlice texUpload{
        .dst = texture->texture.Get(),
        .data = rgba.data(),
        .rowPitch = rowPitch,
        .width = width,
        .height = height,
    };

    std::vector<BufferUploadSlice> bufUploads;
    bool allocatedMesh = false;
    try {
        if (!mesh.indices.empty()) {
            const auto vCount = static_cast<std::uint32_t>(mesh.vertices.size());
            const auto iCount = static_cast<std::uint32_t>(mesh.indices.size());
            texture->baseVertex = vertexAllocator_.Allocate(vCount);
            texture->vertexCount = vCount;
            texture->baseIndex = indexAllocator_.Allocate(iCount);
            texture->indexCount = iCount;
            allocatedMesh = true;
            EnsureMeshBufferCapacity(vertexAllocator_.HighWaterMark(), indexAllocator_.HighWaterMark());

            const nri::AccessStage vertexBefore = meshBuffersInitialized_
                ? nri::AccessStage{nri::AccessBits::VERTEX_BUFFER, nri::StageBits::VERTEX_SHADER}
                : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};
            const nri::AccessStage indexBefore = meshBuffersInitialized_
                ? nri::AccessStage{nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT}
                : nri::AccessStage{nri::AccessBits::NONE, nri::StageBits::NONE};
            bufUploads.push_back({
                .dst = meshVertexBuffer_.Get(),
                .dstOffset = static_cast<std::uint64_t>(texture->baseVertex) * sizeof(SpriteVertex),
                .data = mesh.vertices.data(),
                .size = static_cast<std::uint64_t>(vCount) * sizeof(SpriteVertex),
                .before = vertexBefore,
                .after = {nri::AccessBits::VERTEX_BUFFER, nri::StageBits::VERTEX_SHADER},
            });
            bufUploads.push_back({
                .dst = meshIndexBuffer_.Get(),
                .dstOffset = static_cast<std::uint64_t>(texture->baseIndex) * sizeof(std::uint32_t),
                .data = mesh.indices.data(),
                .size = static_cast<std::uint64_t>(iCount) * sizeof(std::uint32_t),
                .before = indexBefore,
                .after = {nri::AccessBits::INDEX_BUFFER, nri::StageBits::INDEX_INPUT},
            });
        }

        gpu_.UploadResources(std::span<const TextureUploadSlice>(&texUpload, 1), bufUploads);
        if (!bufUploads.empty()) {
            meshBuffersInitialized_ = true;
        }

        const nri::TextureViewDesc view{
            .texture = texture->texture.Get(),
            .type = nri::TextureView::TEXTURE,
            .planes = nri::PlaneBits::COLOR,
        };
        CheckNri(core.CreateTextureView(view, texture->view.Out(core)), "Create sprite texture view");
        texture->set = AcquireDescriptorSet();
        const nri::Descriptor* viewPtr = texture->view.Get();
        const nri::UpdateDescriptorRangeDesc update{
            .descriptorSet = texture->set,
            .descriptors = &viewPtr,
            .descriptorNum = 1,
        };
        core.UpdateDescriptorRanges(&update, 1);
        textures_.emplace(std::string(resourceName), std::move(texture));
    } catch (...) {
        if (texture && texture->set) {
            freeDescriptorSets_.push_back(texture->set);
        }
        if (allocatedMesh) {
            vertexAllocator_.Free(texture->baseVertex, texture->vertexCount);
            indexAllocator_.Free(texture->baseIndex, texture->indexCount);
        }
        throw;
    }
}

bool SpriteRenderer::UnloadTexture(std::string_view resourceName) {
    const auto it = textures_.find(resourceName);
    if (it == textures_.end()) {
        return false;
    }

    auto& tex = *it->second;
    if (tex.vertexCount > 0) {
        vertexAllocator_.Free(tex.baseVertex, tex.vertexCount);
    }
    if (tex.indexCount > 0) {
        indexAllocator_.Free(tex.baseIndex, tex.indexCount);
    }
    if (tex.set) {
        retiredDescriptorSets_.push_back({gpu_.FrameIndex(), tex.set});
    }
    if (tex.view) {
        gpu_.DeferRelease(std::move(tex.view));
    }
    if (tex.texture) {
        gpu_.DeferRelease(std::move(tex.texture));
    }
    textures_.erase(it);
    return true;
}

SpriteMeshStats SpriteRenderer::TextureMeshStats(std::string_view resourceName) const {
    const auto it = textures_.find(resourceName);
    if (it == textures_.end()) {
        throw std::runtime_error("Sprite texture is not loaded: " + std::string(resourceName));
    }
    const auto& texture = *it->second;
    return {texture.vertexCount, texture.indexCount / 3};
}

NriPipeline SpriteRenderer::BuildPipeline(nri::Format format, bool wireframe) {
    const nri::VertexAttributeDesc attributes[] = {
        {.d3d = {"TEXCOORD", 0}, .vk = {0}, .offset = 0, .format = nri::Format::RG32_SFLOAT, .streamIndex = 0},
        {.d3d = {"INSTANCE", 0}, .vk = {1}, .offset = static_cast<std::uint32_t>(offsetof(SpriteInstance, centerX)),
            .format = nri::Format::RG32_SFLOAT, .streamIndex = 1},
        {.d3d = {"INSTANCE", 1}, .vk = {2}, .offset = static_cast<std::uint32_t>(offsetof(SpriteInstance, axisXX)),
            .format = nri::Format::RG32_SFLOAT, .streamIndex = 1},
        {.d3d = {"INSTANCE", 2}, .vk = {3}, .offset = static_cast<std::uint32_t>(offsetof(SpriteInstance, axisYX)),
            .format = nri::Format::RG32_SFLOAT, .streamIndex = 1},
    };
    const nri::VertexStreamDesc streams[] = {
        {.bindingSlot = 0, .stepRate = nri::VertexStreamStepRate::PER_VERTEX, .stride = sizeof(SpriteVertex)},
        {.bindingSlot = 1, .stepRate = nri::VertexStreamStepRate::PER_INSTANCE, .stride = sizeof(SpriteInstance)},
    };
    const nri::VertexInputDesc vertexInput{
        .attributes = attributes,
        .attributeNum = 4,
        .streams = streams,
        .streamNum = 2,
    };

#ifndef NDEBUG
    const nri::ShaderDesc pixelShader = wireframe
        ? nri::ShaderDesc{nri::StageBits::FRAGMENT_SHADER, SpriteWireframePS, sizeof(SpriteWireframePS)}
        : nri::ShaderDesc{nri::StageBits::FRAGMENT_SHADER, SpritePS, sizeof(SpritePS)};
#else
    (void)wireframe;
    const nri::ShaderDesc pixelShader{nri::StageBits::FRAGMENT_SHADER, SpritePS, sizeof(SpritePS)};
#endif
    const nri::ShaderDesc shaders[] = {
        {nri::StageBits::VERTEX_SHADER, SpriteVS, sizeof(SpriteVS)},
        pixelShader,
    };

    const nri::ColorAttachmentDesc color{
        .format = format,
        .colorBlend = {nri::BlendFactor::SRC_ALPHA, nri::BlendFactor::ONE_MINUS_SRC_ALPHA, nri::BlendOp::ADD},
        .alphaBlend = {nri::BlendFactor::ONE, nri::BlendFactor::ONE_MINUS_SRC_ALPHA, nri::BlendOp::ADD},
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = !wireframe,
    };
    const nri::GraphicsPipelineDesc desc{
        .pipelineLayout = layout_.Get(),
        .vertexInput = &vertexInput,
        .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
        .rasterization = {
            .fillMode = wireframe ? nri::FillMode::WIREFRAME : nri::FillMode::SOLID,
            .cullMode = nri::CullMode::NONE,
        },
        .outputMerger = {.colors = &color, .colorNum = 1},
        .shaders = shaders,
        .shaderNum = 2,
    };

    NriPipeline result;
    CheckNri(gpu_.Core().CreateGraphicsPipeline(gpu_.Device(), desc, result.Out(gpu_.Core())),
        wireframe ? "Create sprite wireframe pipeline" : "Create sprite pipeline");
    return result;
}

void SpriteRenderer::CreatePipeline(nri::Format format) {
    NriPipeline replacement = BuildPipeline(format, false);
    if (pipeline_) {
        gpu_.DeferRelease(std::move(pipeline_));
    }
    pipeline_ = std::move(replacement);
    pipelineFormat_ = format;
}

#ifndef NDEBUG
void SpriteRenderer::CreateWireframePipeline(nri::Format format) {
    NriPipeline replacement = BuildPipeline(format, true);
    if (wireframePipeline_) {
        gpu_.DeferRelease(std::move(wireframePipeline_));
    }
    wireframePipeline_ = std::move(replacement);
    wireframePipelineFormat_ = format;
}
#endif

void SpriteRenderer::Draw(nri::CommandBuffer& commands, WindowSize viewport, nri::Format format,
    std::span<const Sprite> sprites) {
    if (sprites.empty() || viewport.width == 0 || viewport.height == 0) {
        return;
    }
    if (format != pipelineFormat_) {
        CreatePipeline(format);
    }

    const std::uint64_t frameIndex = gpu_.FrameIndex();
    if (frameIndex != lastDrawFrame_) {
        lastDrawFrame_ = frameIndex;
        frameInstanceCursor_ = 0;
    }
    if (sprites.size() > std::numeric_limits<std::uint32_t>::max() - frameInstanceCursor_) {
        throw std::runtime_error("Sprite instance count exceeds 32-bit capacity");
    }
    const std::uint32_t requiredInstances = frameInstanceCursor_ + static_cast<std::uint32_t>(sprites.size());
    EnsureInstanceCapacity(requiredInstances);

    const auto& core = gpu_.Core();
    const std::uint64_t frameBaseBytes = static_cast<std::uint64_t>(gpu_.FrameSlot()) * instanceCapacity_ *
        sizeof(SpriteInstance);
    auto* instances = reinterpret_cast<SpriteInstance*>(instanceMapped_ + frameBaseBytes) + frameInstanceCursor_;

    const auto width = static_cast<float>(viewport.width);
    const auto height = static_cast<float>(viewport.height);
    const float inverseWidth = 1.0f / width;
    const float inverseHeight = 1.0f / height;
    const float aspect = width * inverseHeight;
    const float inverseAspect = height * inverseWidth;

    batches_.clear();
    std::uint32_t writtenInstances = 0;
    std::string_view cachedName;
    const GpuTexture* cachedTexture = nullptr;

    for (const auto& sprite : sprites) {
        const std::string_view resourceName = sprite.ResourceName();
        if (!cachedTexture || cachedName != resourceName) {
            const auto it = textures_.find(resourceName);
            if (it == textures_.end()) {
                throw std::runtime_error("Sprite texture is not loaded: " + std::string(resourceName));
            }
            cachedTexture = it->second.get();
            cachedName = it->first;
        }
        if (cachedTexture->indexCount == 0) {
            continue;
        }

        instances[writtenInstances] = MakeSpriteInstance(sprite.transform, cachedTexture->width, cachedTexture->height,
            inverseWidth, inverseHeight, aspect, inverseAspect);
        const std::uint32_t instanceIdx = frameInstanceCursor_ + writtenInstances;
        if (!batches_.empty() && batches_.back().texture == cachedTexture) {
            ++batches_.back().instanceCount;
        } else {
            batches_.push_back({cachedTexture, instanceIdx, 1});
        }
        ++writtenInstances;
    }
    frameInstanceCursor_ += writtenInstances;
    if (batches_.empty()) {
        return;
    }

    const nri::VertexBufferDesc vertexBuffers[] = {
        {.buffer = meshVertexBuffer_.Get(), .offset = 0, .stride = sizeof(SpriteVertex)},
        {.buffer = instanceBuffer_.Get(), .offset = frameBaseBytes, .stride = sizeof(SpriteInstance)},
    };
    core.CmdSetDescriptorPool(commands, *pool_);
    core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *layout_);
    core.CmdSetPipeline(commands, *pipeline_);
    core.CmdSetVertexBuffers(commands, 0, vertexBuffers, 2);
    core.CmdSetIndexBuffer(commands, *meshIndexBuffer_, 0, nri::IndexType::UINT32);

    for (const DrawBatch& batch : batches_) {
        core.CmdSetDescriptorSet(commands, {.descriptorSet = batch.texture->set});
        core.CmdDrawIndexed(commands, {
            .indexNum = batch.texture->indexCount,
            .instanceNum = batch.instanceCount,
            .baseIndex = batch.texture->baseIndex,
            .baseVertex = static_cast<std::int32_t>(batch.texture->baseVertex),
            .baseInstance = batch.firstInstance,
        });
    }

#ifndef NDEBUG
    if (debugWireframe_) {
        if (format != wireframePipelineFormat_) {
            CreateWireframePipeline(format);
        }
        core.CmdSetPipeline(commands, *wireframePipeline_);
        for (const DrawBatch& batch : batches_) {
            core.CmdDrawIndexed(commands, {
                .indexNum = batch.texture->indexCount,
                .instanceNum = batch.instanceCount,
                .baseIndex = batch.texture->baseIndex,
                .baseVertex = static_cast<std::int32_t>(batch.texture->baseVertex),
                .baseInstance = batch.firstInstance,
            });
        }
    }
#endif
}

} // namespace gck
