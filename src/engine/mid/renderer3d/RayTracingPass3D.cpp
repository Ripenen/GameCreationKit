#include "mid/renderer3d/RayTracingPass3D.hpp"
#include "mid/renderer3d/PostProcess3D.hpp"
#include "mid/renderer3d/ResourceStore3D.hpp"
#include "mid/renderer3d/ScenePassExecutor3D.hpp"
#include "mid/Animation.hpp"
#include "mid/renderer3d/SkinningPass3D.hpp"

#include <DenoisePS.hpp>
#include <FullscreenVS.hpp>
#include <RayTracingPS.hpp>

#include <cmath>
#include <cstring>

namespace gck::detail3d {
namespace {
using Stage = nri::StageBits;
using Access = nri::AccessBits;
constexpr auto pixel = Stage::FRAGMENT_SHADER;
constexpr auto build = Stage::ACCELERATION_STRUCTURE;
constexpr nri::AccessStage asWrite{Access::ACCELERATION_STRUCTURE_WRITE, build};
constexpr nri::AccessStage asRead{Access::ACCELERATION_STRUCTURE_READ, Stage::ALL};
constexpr nri::AccessStage scratch{Access::SCRATCH_BUFFER, Stage::ALL};

Vec3 Linear(Color3f c) {
    return SrgbToLinearVec3({c.r, c.g, c.b});
}
} // namespace

RayTracingPass3D::RayTracingPass3D(GpuContext& gpu) : gpu_(gpu) {
    auto& device = gpu.Device();
    CheckNri(nri::nriGetInterface(device, NRI_INTERFACE(nri::RayTracingInterface), &rt_), "Get DXR interface");
    using Type = nri::DescriptorType;
    const nri::RootConstantDesc constants{0, sizeof(Frame), pixel};
    const nri::RootDescriptorDesc roots[] = {
        {0, Type::ACCELERATION_STRUCTURE, pixel},    {1, Type::STRUCTURED_BUFFER, pixel},
        {2, Type::STRUCTURED_BUFFER, pixel},         {3, Type::STRUCTURED_BUFFER, pixel},
        {1, Type::STORAGE_STRUCTURED_BUFFER, pixel}, {4, Type::STRUCTURED_BUFFER, pixel},
        {5, Type::STRUCTURED_BUFFER, pixel},
    };
    nri::RootSamplerDesc sampler{};
    sampler.shaderStages = pixel;
    sampler.desc.filters = {nri::Filter::LINEAR, nri::Filter::LINEAR, nri::Filter::LINEAR};
    sampler.desc.addressModes = {nri::AddressMode::REPEAT, nri::AddressMode::REPEAT, nri::AddressMode::REPEAT};
    sampler.desc.mipMax = 32;
    const nri::DescriptorSetDesc textures{2, &MaterialTextureRange, 1};
    CheckNri(gpu.Core().CreatePipelineLayout(device,
                                             {
                                                 .rootConstants = &constants,
                                                 .rootConstantNum = 1,
                                                 .rootDescriptors = roots,
                                                 .rootDescriptorNum = std::size(roots),
                                                 .rootSamplers = &sampler,
                                                 .rootSamplerNum = 1,
                                                 .descriptorSets = &textures,
                                                 .descriptorSetNum = 1,
                                                 .shaderStages = Stage::VERTEX_SHADER | pixel,
                                             },
                                             layout_.Out(gpu.Core())),
             "Create DXR layout");
}

RayTracingPass3D::Structure RayTracingPass3D::Create(const nri::AccelerationStructureDesc& desc) {
    nri::AccelerationStructure* result = nullptr;
    CheckNri(rt_.CreateCommittedAccelerationStructure(gpu_.Device(), nri::MemoryLocation::DEVICE, 0, desc, result),
             "Create acceleration structure");
    return Structure(result, Deleter{&rt_});
}

void RayTracingPass3D::EnsureScratch(nri::CommandBuffer& commands, nri::AccelerationStructure& structure) {
    const auto bytes = rt_.GetAccelerationStructureBuildScratchBufferSize(structure);
    if (scratch_ && bytes <= scratchBytes_) {
        const nri::BufferBarrierDesc barrier{scratch_.Get(), scratch, scratch};
        gpu_.Core().CmdBarrier(commands, {.buffers = &barrier, .bufferNum = 1});
        return;
    }
    const auto& core = gpu_.Core();
    NriBuffer buffer;
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0,
                                        {.size = bytes, .usage = nri::BufferUsageBits::SCRATCH}, buffer.Out(core)),
             "Create DXR scratch");
    if (scratch_) gpu_.DeferRelease(std::move(scratch_));
    scratch_ = std::move(buffer);
    scratchBytes_ = bytes;
}

