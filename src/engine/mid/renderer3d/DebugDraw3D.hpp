#pragma once

#ifndef NDEBUG

#include "core/Math3D.hpp"
#include "low/GpuContext.hpp"
#include "low/NriUnique.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace gck::detail3d {

struct DebugLineVertex {
    Vec3 position;
    Vec4 color;
};

// Lightweight Debug-only 3D vector line renderer for bounding_boxes, collision, and skeleton modes.
// Uses persistently mapped per-frame upload buffers with zero steady-state heap allocations.
class DebugDraw3D final {
public:
    DebugDraw3D(GpuContext& gpu, std::uint8_t msaaSamples);
    ~DebugDraw3D();

    DebugDraw3D(const DebugDraw3D&) = delete;
    DebugDraw3D& operator=(const DebugDraw3D&) = delete;

    void SetMsaaSamples(std::uint8_t msaaSamples);
    void BeginFrame() noexcept;

    void AddLine(Vec3 a, Vec3 b, Vec4 color, bool xray = false);
    void AddDualDepthLine(Vec3 a, Vec3 b, Vec4 visibleColor, float occludedAlpha = 0.22f);

    void AddBox(const Mat4& worldTransform, Vec3 minLocal, Vec3 maxLocal, Vec4 color, bool dualDepth = true);
    void AddOrientedBox(Vec3 center, Vec3 halfExtents, Quat rotation, Vec4 color, bool dualDepth = true);
    void AddSphere(Vec3 center, float radius, Vec4 color, int segments = 16, bool dualDepth = true);
    void AddCapsule(Vec3 center, float halfCylinderHeight, float radius, Quat rotation, Vec4 color,
        int segments = 12, bool dualDepth = true);

    void AddJointMarker(Vec3 pos, float size, Vec4 color);
    void AddBone(Vec3 parentPos, Vec3 childPos, Vec4 color);

    [[nodiscard]] bool Empty() const noexcept {
        return depthVertices_.empty() && xrayVertices_.empty();
    }

    // Uploads accumulated lines for frameSlot and records draw commands inside an active HDR render pass.
    void Draw(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& viewProj);

private:
    struct FrameBuffer {
        NriBuffer buffer;
        DebugLineVertex* mapped = nullptr;
        std::uint32_t capacity = 0;
    };

    void CreatePipelines();
    void EnsureBufferCapacity(std::uint32_t frameSlot, std::uint32_t requiredVertices);

    GpuContext& gpu_;
    std::uint8_t msaaSamples_ = 1;
    NriPipelineLayout layout_;
    NriPipeline depthPipeline_;
    NriPipeline xrayPipeline_;
    std::array<FrameBuffer, GpuContext::FramesInFlight> frameBuffers_{};
    std::vector<DebugLineVertex> xrayVertices_;
    std::vector<DebugLineVertex> depthVertices_;
};

} // namespace gck::detail3d

#endif // !NDEBUG
