#ifndef NDEBUG

#include "mid/renderer3d/DebugDraw3D.hpp"

#include "mid/renderer3d/SceneGpuTypes.hpp"

#include <DebugLinePS.hpp>
#include <DebugLineVS.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <stdexcept>

namespace gck::detail3d {
namespace {

struct alignas(16) DebugLineRootConstants {
    Mat4 viewProj;
    float depthBias = 0.0f;
    float pad[3]{};
};
static_assert(sizeof(DebugLineRootConstants) == 80);

inline constexpr std::array<nri::VertexAttributeDesc, 2> DebugLineAttributes{{
    {.d3d = {"POSITION", 0}, .vk = {0}, .offset = static_cast<std::uint32_t>(offsetof(DebugLineVertex, position)),
        .format = nri::Format::RGB32_SFLOAT, .streamIndex = 0},
    {.d3d = {"COLOR", 0}, .vk = {1}, .offset = static_cast<std::uint32_t>(offsetof(DebugLineVertex, color)),
        .format = nri::Format::RGBA32_SFLOAT, .streamIndex = 0},
}};

inline constexpr nri::VertexStreamDesc DebugLineStream{
    .bindingSlot = 0,
    .stepRate = nri::VertexStreamStepRate::PER_VERTEX,
    .stride = sizeof(DebugLineVertex),
};

inline constexpr nri::VertexInputDesc DebugLineInput{
    .attributes = DebugLineAttributes.data(),
    .attributeNum = static_cast<std::uint8_t>(DebugLineAttributes.size()),
    .streams = &DebugLineStream,
    .streamNum = 1,
};

Vec3 TransformPoint(const Mat4& m, Vec3 p) noexcept {
    const Vec4 r = m * Vec4{p.x, p.y, p.z, 1.0f};
    return {r.x, r.y, r.z};
}

} // namespace

DebugDraw3D::DebugDraw3D(GpuContext& gpu, std::uint8_t msaaSamples)
    : gpu_(gpu), msaaSamples_(msaaSamples) {
    const auto& core = gpu_.Core();
    const nri::RootConstantDesc rootConst{0, sizeof(DebugLineRootConstants), nri::StageBits::VERTEX_SHADER};
    const nri::PipelineLayoutDesc layoutDesc{
        .rootRegisterSpace = 0,
        .rootConstants = &rootConst,
        .rootConstantNum = 1,
        .shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER,
    };
    CheckNri(core.CreatePipelineLayout(gpu_.Device(), layoutDesc, layout_.Out(core)),
        "Create DebugDraw3D pipeline layout");
    CreatePipelines();
    xrayVertices_.reserve(4096);
    depthVertices_.reserve(4096);
}

DebugDraw3D::~DebugDraw3D() {
    const auto& core = gpu_.Core();
    for (FrameBuffer& fb : frameBuffers_) {
        if (fb.buffer && fb.mapped) {
            core.UnmapBuffer(*fb.buffer);
            fb.mapped = nullptr;
        }
    }
}

void DebugDraw3D::CreatePipelines() {
    const auto& core = gpu_.Core();
    const nri::ShaderDesc shaders[] = {
        {nri::StageBits::VERTEX_SHADER, DebugLineVS, sizeof(DebugLineVS)},
        {nri::StageBits::FRAGMENT_SHADER, DebugLinePS, sizeof(DebugLinePS)},
    };
    const nri::ColorAttachmentDesc hdrColor{
        .format = HdrFormat,
        .colorBlend = {.srcFactor = nri::BlendFactor::SRC_ALPHA, .dstFactor = nri::BlendFactor::ONE_MINUS_SRC_ALPHA,
            .op = nri::BlendOp::ADD},
        .alphaBlend = {.srcFactor = nri::BlendFactor::ONE, .dstFactor = nri::BlendFactor::ONE_MINUS_SRC_ALPHA,
            .op = nri::BlendOp::ADD},
        .colorWriteMask = nri::ColorWriteBits::RGBA,
        .blendEnabled = true,
    };
    const nri::MultisampleDesc multisample{
        .sampleMask = ~0u,
        .sampleNum = msaaSamples_,
    };

    const auto build = [&](nri::CompareOp depthOp, NriPipeline& out, const char* label) {
        const nri::GraphicsPipelineDesc desc{
            .pipelineLayout = layout_.Get(),
            .vertexInput = &DebugLineInput,
            .inputAssembly = {.topology = nri::Topology::LINE_LIST},
            .rasterization = {
                .fillMode = nri::FillMode::SOLID,
                .cullMode = nri::CullMode::NONE,
                .frontCounterClockwise = true,
            },
            .multisample = &multisample,
            .outputMerger = {
                .colors = &hdrColor,
                .colorNum = 1,
                .depth = {.compareOp = depthOp, .write = false},
                .depthStencilFormat = GpuContext::DepthFormat,
            },
            .shaders = shaders,
            .shaderNum = 2,
        };
        CheckNri(core.CreateGraphicsPipeline(gpu_.Device(), desc, out.Out(core)), label);
    };

    build(nri::CompareOp::LESS_EQUAL, depthPipeline_, "Create DebugDraw3D depth-tested pipeline");
    build(nri::CompareOp::ALWAYS, xrayPipeline_, "Create DebugDraw3D xray pipeline");
}

void DebugDraw3D::SetMsaaSamples(std::uint8_t msaaSamples) {
    if (msaaSamples == msaaSamples_) {
        return;
    }
    msaaSamples_ = msaaSamples;
    if (depthPipeline_) gpu_.DeferRelease(std::move(depthPipeline_));
    if (xrayPipeline_) gpu_.DeferRelease(std::move(xrayPipeline_));
    CreatePipelines();
}

void DebugDraw3D::BeginFrame() noexcept {
    xrayVertices_.clear();
    depthVertices_.clear();
}

void DebugDraw3D::AddLine(Vec3 a, Vec3 b, Vec4 color, bool xray) {
    auto& dst = xray ? xrayVertices_ : depthVertices_;
    dst.push_back({a, color});
    dst.push_back({b, color});
}

void DebugDraw3D::AddDualDepthLine(Vec3 a, Vec3 b, Vec4 visibleColor, float occludedAlpha) {
    const Vec4 occluded{visibleColor.x, visibleColor.y, visibleColor.z, visibleColor.w * occludedAlpha};
    xrayVertices_.push_back({a, occluded});
    xrayVertices_.push_back({b, occluded});
    depthVertices_.push_back({a, visibleColor});
    depthVertices_.push_back({b, visibleColor});
}

void DebugDraw3D::AddBox(const Mat4& worldTransform, Vec3 minLocal, Vec3 maxLocal, Vec4 color, bool dualDepth) {
    const std::array<Vec3, 8> corners{{
        TransformPoint(worldTransform, {minLocal.x, minLocal.y, minLocal.z}),
        TransformPoint(worldTransform, {maxLocal.x, minLocal.y, minLocal.z}),
        TransformPoint(worldTransform, {maxLocal.x, maxLocal.y, minLocal.z}),
        TransformPoint(worldTransform, {minLocal.x, maxLocal.y, minLocal.z}),
        TransformPoint(worldTransform, {minLocal.x, minLocal.y, maxLocal.z}),
        TransformPoint(worldTransform, {maxLocal.x, minLocal.y, maxLocal.z}),
        TransformPoint(worldTransform, {maxLocal.x, maxLocal.y, maxLocal.z}),
        TransformPoint(worldTransform, {minLocal.x, maxLocal.y, maxLocal.z}),
    }};
    static constexpr std::uint8_t kEdges[12][2] = {
        {0, 1}, {1, 2}, {2, 3}, {3, 0},
        {4, 5}, {5, 6}, {6, 7}, {7, 4},
        {0, 4}, {1, 5}, {2, 6}, {3, 7},
    };
    for (const auto& edge : kEdges) {
        if (dualDepth) {
            AddDualDepthLine(corners[edge[0]], corners[edge[1]], color);
        } else {
            AddLine(corners[edge[0]], corners[edge[1]], color, true);
        }
    }
}

void DebugDraw3D::AddOrientedBox(Vec3 center, Vec3 halfExtents, Quat rotation, Vec4 color, bool dualDepth) {
    const Mat4 rot = Mat4RotationQuat(QuatNormalize(rotation));
    Mat4 world = rot;
    world.cols[3] = {center.x, center.y, center.z, 1.0f};
    const Vec3 neg{-halfExtents.x, -halfExtents.y, -halfExtents.z};
    AddBox(world, neg, halfExtents, color, dualDepth);
}

void DebugDraw3D::AddSphere(Vec3 center, float radius, Vec4 color, int segments, bool dualDepth) {
    if (radius <= 1e-5f || segments < 4) {
        return;
    }
    const auto emit = [&](Vec3 p0, Vec3 p1) {
        if (dualDepth) AddDualDepthLine(p0, p1, color);
        else AddLine(p0, p1, color, true);
    };
    const float step = (2.0f * std::numbers::pi_v<float>) / static_cast<float>(segments);
    float c0 = radius;
    float s0 = 0.0f;
    for (int i = 1; i <= segments; ++i) {
        const float a1 = (i == segments) ? 0.0f : static_cast<float>(i) * step;
        const float c1 = std::cos(a1) * radius;
        const float s1 = std::sin(a1) * radius;

        emit({center.x + c0, center.y + s0, center.z}, {center.x + c1, center.y + s1, center.z});
        emit({center.x + c0, center.y, center.z + s0}, {center.x + c1, center.y, center.z + s1});
        emit({center.x, center.y + c0, center.z + s0}, {center.x, center.y + c1, center.z + s1});
        c0 = c1;
        s0 = s1;
    }
}

void DebugDraw3D::AddCapsule(Vec3 center, float halfCylinderHeight, float radius, Quat rotation, Vec4 color,
    int segments, bool dualDepth) {
    if (radius <= 1e-5f || segments < 4) {
        return;
    }
    const Quat q = QuatNormalize(rotation);
    const Vec3 axisX = QuatRotate(q, {1.0f, 0.0f, 0.0f});
    const Vec3 axisY = QuatRotate(q, {0.0f, 1.0f, 0.0f});
    const Vec3 axisZ = QuatRotate(q, {0.0f, 0.0f, 1.0f});
    const Vec3 topCenter = center + axisY * halfCylinderHeight;
    const Vec3 botCenter = center - axisY * halfCylinderHeight;

    const auto emit = [&](Vec3 p0, Vec3 p1) {
        if (dualDepth) AddDualDepthLine(p0, p1, color);
        else AddLine(p0, p1, color, true);
    };

    const float fullStep = (2.0f * std::numbers::pi_v<float>) / static_cast<float>(segments);
    Vec3 r0 = axisX * radius;
    for (int i = 1; i <= segments; ++i) {
        const float a1 = (i == segments) ? 0.0f : static_cast<float>(i) * fullStep;
        const Vec3 r1 = (axisX * std::cos(a1) + axisZ * std::sin(a1)) * radius;
        emit(topCenter + r0, topCenter + r1);
        emit(botCenter + r0, botCenter + r1);
        r0 = r1;
    }

    // 4 vertical cylinder meridian rails.
    for (const Vec3& dir : {axisX, axisX * -1.0f, axisZ, axisZ * -1.0f}) {
        emit(topCenter + dir * radius, botCenter + dir * radius);
    }

    // Hemisphere arcs in XY and ZY planes.
    const int halfSegs = std::max(segments / 2, 4);
    const float halfStep = std::numbers::pi_v<float> / static_cast<float>(halfSegs);
    float c0 = radius;
    float s0 = 0.0f;
    for (int i = 1; i <= halfSegs; ++i) {
        const float a1 = static_cast<float>(i) * halfStep;
        const float c1 = std::cos(a1) * radius;
        const float s1 = std::sin(a1) * radius;

        emit(topCenter + axisX * c0 + axisY * s0, topCenter + axisX * c1 + axisY * s1);
        emit(topCenter + axisZ * c0 + axisY * s0, topCenter + axisZ * c1 + axisY * s1);
        emit(botCenter + axisX * c0 - axisY * s0, botCenter + axisX * c1 - axisY * s1);
        emit(botCenter + axisZ * c0 - axisY * s0, botCenter + axisZ * c1 - axisY * s1);
        c0 = c1;
        s0 = s1;
    }
}

void DebugDraw3D::AddJointMarker(Vec3 pos, float size, Vec4 color) {
    const float s = std::max(size, 0.01f);
    AddLine({pos.x - s, pos.y, pos.z}, {pos.x + s, pos.y, pos.z}, color, true);
    AddLine({pos.x, pos.y - s, pos.z}, {pos.x, pos.y + s, pos.z}, color, true);
    AddLine({pos.x, pos.y, pos.z - s}, {pos.x, pos.y, pos.z + s}, color, true);
}

void DebugDraw3D::AddBone(Vec3 parentPos, Vec3 childPos, Vec4 color) {
    const Vec3 delta = childPos - parentPos;
    const float len = Length(delta);
    AddLine(parentPos, childPos, color, true);
    if (len < 1e-4f) {
        return;
    }
    const Vec3 dir = delta * (1.0f / len);
    const Vec3 refUp = (std::abs(dir.y) < 0.95f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 right = Normalize(Cross(refUp, dir), {1.0f, 0.0f, 0.0f});
    const Vec3 up = Cross(dir, right);

    const float collarOffset = len * 0.18f;
    const float radius = std::clamp(len * 0.075f, 0.008f, 0.045f);
    const Vec3 collar = parentPos + dir * collarOffset;
    const std::array<Vec3, 4> ring{{
        collar + right * radius,
        collar + up * radius,
        collar - right * radius,
        collar - up * radius,
    }};
    for (std::size_t i = 0; i < 4; ++i) {
        const Vec3& cur = ring[i];
        const Vec3& next = ring[(i + 1) & 3u];
        AddLine(parentPos, cur, color, true);
        AddLine(cur, childPos, color, true);
        AddLine(cur, next, color, true);
    }
}

void DebugDraw3D::EnsureBufferCapacity(std::uint32_t frameSlot, std::uint32_t requiredVertices) {
    FrameBuffer& fb = frameBuffers_[frameSlot];
    if (requiredVertices <= fb.capacity && fb.buffer) {
        return;
    }

    const auto& core = gpu_.Core();
    std::uint32_t nextCap = fb.capacity ? fb.capacity : 4096u;
    while (nextCap < requiredVertices) {
        nextCap *= 2u;
    }

    NriBuffer newBuf;
    const std::uint64_t bytes = static_cast<std::uint64_t>(nextCap) * sizeof(DebugLineVertex);
    CheckNri(core.CreateCommittedBuffer(gpu_.Device(), nri::MemoryLocation::HOST_UPLOAD, 0.0f,
        {
            .size = bytes,
            .usage = nri::BufferUsageBits::VERTEX,
        }, newBuf.Out(core)), "Create DebugDraw3D vertex buffer");

    auto* mapped = static_cast<DebugLineVertex*>(core.MapBuffer(*newBuf, 0, bytes));
    if (!mapped) {
        throw std::runtime_error("Could not map DebugDraw3D vertex buffer");
    }

    if (fb.buffer) {
        if (fb.mapped) {
            core.UnmapBuffer(*fb.buffer);
            fb.mapped = nullptr;
        }
        gpu_.DeferRelease(std::move(fb.buffer));
    }
    fb.buffer = std::move(newBuf);
    fb.mapped = mapped;
    fb.capacity = nextCap;
}

void DebugDraw3D::Draw(nri::CommandBuffer& commands, std::uint32_t frameSlot, const Mat4& viewProj) {
    const std::uint32_t xrayCount = static_cast<std::uint32_t>(xrayVertices_.size());
    const std::uint32_t depthCount = static_cast<std::uint32_t>(depthVertices_.size());
    const std::uint32_t total = xrayCount + depthCount;
    if (total == 0u) {
        return;
    }

    EnsureBufferCapacity(frameSlot, total);
    FrameBuffer& fb = frameBuffers_[frameSlot];
    if (xrayCount > 0u) {
        std::memcpy(fb.mapped, xrayVertices_.data(), static_cast<std::size_t>(xrayCount) * sizeof(DebugLineVertex));
    }
    if (depthCount > 0u) {
        std::memcpy(fb.mapped + xrayCount, depthVertices_.data(),
            static_cast<std::size_t>(depthCount) * sizeof(DebugLineVertex));
    }

    const auto& core = gpu_.Core();
    core.CmdSetPipelineLayout(commands, nri::BindPoint::GRAPHICS, *layout_);
    const nri::VertexBufferDesc vb{
        .buffer = fb.buffer.Get(),
        .offset = 0,
        .stride = sizeof(DebugLineVertex),
    };
    core.CmdSetVertexBuffers(commands, 0, &vb, 1);

    if (xrayCount > 0u) {
        const DebugLineRootConstants rc{.viewProj = viewProj, .depthBias = 0.0f};
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &rc, .size = sizeof(rc)});
        core.CmdSetPipeline(commands, *xrayPipeline_);
        core.CmdDraw(commands, {.vertexNum = xrayCount, .instanceNum = 1, .baseVertex = 0});
    }
    if (depthCount > 0u) {
        const DebugLineRootConstants rc{.viewProj = viewProj, .depthBias = 0.0012f};
        core.CmdSetRootConstants(commands, {.rootConstantIndex = 0, .data = &rc, .size = sizeof(rc)});
        core.CmdSetPipeline(commands, *depthPipeline_);
        core.CmdDraw(commands, {.vertexNum = depthCount, .instanceNum = 1, .baseVertex = xrayCount});
    }
}

} // namespace gck::detail3d

#endif // !NDEBUG