std::uint64_t RayTracingPass3D::GetBlas(nri::CommandBuffer& commands, MeshEntry& entry, MeshHandle handle,
                                        const GpuMesh& mesh, nri::Buffer* indices, nri::Buffer* vertices,
                                        std::uint32_t offset, bool poseChanged) {
    if (entry.handle == handle && !poseChanged) return rt_.GetAccelerationStructureHandle(*entry.blas);
    const nri::BottomLevelGeometryDesc geo{
        .flags = nri::BottomLevelGeometryBits::OPAQUE_GEOMETRY |
                 nri::BottomLevelGeometryBits::NO_DUPLICATE_ANY_HIT_INVOCATION,
        .type = nri::BottomLevelGeometryType::TRIANGLES,
        .triangles = {vertices, offset * sizeof(Vertex3D), mesh.vertexCount, sizeof(Vertex3D),
                      nri::Format::RGB32_SFLOAT, indices, mesh.baseIndex * sizeof(std::uint32_t),
                      mesh.indexCount, nri::IndexType::UINT32},
    };
    if (entry.handle != handle) {
        auto blas = Create({.geometries = &geo,
                            .geometryOrInstanceNum = 1,
                            .flags = poseChanged ? nri::AccelerationStructureBits::PREFER_FAST_BUILD
                                                 : nri::AccelerationStructureBits::PREFER_FAST_TRACE,
                            .type = nri::AccelerationStructureType::BOTTOM_LEVEL});
        if (entry.blas) retired_[gpu_.FrameSlot()].push_back(std::move(entry.blas));
        entry = {handle, std::move(blas)};
    } else {
        const nri::BufferBarrierDesc before{rt_.GetAccelerationStructureBuffer(*entry.blas), asRead, asWrite};
        gpu_.Core().CmdBarrier(commands, {.buffers = &before, .bufferNum = 1});
    }
    EnsureScratch(commands, *entry.blas);
    const nri::BuildBottomLevelAccelerationStructureDesc desc{
        .dst = entry.blas.get(), .geometries = &geo, .geometryNum = 1, .scratchBuffer = scratch_.Get()};
    rt_.CmdBuildBottomLevelAccelerationStructures(commands, &desc, 1);
    return rt_.GetAccelerationStructureHandle(*entry.blas);
}

