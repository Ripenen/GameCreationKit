#pragma once

#include "mid/renderer3d/SceneFrameBuilder3D.hpp"
#include "mid/renderer3d/StaticSceneBvh3D.hpp"

#include <Extensions/NRIRayTracing.h>

namespace gck::detail3d {

class PostProcess3D;
struct GpuMesh;

class RayTracingPass3D final {
public:
    explicit RayTracingPass3D(GpuContext& gpu);
    void ResetHistory() noexcept { samples_ = 0; }
    void InvalidateMeshes() noexcept { pruneMeshes_ = true; }
    bool Record(nri::CommandBuffer&, RenderMode3D, const Camera3D&, const GlobalLight&, std::span<const LocalLight>,
                const AtmosphereSettings&, std::span<const Object3D>, std::span<const StaticSceneItem>,
                const ResourceStore3D&, nri::DescriptorSet&, std::unique_ptr<SkinningPass3D>&,
                nri::DescriptorPool*, bool denoise, PostProcess3D&, RenderStats3D&);

private:
    struct Frame {
        Vec3 eye;
        float nearZ;
        Vec3 forward;
        float farZ;
        Vec3 right;
        std::uint32_t width;
        Vec3 up;
        std::uint32_t height;
        Vec3 toSun;
        float skyPower;
        Vec3 sun;
        std::uint32_t sampleIndex;
        Vec3 zenith;
        std::uint32_t pathMode;
        Vec3 horizon;
        std::uint32_t lightCount;
    };
    struct Surface {
        Vec4 colorAndLit, pbr, extra;
        std::uint32_t albedo, normalMap, orm, firstVertex;
        std::uint32_t firstIndex, generation, skinned;
        float ior;
    };
    static_assert(sizeof(Frame) == 128 && sizeof(Surface) == 80);
    struct Deleter {
        const nri::RayTracingInterface* rt = nullptr;
        void operator()(nri::AccelerationStructure* p) const noexcept { rt->DestroyAccelerationStructure(p); }
    };
    using Structure = std::unique_ptr<nri::AccelerationStructure, Deleter>;
    struct MeshEntry {
        MeshHandle handle;
        Structure blas{nullptr, {}};
    };
    struct AnimatedMesh {
        MeshEntry entry;
        std::vector<Mat4> previousPose;
        std::span<const Mat4> pose;
        MeshHandle handle;
        std::uint32_t instance;
    };
    struct Upload {
        NriBuffer buffer;
        std::uint64_t size = 0;
    };

    Structure Create(const nri::AccelerationStructureDesc&);
    void EnsureScratch(nri::CommandBuffer&, nri::AccelerationStructure&);
    std::uint64_t GetBlas(nri::CommandBuffer&, MeshEntry&, MeshHandle, const GpuMesh&, nri::Buffer* indices,
                          nri::Buffer* vertices, std::uint32_t offset, bool poseChanged = false);
    void BuildScene(nri::CommandBuffer&);
    void EnsureOutput(WindowSize, std::uint8_t msaa, bool path);

    GpuContext& gpu_;
    nri::RayTracingInterface rt_{};
    NriPipelineLayout layout_;
    NriPipeline pipeline_, denoisePipeline_;
    std::uint8_t msaa_ = 0;
    NriBuffer scratch_, history_;
    std::uint64_t scratchBytes_ = 0, historyBytes_ = 0;
    NriDescriptor historyView_;
    std::vector<MeshEntry> meshes_;
    std::vector<AnimatedMesh> animated_;
    bool pruneMeshes_ = false;
    std::array<std::vector<Structure>, GpuContext::FramesInFlight> retired_;
    Structure tlas_{nullptr, {}};
    NriDescriptor sceneView_;
    std::uint32_t capacity_ = 0;
    std::array<Upload, GpuContext::FramesInFlight> uploads_;
    MappedStructuredRingBuffer<Surface> materials_;
    MappedStructuredRingBuffer<GpuLocalLight> lights_;
    std::array<GpuLocalLight, MaxLocalLights> previousLights_{};
    std::vector<nri::TopLevelInstance> instances_;
    std::vector<Surface> surfaces_;
    Frame previous_{};
    std::uint32_t samples_ = 0;
};

} // namespace gck::detail3d