void RayTracingPass3D::BuildScene(nri::CommandBuffer& commands) {
    const auto& core = gpu_.Core();
    const auto count = static_cast<std::uint32_t>(instances_.size());
    const auto slot = gpu_.FrameSlot();
    if (capacity_ < count) {
        const auto capacity = std::max(count, std::max(16u, capacity_ * 2));
        auto tlas = Create({.geometryOrInstanceNum = capacity,
                            .flags = nri::AccelerationStructureBits::PREFER_FAST_BUILD,
                            .type = nri::AccelerationStructureType::TOP_LEVEL});
        NriDescriptor view;
        CheckNri(rt_.CreateAccelerationStructureDescriptor(*tlas, view.Out(core)), "Create TLAS SRV");
        if (tlas_) {
            retired_[slot].push_back(std::move(tlas_));
            gpu_.DeferRelease(std::move(sceneView_));
        }
        tlas_ = std::move(tlas);
        sceneView_ = std::move(view);
        capacity_ = capacity;
    } else {
        const nri::BufferBarrierDesc before{rt_.GetAccelerationStructureBuffer(*tlas_), asRead, asWrite};
        core.CmdBarrier(commands, {.buffers = &before, .bufferNum = 1});
    }
    auto& upload = uploads_[slot];
    const auto bytes = count * sizeof(nri::TopLevelInstance);
    if (upload.size < bytes) {
        const auto size = capacity_ * sizeof(nri::TopLevelInstance);
        CheckNri(core.CreateCommittedBuffer(
                     gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0,
                     {.size = size, .usage = nri::BufferUsageBits::ACCELERATION_STRUCTURE_BUILD_INPUT},
                     upload.buffer.Out(core)),
                 "Create TLAS instances");
        upload.size = size;
    }
    void* dst = core.MapBuffer(*upload.buffer, 0, bytes);
    if (!dst) throw std::runtime_error("Map TLAS instances");
    std::memcpy(dst, instances_.data(), bytes);
    core.UnmapBuffer(*upload.buffer);
    EnsureScratch(commands, *tlas_);
    const nri::GlobalBarrierDesc ready{asWrite, asRead};
    core.CmdBarrier(commands, {.globals = &ready, .globalNum = 1});
    const nri::BuildTopLevelAccelerationStructureDesc desc{.dst = tlas_.get(),
                                                           .instanceNum = count,
                                                           .instanceBuffer = upload.buffer.Get(),
                                                           .scratchBuffer = scratch_.Get()};
    rt_.CmdBuildTopLevelAccelerationStructures(commands, &desc, 1);
    const nri::BufferBarrierDesc after{rt_.GetAccelerationStructureBuffer(*tlas_), asWrite, asRead};
    core.CmdBarrier(commands, {.buffers = &after, .bufferNum = 1});
}

void RayTracingPass3D::EnsureOutput(WindowSize size, std::uint8_t msaa, bool path) {
    const auto& core = gpu_.Core();
    auto createPipeline = [&](NriPipeline& target, nri::ShaderDesc ps, bool writeDepth) {
        const nri::ShaderDesc shaders[] = {{Stage::VERTEX_SHADER, FullscreenVS, sizeof(FullscreenVS)}, ps};
        const nri::MultisampleDesc samples{.sampleMask = nri::ALL, .sampleNum = msaa};
        const nri::ColorAttachmentDesc color{.format = HdrFormat, .colorWriteMask = nri::ColorWriteBits::RGBA};
        NriPipeline pipeline;
        CheckNri(core.CreateGraphicsPipeline(
                     gpu_.Device(),
                     {
                         .pipelineLayout = layout_.Get(),
                         .inputAssembly = {.topology = nri::Topology::TRIANGLE_LIST},
                         .rasterization = {.fillMode = nri::FillMode::SOLID, .cullMode = nri::CullMode::NONE},
                         .multisample = msaa > 1 ? &samples : nullptr,
                         .outputMerger = {.colors = &color,
                                          .colorNum = 1,
                                          .depth = {.compareOp = nri::CompareOp::ALWAYS, .write = writeDepth},
                                          .depthStencilFormat = GpuContext::DepthFormat},
                         .shaders = shaders,
                         .shaderNum = 2,
                     },
                     pipeline.Out(core)),
                 "Create inline ray tracing pipeline");
        if (target) gpu_.DeferRelease(std::move(target));
        target = std::move(pipeline);
    };
    if (msaa_ != msaa) {
        createPipeline(pipeline_, {pixel, RayTracingPS, sizeof(RayTracingPS)}, true);
        if (denoisePipeline_) gpu_.DeferRelease(std::move(denoisePipeline_));
        msaa_ = msaa;
    }
    if (path && !denoisePipeline_)
        createPipeline(denoisePipeline_, {pixel, DenoisePS, sizeof(DenoisePS)}, false);
    constexpr std::uint32_t stride = 24; // HistoryPixel in RayTracing.hlsl
    const auto bytes = path ? std::uint64_t(size.width) * size.height * stride : stride;
    if (historyBytes_ < bytes) {
        NriBuffer buffer;
        NriDescriptor view;
        CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::DEVICE, 0,
                                            {bytes, stride, nri::BufferUsageBits::SHADER_RESOURCE_STORAGE},
                                            buffer.Out(core)),
                 "Create PT history");
        CheckNri(core.CreateBufferView({buffer.Get(), nri::BufferView::STORAGE_STRUCTURED_BUFFER, 0, bytes,
                                        nri::Format::UNKNOWN, stride},
                                       view.Out(core)),
                 "Create PT history UAV");
        if (history_) {
            gpu_.DeferRelease(std::move(historyView_));
            gpu_.DeferRelease(std::move(history_));
        }
        history_ = std::move(buffer);
        historyView_ = std::move(view);
        historyBytes_ = bytes;
        ResetHistory();
    }
}

bool RayTracingPass3D::Record(nri::CommandBuffer& commands, RenderMode3D mode, const Camera3D& camera,
                              const GlobalLight& light, std::span<const LocalLight> localLights,
                              const AtmosphereSettings& sky, std::span<const Object3D> objects,
                              std::span<const StaticSceneItem> fixed, const ResourceStore3D& resources,
                              nri::DescriptorSet& textures, std::unique_ptr<SkinningPass3D>& skinning,
                              nri::DescriptorPool* pool, bool denoise, PostProcess3D& post, RenderStats3D& stats) {
    const auto& core = gpu_.Core();
    const auto slot = gpu_.FrameSlot();
    retired_[slot].clear();
    if (pruneMeshes_) {
        for (auto& entry : meshes_) {
            if (entry.blas && !resources.FindMesh(entry.handle)) {
                retired_[slot].push_back(std::move(entry.blas));
                entry.handle = {};
            }
        }
        pruneMeshes_ = false;
    }
    const auto total = fixed.size() + objects.size();
    if (localLights.size() > MaxLocalLights) return false;
    const auto& limits = core.GetDeviceDesc(gpu_.Device()).accelerationStructure;
    if (!total || total > 0xffffff || total > limits.instanceMaxNum) return false;

    bool rebuild = !tlas_ || instances_.size() != total;
    bool changed = rebuild;
    lights_.EnsureCapacity(gpu_, std::max(1u, static_cast<unsigned>(localLights.size())));
    auto* mapped = lights_.FramePtr(slot);
    for (const auto& source : localLights) {
        if (source.intensity <= 0 || source.range <= 0) continue;
        const auto color = Linear(source.color);
        const auto dir = Normalize(source.direction, {0, -1, 0});
        const GpuLocalLight value{{source.position.x, source.position.y, source.position.z, source.range},
                                  {color.x, color.y, color.z, source.intensity},
                                  {dir.x, dir.y, dir.z, source.type == LightType::Spot ? 1.f : 0.f},
                                  {std::cos(std::min(source.innerConeRadians, source.outerConeRadians)),
                                   std::cos(std::max(source.innerConeRadians, source.outerConeRadians)),
                                   source.castShadows ? 1.f : 0.f, 0}};
        const auto i = stats.localLightCount++;
        if (std::memcmp(&previousLights_[i], &value, sizeof(value))) {
            previousLights_[i] = value;
            changed = true;
        }
        mapped[i] = value;
    }
    instances_.resize(total);
    surfaces_.resize(total);
    std::uint32_t count = 0, triangles = 0, animatedCount = 0;
    auto add = [&](const Object3D& obj, const Mat4& world) {
        const auto handle = obj.Mesh();
        const auto* mesh = resources.FindMesh(handle);
        const auto scale = obj.transform.scale;
        if (!mesh || !mesh->indexCount || mesh->indexCount / 3 > limits.primitiveMaxNum ||
            !(std::abs(scale.x * scale.y * scale.z) > 1e-12f))
            return false;
        const auto data = PackObjectData(resources, obj, world, {}, obj.material.get(), nullptr);
        const auto* skin = mesh->hasSkinning ? obj.GetExtension<SkinnedPose>() : nullptr;
        const bool deform = skin && skin->skinMatrices && skin->jointCount;
        const bool translucent = data.materialExtra.w < .995f;
        const auto* illum = translucent ? ResolveIllumination(obj, obj.material.get()) : nullptr;
        const float ior = illum && std::isfinite(illum->indexOfRefraction)
            ? std::clamp(illum->indexOfRefraction, 1.f, 3.f) : 1.f;
        auto firstVertex = mesh->baseVertex;
        if (deform) {
            if (!skinning) skinning = std::make_unique<SkinningPass3D>(gpu_, pool);
            firstVertex = skinning->QueueSkinning(*mesh, skin->skinMatrices, skin->jointCount);
            if (animatedCount == animated_.size()) animated_.emplace_back();
            auto& animated = animated_[animatedCount++];
            animated.pose = {skin->skinMatrices, skin->jointCount};
            animated.handle = handle;
            animated.instance = count;
        }
        const Surface surface{data.baseColorAndLit,
                              data.pbrParams,
                              data.materialExtra,
                              data.textureIndices[0],
                              data.textureIndices[1],
                              data.textureIndices[2],
                              firstVertex,
                              mesh->baseIndex,
                              handle.generation,
                              deform ? 1u : 0u,
                              ior};
        nri::TopLevelInstance instance{};
        for (int i = 0; i < 4; ++i) {
            instance.transform[0][i] = world.cols[i].x;
            instance.transform[1][i] = world.cols[i].y;
            instance.transform[2][i] = world.cols[i].z;
        }
        instance.mask = 255;
        instance.instanceId = count;
        if (translucent) instance.flags = nri::TopLevelInstanceBits::FORCE_NON_OPAQUE;
        if (deform) {
            // Fill the handle after the shared compute skinning pass.
            instance.accelerationStructureHandle = instances_[count].accelerationStructureHandle;
        } else {
            if (handle.index >= meshes_.size()) meshes_.resize(size_t(handle.index) + 1);
            instance.accelerationStructureHandle = GetBlas(commands, meshes_[handle.index], handle, *mesh,
                resources.IndexBuffer(), resources.VertexBuffer(), firstVertex);
        }
        if (std::memcmp(&instances_[count], &instance, sizeof(instance))) {
            instances_[count] = instance;
            rebuild = true;
        }
        if (std::memcmp(&surfaces_[count], &surface, sizeof(surface))) {
            surfaces_[count] = surface;
            changed = true;
        }
        triangles += mesh->indexCount / 3;
        ++count;
        return true;
    };
    for (const auto& item : fixed)
        if (!add(item.object, item.world)) {
            instances_.clear();
            return false;
        }
    for (const auto& obj : objects)
        if (!add(obj, obj.transform.WorldMatrix())) {
            instances_.clear();
            return false;
        }
    while (animated_.size() > animatedCount) {
        auto& blas = animated_.back().entry.blas;
        if (blas) retired_[slot].push_back(std::move(blas));
        animated_.pop_back();
    }
    if (animatedCount) {
        skinning->UploadAndDispatch(commands, slot, resources, true);
        stats.skinnedDispatches = skinning->DispatchedMeshCount();
        stats.skinnedVertices = skinning->DispatchedVertexCount();
        for (auto& a : animated_) {
            const bool dirty = a.handle != a.entry.handle || a.pose.size() != a.previousPose.size() ||
                std::memcmp(a.pose.data(), a.previousPose.data(), a.pose.size_bytes());
            if (dirty) a.previousPose.assign(a.pose.begin(), a.pose.end());
            auto& address = instances_[a.instance].accelerationStructureHandle;
            const auto blas = GetBlas(commands, a.entry, a.handle, *resources.FindMesh(a.handle),
                resources.IndexBuffer(), skinning->OutputVertexBuffer(slot), surfaces_[a.instance].firstVertex, dirty);
            if (dirty || address != blas) rebuild = true;
            address = blas;
        }
    }
    if (rebuild) BuildScene(commands);
    materials_.EnsureCapacity(gpu_, count);
    std::memcpy(materials_.FramePtr(slot), surfaces_.data(), count * sizeof(Surface));
    const auto size = post.OffscreenSize();
    const bool path = mode == RenderMode3D::PathTracing;
    EnsureOutput(size, post.MsaaSampleCount(), path);
    const float fov = std::tan(camera.fovYRadians * .5f);
    Frame frame{camera.position,
                camera.nearPlane,
                camera.Forward(),
                camera.farPlane,
                camera.Right() * (fov * size.width / size.height),
                size.width,
                camera.Up() * fov,
                size.height,
                Normalize(-light.direction, {0, 1, 0}),
                light.iblIntensity,
                Linear(light.color) * light.intensity,
                0,
                Linear(sky.skyZenithColor),
                path ? 1u : 0u,
                Linear(sky.skyHorizonColor),
                stats.localLightCount};
    if (!path || rebuild || changed || std::memcmp(&previous_, &frame, sizeof(frame))) ResetHistory();
    previous_ = frame;
    frame.sampleIndex = samples_;
    constexpr nri::AccessStage storage{Access::SHADER_RESOURCE_STORAGE, pixel};
    const nri::BufferBarrierDesc barrier{history_.Get(), storage, storage};
    if (path) core.CmdBarrier(commands, {.buffers = &barrier, .bufferNum = 1});

    post.TransitionDepthForPrepass(commands);
    post.TransitionForHdrPass(commands);
    nri::AttachmentDesc color{};
    color.descriptor = post.HdrMsaaRtv();
    color.loadOp = nri::LoadOp::LOAD;
    color.storeOp = nri::StoreOp::STORE;
    nri::RenderingDesc pass{};
    pass.colors = &color;
    pass.colorNum = 1;
    pass.depth.descriptor = post.HdrDepthMsaaDsv();
    pass.depth.loadOp = nri::LoadOp::LOAD;
    pass.depth.storeOp = nri::StoreOp::STORE;
    core.CmdBeginRendering(commands, pass);
    SetFullViewportAndScissor(core, commands, size);
    core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *layout_);
    core.CmdSetPipeline(commands, *pipeline_);
    core.CmdSetDescriptorSet(commands, {.setIndex = 0, .descriptorSet = &textures});
    core.CmdSetRootConstants(commands, {0, &frame, sizeof(frame)});
    nri::Descriptor* views[]{sceneView_.Get(),      resources.VertexBufferSrv(), resources.IndexBufferSrv(),
                             materials_.View(slot), historyView_.Get(),          lights_.View(slot),
                             animatedCount ? skinning->OutputVertexSrv(slot) : resources.VertexBufferSrv()};
    for (std::uint32_t i = 0; i < std::size(views); ++i)
        core.CmdSetRootDescriptor(commands, {i, views[i]});
    core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
    core.CmdEndRendering(commands);
    if (path && denoise) {
        core.CmdBarrier(commands, {.buffers = &barrier, .bufferNum = 1});
        core.CmdBeginRendering(commands, pass);
        core.CmdSetPipeline(commands, *denoisePipeline_);
        core.CmdDraw(commands, {.vertexNum = 3, .instanceNum = 1});
        core.CmdEndRendering(commands);
    }
    if (samples_ < 0xffffff) ++samples_;
    stats.totalObjects = count;
    stats.visibleObjects = count; // All instances participate, including off-camera reflectors.
    stats.renderedTriangles = triangles;
    stats.accumulatedSamples = samples_;
    return true;
}

} // namespace gck::detail3d
